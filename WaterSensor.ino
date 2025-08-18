#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include <Preferences.h>
#include "config.h"

const int WATER_SENSOR_PIN = 14;
const int LED_PIN = 2;
const int PIEZO_PIN = 25;

bool lastState = false;      // last "waterDetected"
int activeLevel = LOW;       // logic level that means "water present"
bool calibrated = false;
bool alarmSilenced = false;

Preferences prefs;
WebServer server(80);

// ---------- Helpers ----------
String getSyslogTimestamp() {
  time_t now = time(nullptr);
  struct tm* timeinfo = localtime(&now);
  char buf[20];
  strftime(buf, sizeof(buf), "%b %d %H:%M:%S", timeinfo);
  return String(buf);
}

void sendPostRequest(String message) {
  HTTPClient http;
  WiFiClientSecure client;
  client.setInsecure();

  http.begin(client, apiUrl);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", "Bearer " + String(apiKey));

  String payload = "{\"message\": \"" + message + "\"}";
  int httpCode = http.POST(payload);
  if (httpCode > 0) {
    String response = http.getString();
    Serial.println("HTTP Response: " + String(httpCode) + " " + response);
  } else {
    Serial.println("HTTP Failed: " + String(http.errorToString(httpCode)));
  }
  http.end();
}

void alarmStart() {
  tone(PIEZO_PIN, 2000);
}

void alarmStop() {
  noTone(PIEZO_PIN);
}

String sensorTypeFromIdle(int idleLevel) {
  // With INPUT_PULLUP:
  //  - NO sensor idle => OPEN => reads HIGH
  //  - NC sensor idle => CLOSED (to GND) => reads LOW
  return (idleLevel == HIGH) ? "NO" : "NC";
}

// Calibrate by sampling the pin for `seconds` while the line is DRY.
// We find the majority idle level, then set activeLevel = !idleLevel.
bool calibrateSensor(unsigned int seconds, bool announce = true) {
  const unsigned int intervalMs = 100; // 10 samples/sec
  unsigned long samples = (seconds * 1000UL) / intervalMs;
  unsigned long highCount = 0, lowCount = 0;

  Serial.printf("Calibrating for %u second(s). Ensure the sensor is DRY...\n", seconds);
  for (unsigned long i = 0; i < samples; ++i) {
    int v = digitalRead(WATER_SENSOR_PIN);
    if (v == HIGH) highCount++; else lowCount++;
    delay(intervalMs);
  }

  int idleLevel = (highCount >= lowCount) ? HIGH : LOW;
  activeLevel = (idleLevel == HIGH) ? LOW : HIGH;  // opposite of idle
  calibrated = true;

  // Persist
  prefs.begin("water", false);
  prefs.putBool("calibrated", true);
  prefs.putInt("activeLevel", activeLevel);
  prefs.putInt("idleLevel", idleLevel);
  prefs.end();

  if (announce) {
    String msg = "Calibration done. Idle=" + String(idleLevel == HIGH ? "HIGH" : "LOW")
               + " -> SensorType=" + sensorTypeFromIdle(idleLevel)
               + " | ActiveLevel=" + String(activeLevel == HIGH ? "HIGH" : "LOW");
    Serial.println(msg);
  }
  return true;
}

