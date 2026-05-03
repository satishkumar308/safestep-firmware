#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <Firebase_ESP_Client.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <HardwareSerial.h>
#include <MPU6050.h>
#include <Preferences.h>
#include <TinyGPS++.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <addons/RTDBHelper.h>
#include <addons/TokenHelper.h>

// ─────────────────────────────────────────────────────────────
//  ⚡ SECURE CONFIGURATION
// ─────────────────────────────────────────────────────────────
#define API_KEY "AIzaSyCPXByndTExkv4ddbys3oyS9SV0w3kXvCo"
#define DATABASE_URL                                                           \
  "childsafety-a756a-default-rtdb.asia-southeast1.firebasedatabase.app"
#define USER_PASSWORD "satish@123"
#define CURRENT_VERSION "1.0.0"

// Dynamic variables
String wifi_ssid = "";
String wifi_password = "";
String family_code = "";
String user_email = "";
String device_id = "";
String child_name = "";

// Firebase objects
FirebaseData fbdo;
FirebaseAuth auth;
FirebaseConfig config;
Preferences preferences;

// Status Flags
bool isProvisioned = false;
bool isPairingMode = false;
bool mpuFound = false;
bool wifiConnected = false;
bool gpsValid = false;
bool realGpsFixObtained = false;
bool deviceConnected = false;
bool displayFound = false;
bool isAlertActive = false;
String lastStatus = "System Online";
unsigned long lastStatusTime = 0;
String currentAddress = "Locating...";
unsigned long lastAddrUpdate = 0;

// OLED Configuration
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define SCREEN_ADDRESS 0x3C
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

// BLE UUIDs
#define SERVICE_UUID "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define CHARACTERISTIC_UUID "beb5483e-36e1-4688-b7f5-ea07361b26a8"

// PIN DEFINITIONS
#define MIC_PIN 34
#define BATTERY_PIN 35
#define BUZZER_PIN 25
#define LED_PIN 2
#define GREEN_LED_PIN 18
#define RED_LED_PIN 19
#define BLUE_LED_PIN 27
#define BUTTON_PIN 4

#define GPS_RX_PIN 16
#define GPS_TX_PIN 17

// THRESHOLDS
#define SCREAM_THRESHOLD 2100
#define MIC_SAMPLES 50
#define FREEFALL_THRESHOLD 0.6f
#define IMPACT_THRESHOLD 1.8f
#define SOS_COOLDOWN_MS 5000UL
#define HEARTBEAT_INTERVAL_MS 10000UL

// GLOBALS
MPU6050 mpu;
HardwareSerial gpsSerial(1);
TinyGPSPlus gps;
double currentLat = 0.0, currentLng = 0.0;
unsigned long lastSosMs = 0;

// Geofencing
double fenceLat = 0.0, fenceLng = 0.0, fenceRadius = 0.0;

// Task Handles
TaskHandle_t TaskGPS;
TaskHandle_t TaskSensors;
TaskHandle_t TaskDisplay;

