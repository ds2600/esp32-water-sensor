#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include "config.h"

const int WATER_SENSOR_PIN = 14; 
const int LED_PIN = 2;

bool lastState = false;

WebServer server(80);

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

void setup() {
  Serial.begin(115200);
  pinMode(WATER_SENSOR_PIN, INPUT_PULLUP); 
  pinMode(LED_PIN, OUTPUT); 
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

  configTime(0, 0, ntp);
  Serial.println("Waiting for NTP time sync");
  while (time(nullptr) < 100000) {
    delay(100);
    Serial.print(".");
  }

  Serial.println("\nTime synchronized.");
  String current = getSyslogTimestamp();
  Serial.println(current);

  server.on("/status", []() {
    bool waterDetected = digitalRead(WATER_SENSOR_PIN) == LOW;
    String json = "{\"water_detected\": " + String(waterDetected ? "true": "false") + "}";
    server.send(200, "application/json", json);
  });

  server.begin();
  Serial.println("HTTP server started");
  current = getSyslogTimestamp();
  sendPostRequest(String("Water sensor initialized at: " + current));
}

void loop() {
  bool waterDetected = digitalRead(WATER_SENSOR_PIN) == LOW;
  digitalWrite(LED_PIN, waterDetected ? HIGH : LOW);

  server.handleClient();
  if (waterDetected != lastState) {
    String msg = getSyslogTimestamp() + " water-sensor: ";
    msg += (waterDetected ? "Water detected": "Water cleared");
    Serial.println(msg);
    sendPostRequest(msg);
    lastState = waterDetected;
  }
}