// ---------- Setup ----------
void setup() {
  Serial.begin(115200);
  pinMode(WATER_SENSOR_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);
  pinMode(PIEZO_PIN, OUTPUT);
  Serial.println("🚰 Water Sensor ready.");

  WiFi.begin(ssid, password);
  Serial.print("Connecting to wifi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWifi connected");
  Serial.print("IP Address: ");
  Serial.println(WiFi.localIP());
  String msg = getSyslogTimestamp() + " water-sensor: ";
  msg += ("Connected.");
  sendPostRequest(msg);
  configTime(0, 0, ntp);
  Serial.println("Waiting for NTP time sync");
  while (time(nullptr) < 100000) {
    delay(100);
    Serial.print(".");
  }
  Serial.println("\nTime synchronized.");
  String current = getSyslogTimestamp();
  Serial.println(current);

  String msg = getSyslogTimestamp() + " water-sensor: ";
  msg += ("Booted");
  sendPostRequest(msg);

  // Load persisted calibration if present
  prefs.begin("water", true);
  calibrated = prefs.getBool("calibrated", false);
  int savedActive = prefs.getInt("activeLevel", -1);
  int savedIdle   = prefs.getInt("idleLevel", -1);
  prefs.end();

  if (calibrated && (savedActive == HIGH || savedActive == LOW)) {
    activeLevel = savedActive;
    Serial.printf("Loaded calibration: idle=%s sensor=%s active=%s\n",
                  (savedIdle==HIGH?"HIGH":"LOW"),
                  sensorTypeFromIdle(savedIdle).c_str(),
                  (activeLevel==HIGH?"HIGH":"LOW"));
  } else {
    // First-run auto-calibration: assume DRY for ~5 seconds
    calibrateSensor(5);
  }

  // ---------- HTTP endpoints ----------
  server.on("/status", []() {
    bool waterDetected = (digitalRead(WATER_SENSOR_PIN) == activeLevel);
    bool idleIsHigh;
    prefs.begin("water", true);
    bool ok = prefs.getBool("calibrated", false);
    int idleLevel = prefs.getInt("idleLevel", HIGH); // default HIGH if unknown
    prefs.end();
    idleIsHigh = (idleLevel == HIGH);
    String sensorType = sensorTypeFromIdle(idleLevel);

    String json = "{";
    json += "\"water_detected\": " + String(waterDetected ? "true" : "false") + ",";
    json += "\"calibrated\": " + String(ok ? "true" : "false") + ",";
    json += "\"sensor_type\": \"" + sensorType + "\",";
    json += "\"idle_level\": \"" + String(idleIsHigh ? "HIGH" : "LOW") + "\",";
    json += "\"active_level\": \"" + String(activeLevel == HIGH ? "HIGH" : "LOW") + "\"";
    json += "}";
    server.send(200, "application/json", json);
  });

  // Recalibrate assuming DRY now. Optional ?seconds=3 (default 5)
  server.on("/calibrate", []() {
    String secStr = server.hasArg("seconds") ? server.arg("seconds") : "5";
    unsigned int secs = secStr.toInt();
    if (secs < 1) secs = 1;
    calibrateSensor(secs);
    server.send(200, "application/json", "{\"status\":\"ok\",\"message\":\"recalibrated\"}");
  });

  // Silence the alarm until the condition clears or you manually /alarm/reset
  server.on("/alarm/clear", []() {
    alarmSilenced = true;
    alarmStop();
    server.send(200, "application/json", "{\"status\":\"ok\",\"message\":\"alarm silenced\"}");
  });

  // Re-arm the alarm immediately
  server.on("/alarm/reset", []() {
    alarmSilenced = false;
    server.send(200, "application/json", "{\"status\":\"ok\",\"message\":\"alarm re-armed\"}");
  });

  server.begin();
  Serial.println("HTTP server started");
  sendPostRequest(String("Water sensor initialized at: " + current));
}

// ---------- Loop ----------
void loop() {
  const bool waterDetected = (digitalRead(WATER_SENSOR_PIN) == activeLevel);
  digitalWrite(LED_PIN, waterDetected ? HIGH : LOW);

  // keep HTTP responsive
  server.handleClient();

  // Log edge transitions
  if (waterDetected != lastState) {
    String msg = getSyslogTimestamp() + " water-sensor: ";
    msg += (waterDetected ? "Water detected" : "Water cleared");
    Serial.println(msg);
    sendPostRequest(msg);
    lastState = waterDetected;

    // Control alarm based on water detection
    if (waterDetected && !alarmSilenced) {
      alarmStart();
    } else {
      alarmStop();
    }
  }
}