// ─────────────────────────────────────────────────────────────
//  SETUP
// ─────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n[SafeStep] Professional v3.1 Booting...");

  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(LED_PIN, OUTPUT);
  pinMode(GREEN_LED_PIN, OUTPUT);
  pinMode(RED_LED_PIN, OUTPUT);
  pinMode(BLUE_LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  // ── FIX 2: Add I2C scanner to find OLED/MPU ──
  Wire.begin(21, 22);
  Wire.setTimeOut(50);

  Serial.println("[I2C] Scanning...");
  byte error, address;
  int nDevices = 0;
  for (address = 1; address < 127; address++) {
    Wire.beginTransmission(address);
    error = Wire.endTransmission();
    if (error == 0) {
      Serial.printf("[I2C] Device found at 0x%02X\n", address);
      if (address == 0x68)
        mpuFound = true;
      if (address == 0x3C || address == 0x3D) {
        displayFound = true;
        // Update SCREEN_ADDRESS if found at 0x3D
        if (!display.begin(SSD1306_SWITCHCAPVCC, address)) {
          Serial.println("[OLED] Init failed");
          displayFound = false;
        }
      }
      nDevices++;
    }
  }
  if (nDevices == 0)
    Serial.println("[I2C] No devices found ❌");

  if (mpuFound) {
    mpu.initialize();
    Serial.println("[MPU] Connected ✅");
  } else {
    Serial.println("[MPU] Not found ❌");
  }

  if (displayFound) {
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(2);
    display.setCursor(15, 10);
    display.println("SAFESTEP");
    display.setTextSize(1);
    display.setCursor(10, 35);
    display.printf("ID: %s", device_id.c_str());
    display.setCursor(10, 50);
    display.println("System Booting...");
    display.display();
    Serial.println("[OLED] Initialized ✅");
  }

  // Load Credentials
  loadCredentials();

  // ── FIX 1: Initialize WiFi radio BEFORE reading MAC address ──
  WiFi.mode(WIFI_STA);
  delay(100);

  // ── FIX 3: Corrected setupDeviceID logic ──
  setupDeviceID();

  // ── Smart Pairing Logic ──────────────────────────────────
  if (digitalRead(BUTTON_PIN) == LOW) {
    Serial.println("⚠️  Button detected LOW... checking duration");
    unsigned long start = millis();

    // Non-blocking check (max 6 seconds wait)
    while (digitalRead(BUTTON_PIN) == LOW && (millis() - start < 6000)) {
      unsigned long held = millis() - start;
      if (held < 2000)
        digitalWrite(BLUE_LED_PIN, (millis() / 500) % 2);
      else if (held < 5000)
        digitalWrite(BLUE_LED_PIN, (millis() / 100) % 2);
      else
        digitalWrite(BLUE_LED_PIN, HIGH);
      delay(10);
    }

    unsigned long totalHeld = millis() - start;
    if (totalHeld >= 5000) {
      Serial.println("🏭 RESETTING...");
      preferences.begin("safety", false);
      preferences.clear();
      preferences.end();
      ESP.restart();
    } else if (totalHeld >= 1000) {
      Serial.println("🔄 PAIRING MODE ACTIVATED");
      isPairingMode = true;
    } else {
      Serial.println("⏩ Short press ignored, booting normally...");
    }
  }

  // ── Provisioning & Connection Sequence ──────────────────
  bool needsProvisioning = (wifi_ssid == "" || isPairingMode);

  if (!needsProvisioning) {
    Serial.println("[WIFI] Initializing connection...");
    WiFi.setSleep(false);
    connectWiFi();
    if (!wifiConnected) {
      Serial.println("[WIFI] Connection failed, switching to Pairing Mode...");
      needsProvisioning = true;
    }
  }

  if (needsProvisioning) {
    startBluetoothProvisioning();
    while (!isProvisioned) {
      // Allow for a hard reset during provisioning if user holds button again
      if (digitalRead(BUTTON_PIN) == LOW) {
        unsigned long pStart = millis();
        while (digitalRead(BUTTON_PIN) == LOW && (millis() - pStart < 5000))
          ;
        if (millis() - pStart >= 5000) {
          ESP.restart();
        }
      }
      digitalWrite(BLUE_LED_PIN,
                   (deviceConnected ? HIGH : (millis() / 300 % 2)));
      delay(100);
    }
    digitalWrite(BLUE_LED_PIN, LOW);
    // After provisioning, connect to the NEW credentials
    connectWiFi();
  }

  if (wifiConnected) {
    Serial.println("[WIFI] Connected ✅ | Syncing time...");
    syncNTPTime();
    fetchIPLocation(); // Initial WiFi-based location
  }

  Serial.println("[Firebase] Setting up connection...");
  config.api_key = API_KEY;
  config.database_url = DATABASE_URL;
  auth.user.email = user_email.c_str();
  auth.user.password = USER_PASSWORD;

  config.timeout.serverResponse = 30 * 1000;
  config.timeout.networkReconnect = 30 * 1000;

  config.token_status_callback = tokenStatusCallback;
  Firebase.begin(&config, &auth);
  Firebase.reconnectWiFi(true);
  Serial.println("[Firebase] Initialized ✅");

  registerDeviceToAccount();

  // ── LED Test Sequence ──
  Serial.println("[LED] Testing Red (GPIO 19)...");
  digitalWrite(RED_LED_PIN, HIGH);
  delay(500);
  digitalWrite(RED_LED_PIN, LOW);
  Serial.println("[LED] Testing Green (GPIO 18)...");
  digitalWrite(GREEN_LED_PIN, HIGH);
  delay(500);
  digitalWrite(GREEN_LED_PIN, LOW);
  Serial.println("[LED] Testing Blue (GPIO 27)...");
  digitalWrite(BLUE_LED_PIN, HIGH);
  delay(500);
  digitalWrite(BLUE_LED_PIN, LOW);

  // ── ArduinoOTA Setup ──
  ArduinoOTA.setHostname(("SafeStep_" + device_id).c_str());
  ArduinoOTA.onStart([]() {
    isAlertActive = true;
    display.clearDisplay();
    display.setTextSize(2);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(10, 20);
    display.println("UPDATING");
    display.display();
  });
  ArduinoOTA.begin();

  xTaskCreatePinnedToCore(TaskOTACode, "TaskOTA", 4096, NULL, 1, NULL, 0);
  xTaskCreatePinnedToCore(TaskGPSCode, "TaskGPS", 4096, NULL, 1, &TaskGPS, 0);
  xTaskCreatePinnedToCore(TaskSensorsCode, "TaskSensors", 4096, NULL, 1,
                          &TaskSensors, 1);
  xTaskCreatePinnedToCore(TaskDisplayCode, "TaskDisplay", 4096, NULL, 1,
                          &TaskDisplay, 1);
  Serial.println("🟢 System Active and Ready");
}

// ─────────────────────────────────────────────────────────────
//  DEVICE ID — FIX 3: Corrected MAC validation logic
// ─────────────────────────────────────────────────────────────
void setupDeviceID() {
  // If a valid ID is already stored in flash, reuse it
  if (device_id.length() > 10) {
    Serial.println("[ID] Using stored: " + device_id);
    return;
  }

  uint8_t mac[6];
  WiFi.macAddress(mac);
  char buf[13];
  snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2],
           mac[3], mac[4], mac[5]);
  String macStr = String(buf);

  // Detect invalid/uninitialized MAC (all zeros or all FF)
  bool macValid = (macStr != "000000000000" && macStr != "FFFFFFFFFFFF");

  if (macValid) {
    device_id = "ESP32_" + macStr;
    Serial.println("[ID] MAC-based ID: " + device_id);
  } else {
    randomSeed(analogRead(0));
    device_id = "ESP32_" + String(random(100000, 999999));
    Serial.println("[ID] MAC invalid, fallback ID: " + device_id);
  }

  saveCredentials();
}

// ─────────────────────────────────────────────────────────────
//  BUTTON HANDLER
// ─────────────────────────────────────────────────────────────
void handleButtonActions() {
  if (digitalRead(BUTTON_PIN) == LOW) {
    unsigned long start = millis();
    while (digitalRead(BUTTON_PIN) == LOW) {
      unsigned long held = millis() - start;
      if (held < 2000)
        digitalWrite(BLUE_LED_PIN, (millis() / 500) % 2);
      else if (held < 5000)
        digitalWrite(BLUE_LED_PIN, (millis() / 100) % 2);
      else
        digitalWrite(BLUE_LED_PIN, HIGH);
      delay(50);
    }
    unsigned long totalHeld = millis() - start;
    if (totalHeld >= 5000) {
      Serial.println("🏭 RESETTING...");
      preferences.begin("safety", false);
      preferences.clear();
      preferences.end();
      ESP.restart();
    } else if (totalHeld >= 2000) {
      Serial.println("🔄 ENTERING PAIRING MODE...");
      startBluetoothProvisioning();
      while (!isProvisioned) {
        digitalWrite(BLUE_LED_PIN,
                     (deviceConnected ? HIGH : (millis() / 300 % 2)));
        delay(100);
      }
      digitalWrite(BLUE_LED_PIN, LOW);
      ESP.restart();
    }
  }
}

// ─────────────────────────────────────────────────────────────
//  MAIN LOOP
// ─────────────────────────────────────────────────────────────
void loop() {
  handleButtonActions();

  // ── Network Status LEDs ──
  if (WiFi.status() == WL_CONNECTED) {
    digitalWrite(GREEN_LED_PIN, HIGH);
    digitalWrite(RED_LED_PIN, LOW);

    static unsigned long lastHeartbeat = 0;
    if (millis() - lastHeartbeat >= HEARTBEAT_INTERVAL_MS) {
      int rssi = WiFi.RSSI();
      Serial.printf("[WIFI] RSSI: %d dBm ", rssi);
      if (rssi < -80)
        Serial.println("⚠️ WEAK SIGNAL");
      else
        Serial.println("✅ OK");

      if (Firebase.isTokenExpired())
        syncNTPTime(); // Re-sync time on token issues

      sendHeartbeatToFirebase();

      // Fallback to WiFi location if GPS is not fixed yet (every 5 mins)
      static unsigned long lastIpFetch = 0;
      if (!gpsValid && (currentLat == 0 || millis() - lastIpFetch > 300000)) {
        fetchIPLocation();
        lastIpFetch = millis();
      }

      checkAutoUpdate();          // Automatic Cloud Check
      checkRemoteUpdateCommand(); // Listen for direct app command
      fetchGeofenceSettings();
      fetchAddress();
      lastHeartbeat = millis();
    }
  } else {
    digitalWrite(GREEN_LED_PIN, LOW);
    digitalWrite(RED_LED_PIN,
                 (millis() / 500) % 2); // Blink Red when no network
    Serial.println("[WIFI] Connection lost, reconnecting...");
    WiFi.setAutoReconnect(true);
    connectWiFi();
    delay(2000);
  }
  // Heartbeat / Life Indicator (Optional)
  static unsigned long lastLife = 0;
  if (millis() - lastLife >= 2000 && !isAlertActive) {
    digitalWrite(LED_PIN, HIGH);
    delay(20);
    digitalWrite(LED_PIN, LOW);
    lastLife = millis();
  }
  delay(10);
}

// ─────────────────────────────────────────────────────────────
//  TASKS
// ─────────────────────────────────────────────────────────────
void TaskGPSCode(void *pvParameters) {
  gpsSerial.begin(9600, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  static unsigned long lastGpsLog = 0;
  for (;;) {
    while (gpsSerial.available()) {
      char c = gpsSerial.read();
      gps.encode(c);
    }

    if (gps.location.isValid() && gps.location.age() < 2000) {
      currentLat = gps.location.lat();
      currentLng = gps.location.lng();
      gpsValid = true;
    } else {
      gpsValid = false;
    }

    if (millis() - lastGpsLog > 5000) {
      Serial.printf("[GPS] Satellites: %d | HDOP: %d | Valid: %s\n",
                    gps.satellites.value(), (int)gps.hdop.value(),
                    gpsValid ? "YES" : "NO");
      lastGpsLog = millis();
    }
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

void TaskSensorsCode(void *pvParameters) {
  for (;;) {
    int mic = readMic();
    float g = readG();
    bool fall = (g < FREEFALL_THRESHOLD || g > IMPACT_THRESHOLD);
    bool cooldown = (millis() - lastSosMs > SOS_COOLDOWN_MS);
    if (cooldown) {
      if (mic > SCREAM_THRESHOLD)
        triggerAlert("iot_scream");
      else if (fall)
        triggerAlert("iot_fall");
      else if (digitalRead(BUTTON_PIN) == LOW)
        triggerAlert("iot_button");
    }
    if (gpsValid && fenceRadius > 0 && fenceLat != 0) {
      double d = calculateDistance(currentLat, currentLng, fenceLat, fenceLng);
      if (d > fenceRadius && cooldown)
        triggerAlert("geofence_breach");
    }
    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
}

void fetchGeofenceSettings() {
  if (!Firebase.ready() || family_code == "")
    return;
  // FIX: Match the path used in parent_portal.html
  String path = "/locationData/" + family_code + "/" + device_id;

  if (Firebase.RTDB.getJSON(&fbdo, path.c_str())) {
    FirebaseJson &json = fbdo.jsonObject();
    FirebaseJsonData data;

    // Check for geofence parameters
    json.get(data, "fenceLat");
    if (data.success)
      fenceLat = data.doubleValue;
    json.get(data, "fenceLng");
    if (data.success)
      fenceLng = data.doubleValue;
    json.get(data, "fenceRadius");
    if (data.success) {
      double newRadius = data.doubleValue;
      if (newRadius != fenceRadius && newRadius > 0) {
        fenceRadius = newRadius;
        Serial.printf("[Geofence] Sync Success: %dm\n", (int)fenceRadius);
        lastStatus = "GEOFENCE UPDATED";
        lastStatusTime = millis();
      }
    }

    // Sync Child Name if it changed in App
    json.get(data, "childName");
    if (data.success && data.stringValue != "" &&
        data.stringValue != child_name) {
      child_name = data.stringValue;
      saveCredentials();
    }
  }
}

void fetchAddress() {
  if (WiFi.status() != WL_CONNECTED || !gpsValid)
    return;
  if (millis() - lastAddrUpdate < 60000)
    return; // Refresh every 60s
  lastAddrUpdate = millis();

  Serial.println("[Address] Fetching from Nominatim...");

  WiFiClientSecure client;
  client.setInsecure(); // Allow HTTPS without certificate

  HTTPClient https;
  String url = "https://nominatim.openstreetmap.org/reverse?format=json&lat=" +
               String(currentLat, 6) + "&lon=" + String(currentLng, 6) +
               "&zoom=14";

  if (https.begin(client, url)) {
    https.addHeader("User-Agent", "SafeStep-ESP32-V3");
    int httpCode = https.GET();

    if (httpCode == HTTP_CODE_OK) {
      String payload = https.getString();
      DynamicJsonDocument doc(2048); // Increased for large responses
      deserializeJson(doc, payload);

      String name = doc["display_name"];
      if (name != "") {
        int firstComma = name.indexOf(',');
        int secondComma = name.indexOf(',', firstComma + 1);
        if (secondComma != -1)
          currentAddress = name.substring(0, secondComma);
        else
          currentAddress = name;
        Serial.println("[Address] Found: " + currentAddress);
      }
    } else {
      Serial.printf("[Address] HTTPS Get failed, error: %s\n",
                    https.errorToString(httpCode).c_str());
    }
    https.end();
  }
}

void checkAutoUpdate() {
  if (!Firebase.ready() || isAlertActive)
    return;

  // 1. Check for Latest Version in Cloud
  if (Firebase.RTDB.getString(&fbdo, "/firmwareConfig/latestVersion")) {
    String latestVer = fbdo.stringData();

    // 2. Compare with Current Version
    if (latestVer != "" && latestVer != CURRENT_VERSION) {
      Serial.printf("[Cloud OTA] New Version Found: %s (Current: %s)\n",
                    latestVer.c_str(), CURRENT_VERSION);

      // 3. Fetch Download URL
      if (Firebase.RTDB.getString(&fbdo, "/firmwareConfig/downloadUrl")) {
        String url = fbdo.stringData();
        if (url.startsWith("http")) {
          performCloudUpdate(url, latestVer);
        }
      }
    }
  }
}

void checkRemoteUpdateCommand() {
  if (!Firebase.ready() || isAlertActive)
    return;
  String path = "/firmwareUpdate/" + device_id;

  if (Firebase.RTDB.getJSON(&fbdo, path.c_str())) {
    FirebaseJsonData data;
    fbdo.jsonObject().get(data, "timestamp");
    if (data.success) {
      long long ts = atoll(data.stringValue.c_str());
      static long long lastCmdTs = 0;
      if (lastCmdTs == 0) {
        lastCmdTs = ts;
        return;
      } // Initial load

      if (ts > lastCmdTs) {
        lastCmdTs = ts;
        Serial.println("[OTA] Remote Update Command Received!");

        // Fetch global config and update
        if (Firebase.RTDB.getString(&fbdo, "/firmwareConfig/latestVersion")) {
          String latestVer = fbdo.stringData();
          if (Firebase.RTDB.getString(&fbdo, "/firmwareConfig/downloadUrl")) {
            String url = fbdo.stringData();
            if (url.startsWith("http"))
              performCloudUpdate(url, latestVer);
          }
        }
      }
    }
  }
}

void performCloudUpdate(String url, String newVer) {
  Serial.println("[OTA] Starting Auto-Update...");

  isAlertActive = true;
  display.clearDisplay();

  // Professional Header
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println("  SYSTEM UPDATE");
  display.drawLine(0, 12, 128, 12, SSD1306_WHITE);

  // Main Action Message
  display.setTextSize(1);
  display.setCursor(0, 25);
  display.println("UPDATING SOFTWARE...");

  // Version info
  display.setCursor(0, 40);
  display.printf("Version: %s\n", newVer.c_str());

  // Safety instruction
  display.setCursor(0, 55);
  display.println("Do not power off");

  display.display();

  WiFiClientSecure client;
  client.setInsecure();

  t_httpUpdate_return ret = httpUpdate.update(client, url);

  if (ret == HTTP_UPDATE_FAILED) {
    Serial.printf("Update Failed (%d): %s\n", httpUpdate.getLastError(),
                  httpUpdate.getLastErrorString().c_str());
    isAlertActive = false;
  }
}

void TaskDisplayCode(void *pvParameters) {
  Serial.println("[Task] Display Started");
  for (;;) {
    if (displayFound && !isAlertActive) {
      display.clearDisplay();

      // Header
      display.setTextSize(1);
      display.setTextColor(SSD1306_WHITE);
      display.setCursor(0, 0);
      display.print(child_name.substring(0, 8));

      // WiFi/Firebase Status
      display.setCursor(65, 0);
      if (WiFi.status() == WL_CONNECTED) {
        display.print(Firebase.ready() ? "LIVE" : "WiFi:OK");
      } else {
        display.print("OFFLINE");
      }

      display.drawLine(0, 10, 128, 10, SSD1306_WHITE);

      // Notification Area (Last 8 seconds)
      if (millis() - lastStatusTime < 8000) {
        display.setCursor(0, 15);
        display.setTextSize(1);
        display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
        display.print(" NOTIFY: ");
        display.setTextColor(SSD1306_WHITE);
        display.setCursor(0, 25);
        display.println(lastStatus);
      } else {
        // GPS Status
        display.setCursor(0, 15);
        if (gpsValid && currentLat != 0) {
          if ((millis() / 5000) % 2 == 0) { // Alternate every 5 seconds
            display.print("LAT: ");
            display.println((float)currentLat, 5);
            display.setCursor(0, 25);
            display.print("LNG: ");
            display.println((float)currentLng, 5);
          } else {
            display.print("LOCATION:");
            display.setCursor(0, 25);
            if (currentAddress == "Locating...") {
              display.print("Fetching Area...");
            } else {
              display.println(currentAddress.substring(0, 21));
            }
          }
        } else {
          // Alternating view for "Searching"
          if ((millis() / 2000) % 2 == 0 || currentLat == 0) {
            display.print("GPS: Wait Fix...");
            display.setCursor(0, 25);
            display.print("Sats: ");
            display.print(gps.satellites.value());
            display.print(" | ");
            display.print(gps.hdop.isValid() ? String(gps.hdop.hdop()) : "---");
          } else {
            display.print("LAST KNOWN POS:");
            display.setCursor(0, 25);
            display.printf("%.4f, %.4f", (float)currentLat, (float)currentLng);
          }
        }
      }

      // Battery & Sensor Info (Bottom)
      int raw = analogRead(BATTERY_PIN);
      float voltage = (raw / 4095.0) * 3.3 * 4.0;
      int batteryPct = map(voltage * 100, 340, 420, 0, 100);
      batteryPct = constrain(batteryPct, 0, 100);

      display.setCursor(0, 40);
      display.printf("BAT: %d%%", batteryPct);
      display.setCursor(65, 40);
      display.print(mpuFound ? "IMU:OK" : "IMU:ERR");

      display.setCursor(0, 52);
      display.print("CHILD: ");
      display.print(child_name.length() > 0 ? child_name.substring(0, 10)
                                            : "SafeStep");

      display.display();
    }
    vTaskDelay(1000 / portTICK_PERIOD_MS);
  }
}

// ─────────────────────────────────────────────────────────────
//  ALERT
// ─────────────────────────────────────────────────────────────
void triggerAlert(const char *type) {
  isAlertActive = true;
  lastSosMs = millis();
  Serial.printf("🔴 ALERT: %s\n", type);

  // G2 (Pin 2) Strobe for SOS
  for (int i = 0; i < 10; i++) {
    digitalWrite(LED_PIN, HIGH);
    delay(50);
    digitalWrite(LED_PIN, LOW);
    delay(50);
  }

  String msg = "SOS SENT!";
  if (strcmp(type, "geofence_breach") == 0)
    msg = "GEOFENCE!";

  lastStatus = msg;
  lastStatusTime = millis();

  if (displayFound) {
    display.clearDisplay();
    display.setTextSize(2);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(5, 10);
    display.println(msg);
    display.setTextSize(1);
    display.setCursor(5, 40);
    display.print("TYPE: ");
    display.println(type);
    display.display();
  }

  for (int i = 0; i < 3; i++) {
    digitalWrite(BUZZER_PIN, HIGH);
    delay(400);
    digitalWrite(BUZZER_PIN, LOW);
    delay(200);
  }

  if (Firebase.ready()) {
    FirebaseJson j;
    j.set("triggered", true);
    j.set("triggerType", type);
    j.set("lat", currentLat);
    j.set("lng", currentLng);
    j.set("deviceId", device_id);
    j.set("timestamp/.sv", "timestamp");
    Firebase.RTDB.setJSON(
        &fbdo, ("/iotSOS/" + family_code + "/" + device_id).c_str(), &j);
  }

  delay(2000);
  digitalWrite(RED_LED_PIN, LOW); // Alert Light OFF
  isAlertActive = false;
}

// ─────────────────────────────────────────────────────────────
//  HEARTBEAT
// ─────────────────────────────────────────────────────────────
void sendHeartbeatToFirebase() {
  if (!Firebase.ready())
    return;

  String rmPath = "/removedDevices/" + family_code + "/" + device_id;
  if (Firebase.RTDB.getBool(&fbdo, rmPath.c_str()) && fbdo.boolData()) {
    Serial.println("\n🚫 Remote Removal Detected!");
    if (Firebase.RTDB.deleteNode(&fbdo, rmPath.c_str())) {
      Serial.println("✅ Cloud command cleared.");
    }
    Serial.println("🏭 Clearing local memory...");
    preferences.begin("safety", false);
    preferences.clear();
    preferences.end();
    delay(1000);
    Serial.println("🔄 Restarting in Pairing Mode...");
    ESP.restart();
  }

  int raw = analogRead(BATTERY_PIN);
  float voltage = (raw / 4095.0) * 3.3 * 4.0;
  int batteryPct = map(voltage * 100, 340, 420, 0, 100);
  if (batteryPct > 100)
    batteryPct = 100;
  if (batteryPct < 0)
    batteryPct = 0;

  static double lastSavedLat = 0, lastSavedLng = 0;

  FirebaseJson j;
  if (gpsValid) {
    realGpsFixObtained = true;
    j.set("lat", currentLat);
    j.set("lng", currentLng);
    j.set("source", "gps");
    if (calculateDistance(currentLat, currentLng, lastSavedLat, lastSavedLng) >
        100) {
      lastSavedLat = currentLat;
      lastSavedLng = currentLng;
      saveCredentials();
    }
  } else if (currentLat != 0) {
    j.set("lat", currentLat);
    j.set("lng", currentLng);
    j.set("source", realGpsFixObtained ? "last_known_gps" : "wifi");
  }

  j.set("childName", child_name);
  j.set("deviceId", device_id);
  j.set("battery", batteryPct);
  j.set("version", CURRENT_VERSION);
  j.set("connectionStatus", "online");
  j.set("lastUpdated/.sv", "timestamp");
  if (Firebase.RTDB.updateNode(
          &fbdo, ("/locationData/" + family_code + "/" + device_id).c_str(),
          &j)) {
    Serial.println("[Heartbeat] Sync Success ✅");
  } else {
    Serial.println("[Heartbeat] Sync Failed ❌: " + fbdo.errorReason());
  }
}

//  HELPERS
// ─────────────────────────────────────────────────────────────

void registerDeviceToAccount() {
  if (!Firebase.ready())
    return;
  String lp = "/registeredDevices/" + device_id;
  if (Firebase.RTDB.getString(&fbdo, lp.c_str())) {
    String owner = fbdo.stringData();
    if (owner.length() > 0 && owner != "null" && owner != family_code) {
      Serial.println("❌ Device locked to another account!");
      Serial.println("   Hold button 5s to factory reset and re-pair.");

      // ── FIX 4: Allow factory reset escape instead of bricking the device ──
      unsigned long lockStart = millis();
      unsigned long btnHoldStart = 0;
      bool btnWasPressed = false;

      while (true) {
        // Blink RED to signal locked state
        digitalWrite(RED_LED_PIN, (millis() / 200) % 2);

        bool btnPressed = (digitalRead(BUTTON_PIN) == LOW);

        if (btnPressed && !btnWasPressed) {
          btnHoldStart = millis();
          btnWasPressed = true;
        }
        if (!btnPressed) {
          btnWasPressed = false;
          btnHoldStart = 0;
        }

        // 5 seconds hold → factory reset
        if (btnWasPressed && (millis() - btnHoldStart >= 5000)) {
          Serial.println(
              "🏭 Factory reset triggered — clearing credentials...");
          digitalWrite(RED_LED_PIN, LOW);
          preferences.begin("safety", false);
          preferences.clear();
          preferences.end();
          delay(500);
          ESP.restart();
        }

        delay(50);
      }
    }
    if (owner == "" || owner == "null")
      Firebase.RTDB.setString(&fbdo, lp.c_str(), family_code.c_str());
  }
}

int readMic() {
  long s = 0;
  int p = 0;
  for (int i = 0; i < MIC_SAMPLES; i++) {
    int v = analogRead(MIC_PIN);
    s += v;
    if (v > p)
      p = v;
    delayMicroseconds(100);
  }
  return p - (s / MIC_SAMPLES);
}

float readG() {
  if (!mpuFound)
    return 1.0f;
  int16_t ax, ay, az, gx, gy, gz;
  mpu.getMotion6(&ax, &ay, &az, &gx, &gy, &gz);
  if (ax == 0 && ay == 0 && az == 0)
    return 1.0f;
  return sqrt(pow(ax / 16384.0f, 2) + pow(ay / 16384.0f, 2) +
              pow(az / 16384.0f, 2));
}

double calculateDistance(double la1, double lo1, double la2, double lo2) {
  double R = 6371000;
  double p1 = la1 * PI / 180, p2 = la2 * PI / 180;
  double dP = (la2 - la1) * PI / 180, dL = (lo2 - lo1) * PI / 180;
  double a =
      sin(dP / 2) * sin(dP / 2) + cos(p1) * cos(p2) * sin(dL / 2) * sin(dL / 2);
  return R * 2 * atan2(sqrt(a), sqrt(1 - a));
}

void connectWiFi() {
  if (wifi_ssid == "")
    return;
  Serial.println("[WIFI] Connecting to: " + wifi_ssid);
  WiFi.begin(wifi_ssid.c_str(), wifi_password.c_str());
  int r = 0;
  while (WiFi.status() != WL_CONNECTED && r < 20) { // 10 second timeout
    delay(500);
    Serial.print(".");
    r++;
    digitalWrite(BLUE_LED_PIN, r % 2); // Blink Blue while connecting
  }
  Serial.println();
  wifiConnected = (WiFi.status() == WL_CONNECTED);

  if (!wifiConnected) {
    Serial.println(
        "[WIFI] Connection Failed ❌ - Falling back to Pairing Mode...");
    isPairingMode = true; // This will trigger startBluetoothProvisioning in the
                          // loop or next boot
  } else {
    digitalWrite(BLUE_LED_PIN, LOW);
    digitalWrite(GREEN_LED_PIN, HIGH);
  }
}

void fetchIPLocation() {
  if (!wifiConnected || gpsValid)
    return;
  Serial.println("[Location] Fetching WiFi-based location fallback...");

  WiFiClient client; // Using plain HTTP for speed and reliability on ESP32
  HTTPClient http;

  if (http.begin(client, "http://ip-api.com/json/")) {
    int httpCode = http.GET();
    if (httpCode == HTTP_CODE_OK) {
      String payload = http.getString();
      DynamicJsonDocument doc(1024);
      DeserializationError error = deserializeJson(doc, payload);

      if (!error) {
        if (doc["status"] == "success") {
          currentLat = doc["lat"];
          currentLng = doc["lon"];
          String city = doc["city"];
          String region = doc["regionName"];
          currentAddress = city + ", " + region;

          Serial.printf("[Location] WiFi Fallback: %.5f, %.5f (%s)\n",
                        currentLat, currentLng, currentAddress.c_str());
          lastStatus = "WIFI LOCATION ACTIVE";
          lastStatusTime = millis();
        } else {
          Serial.print("[Location] API Error: ");
          Serial.println((const char *)doc["message"]);
        }
      } else {
        Serial.print("[Location] JSON Parse Error: ");
        Serial.println(error.c_str());
      }
    } else {
      Serial.printf("[Location] HTTP Error: %d (%s)\n", httpCode,
                    http.errorToString(httpCode).c_str());
    }
    http.end();
  } else {
    Serial.println("[Location] Unable to connect to API server");
  }
}

void syncNTPTime() {
  if (!wifiConnected)
    return;
  Serial.print("[NTP] Syncing time... ");
  configTime(19800, 0, "pool.ntp.org",
             "time.google.com"); // Two servers for reliability
  struct tm t;
  int r = 0;
  // Block until we get a valid time (max 20 seconds)
  while (!getLocalTime(&t) && r < 40) {
    Serial.print(".");
    delay(500);
    r++;
  }
  if (r < 40) {
    char buf[32];
    strftime(buf, sizeof(buf), "%H:%M:%S", &t);
    Serial.printf(" Done! Time: %s\n", buf);
  } else
    Serial.println(" Failed! Token auth may fail.");
}

void loadCredentials() {
  preferences.begin("safety", true);
  wifi_ssid = preferences.getString("ssid", "");
  wifi_password = preferences.getString("pass", "");
  user_email = preferences.getString("email", "");
  family_code = preferences.getString("uid", "");
  child_name = preferences.getString("name", "Child 1");
  device_id = preferences.getString("did", "");
  currentLat = preferences.getDouble("lat", 0.0);
  currentLng = preferences.getDouble("lng", 0.0);
  preferences.end();
  isProvisioned = (wifi_ssid != "" && family_code != "");
}

void saveCredentials() {
  preferences.begin("safety", false);
  preferences.putString("ssid", wifi_ssid);
  preferences.putString("pass", wifi_password);
  preferences.putString("email", user_email);
  preferences.putString("uid", family_code);
  preferences.putString("name", child_name);
  preferences.putString("did", device_id);
  preferences.putDouble("lat", currentLat);
  preferences.putDouble("lng", currentLng);
  preferences.end();
}

bool reconnectWiFi() {
  if (WiFi.status() == WL_CONNECTED)
    return true;
  WiFi.reconnect();
  int r = 0;
  while (WiFi.status() != WL_CONNECTED && r < 5) {
    delay(500);
    r++;
  }
  wifiConnected = (WiFi.status() == WL_CONNECTED);
  digitalWrite(GREEN_LED_PIN, wifiConnected);
  return wifiConnected;
}

// ─────────────────────────────────────────────────────────────
void TaskOTACode(void *pvParameters) {
  for (;;) {
    ArduinoOTA.handle();
    vTaskDelay(100 / portTICK_PERIOD_MS);
  }
}

// ── BLUETOOTH PROVISIONING ──
// ─────────────────────────────────────────────────────────────
class MyServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *pServer) { deviceConnected = true; }
  void onDisconnect(BLEServer *pServer) {
    deviceConnected = false;
    BLEDevice::startAdvertising();
  }
};

class MyCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) {
    String v = pCharacteristic->getValue().c_str();
    int p1 = v.indexOf('|'), p2 = v.indexOf('|', p1 + 1),
        p3 = v.indexOf('|', p2 + 1), p4 = v.indexOf('|', p3 + 1);
    if (p1 != -1 && p4 != -1) {
      wifi_ssid = v.substring(0, p1);
      wifi_password = v.substring(p1 + 1, p2);
      user_email = v.substring(p2 + 1, p3);
      family_code = v.substring(p3 + 1, p4);
      child_name = v.substring(p4 + 1);
      saveCredentials();
      isProvisioned = true;
      ESP.restart();
    }
  }
};

void startBluetoothProvisioning() {
  BLEDevice::init("SafeStep_ESP32");
  BLEServer *pS = BLEDevice::createServer();
  pS->setCallbacks(new MyServerCallbacks());

  // Blue LED for Pairing
  digitalWrite(BLUE_LED_PIN, HIGH);

  BLEService *pSv = pS->createService(SERVICE_UUID);
  BLECharacteristic *pC = pSv->createCharacteristic(
      CHARACTERISTIC_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
  pC->setCallbacks(new MyCallbacks());
  pSv->start();
  BLEAdvertising *pA = BLEDevice::getAdvertising();
  pA->addServiceUUID(SERVICE_UUID);
  BLEDevice::startAdvertising();
}
