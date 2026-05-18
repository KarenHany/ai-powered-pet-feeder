/*
 * Smart Pet Care System - Main ESP32 v5 (DISPENSE FIRST, THEN VERIFY)
 *
 * NEW Behavior:
 *   1. Schedule fires (8 AM, 1 PM, 7 PM) -> DISPENSE IMMEDIATELY
 *   2. Wait for ultrasonic to detect pet (no timeout - waits forever)
 *   3. Once detected -> Wait for RFID tag (30s timeout)
 *   4. Correct tag -> Trigger AI (keeps retrying until pet detected, 5 min max)
 *   5. AI confirms pet -> Open 15-min eating monitor window
 *   6. Real-time eating check during window (buzzer if not eating)
 *
 * Triggers:
 *   - Quick tap (<2s)  -> Instant manual dispense (no follow-up)
 *   - Long hold (>=3s) -> Full pipeline (dispense + verify + monitor)
 *   - http://<ESP_IP>/test_feed -> Full pipeline from browser
 *
 * Cancel: Short tap during any active cycle -> abort to IDLE
 */

#include <WiFi.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <RTClib.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <SPI.h>
#include <MFRC522.h>

// ==================== CONFIG ====================
const char* WIFI_SSID     = "AASTMT-Staff";
const char* WIFI_PASSWORD = "Ca1rOc@mpu$2026";
const char* CAM_IP        = "172.24.150.106";
const char* SERVER_IP     = "172.24.149.33";
const int   SERVER_PORT   = 8000;

// !!! REPLACE THIS WITH YOUR ACTUAL TAG UID FROM THE SCANNER SKETCH !!!
const char* AUTHORIZED_TAG = "12:28:33:03";

// Timing
#define LONG_PRESS_MS         3000UL
#define RFID_TIMEOUT_MS       (30UL * 1000UL)          // 30s to scan tag
#define AI_TOTAL_TIMEOUT_MS   (5UL * 60UL * 1000UL)    // 5 min max AI retry window
#define AI_VERDICT_WAIT_MS    8000UL                    // wait up to 8s per AI verdict
#define AI_RETRY_INTERVAL_MS  3000UL                    // wait 3s between AI captures
#define MONITOR_WINDOW_MS     (15UL * 60UL * 1000UL)   // 15 min eating monitor
#define MONITOR_GRACE_MS      (60UL * 1000UL)           // 60s grace
#define CAPTURE_INTERVAL_MS   (10UL * 1000UL)           // every 10s during monitor
#define BUZZER_PULSE_MS       500UL

// Servo config
#define SERVO_CLOSED_DEG   0      // resting angle
#define SERVO_OPEN_DEG     40     // dispense angle
#define SERVO_OPEN_MS      300    // how long to hold open (ms)

// Schedule
int feedingHours[]   = {8, 13, 19};
int feedingMinutes[] = {0, 0, 0};
const int NUM_FEEDINGS = 3;

// ==================== PINS ====================
#define TRIG_PIN     5
#define ECHO_PIN     18
#define I2C_SDA      26
#define I2C_SCL      27
#define SERVO_PIN    13
#define BUZZER_PIN   14
#define BUTTON_PIN   33
#define RFID_SS      15
#define RFID_RST     4
#define RFID_SCK     19
#define RFID_MISO    25
#define RFID_MOSI    23

// ==================== OBJECTS ====================
RTC_DS3231 rtc;
LiquidCrystal_I2C lcd(0x27, 16, 2);
Servo feederServo;
MFRC522 rfid(RFID_SS, RFID_RST);
WebServer server(80);

// ==================== STATE ====================
enum State {
  IDLE,
  DISPENSING,
  WAIT_ULTRASONIC,
  WAIT_RFID,
  WAIT_AI,
  MONITORING
};
State currentState = IDLE;

unsigned long stateTimer = 0;
unsigned long lastScheduleCheck = 0;
unsigned long monitorStartTime = 0;
unsigned long lastCaptureTime = 0;
unsigned long aiStartTime = 0;
unsigned long lastAiTrigger = 0;
bool aiVerdictReceived = false;
bool aiPetDetected = false;
bool aiPetEating = false;
bool aiTriggerSent = false;
int  lastFedHour = -1;

// Buzzer non-blocking
bool buzzerActive = false;
unsigned long buzzerLastToggle = 0;
bool buzzerPinHigh = false;

// ==================== HELPERS ====================
void to12Hour(int h24, int& h12, const char*& ampm) {
  if (h24 == 0)        { h12 = 12; ampm = "AM"; }
  else if (h24 < 12)   { h12 = h24; ampm = "AM"; }
  else if (h24 == 12)  { h12 = 12; ampm = "PM"; }
  else                 { h12 = h24 - 12; ampm = "PM"; }
}

void setBuzzer(bool on) {
  if (on == buzzerActive) return;
  buzzerActive = on;
  if (!on) {
    digitalWrite(BUZZER_PIN, LOW);
    buzzerPinHigh = false;
  } else {
    buzzerLastToggle = millis();
    digitalWrite(BUZZER_PIN, HIGH);
    buzzerPinHigh = true;
  }
}

void updateBuzzer() {
  if (!buzzerActive) return;
  if (millis() - buzzerLastToggle >= BUZZER_PULSE_MS) {
    buzzerLastToggle = millis();
    buzzerPinHigh = !buzzerPinHigh;
    digitalWrite(BUZZER_PIN, buzzerPinHigh ? HIGH : LOW);
  }
}

void cancelToIdle(const char* reason) {
  Serial.printf("CANCEL -> %s\n", reason);
  setBuzzer(false);
  notifyServer(String("cancel_") + reason);
  lcdMessage("Cancelled", reason);
  delay(1500);
  currentState = IDLE;
}

void startFullFeedPipeline(const char* trigger) {
  Serial.printf(">>> PIPELINE TRIGGERED (%s) <<<\n", trigger);
  setBuzzer(false);
  currentState = DISPENSING;
  stateTimer = millis();
}

// ==================== SETUP ====================
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Pet Feeder v5 Booting ===");

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  digitalWrite(BUZZER_PIN, LOW);

  Wire.begin(I2C_SDA, I2C_SCL);
  Wire.setClock(100000);

  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Pet Feeder v5");
  lcd.setCursor(0, 1);
  lcd.print("Booting...");

  if (!rtc.begin()) {
    Serial.println("RTC not found!");
    lcd.clear();
    lcd.print("RTC ERROR");
    while (1) delay(100);
  }
  if (rtc.lostPower()) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }

  feederServo.attach(SERVO_PIN);
  feederServo.write(SERVO_CLOSED_DEG);

  // RFID init
  SPI.begin(RFID_SCK, RFID_MISO, RFID_MOSI, RFID_SS);
  rfid.PCD_Init();
  byte v = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  Serial.printf("RC522 version: 0x%02X\n", v);
  if (v == 0x00 || v == 0xFF) {
    Serial.println("WARNING: RC522 not responding! Check wiring.");
  } else {
    Serial.println("RC522 OK");
  }

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lcd.clear();
  lcd.print("WiFi connecting");
  int retries = 0;
  while (WiFi.status() != WL_CONNECTED && retries < 30) {
    delay(500);
    Serial.print(".");
    retries++;
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi: " + WiFi.localIP().toString());
    lcd.clear();
    lcd.print("WiFi OK");
    lcd.setCursor(0, 1);
    lcd.print(WiFi.localIP());
    delay(2000);
  } else {
    Serial.println("\nWiFi failed");
    lcd.clear();
    lcd.print("WiFi FAILED");
    delay(2000);
  }

  server.on("/ai_result", HTTP_POST, handleAiResult);
  server.on("/test_feed", HTTP_GET, handleTestFeedEndpoint);
  server.on("/", HTTP_GET, handleRoot);
  server.begin();

  Serial.println("=== Ready ===");
  Serial.printf("Authorized tag: %s\n", AUTHORIZED_TAG);
  Serial.println("Triggers:");
  Serial.println("  - Quick tap: instant dispense");
  Serial.println("  - Hold 3s : full pipeline");
  Serial.printf("  - http://%s/test_feed\n", WiFi.localIP().toString().c_str());

  lcd.clear();
}

// ==================== LOOP ====================
void loop() {
  server.handleClient();
  updateBuzzer();

  // Debug print every 1s
  static unsigned long lastDebug = 0;
  if (millis() - lastDebug > 1000) {
    float d = readUltrasonic();
    DateTime now = rtc.now();
    int h12; const char* ampm;
    to12Hour(now.hour(), h12, ampm);
    const char* stateNames[] = {"IDLE","DISPENSE","WAIT_US","WAIT_RFID","WAIT_AI","MONITOR"};
    Serial.printf("Time: %02d:%02d:%02d %s | Distance: %.1f cm | State: %s | Buzz: %d\n",
                  h12, now.minute(), now.second(), ampm,
                  d, stateNames[currentState], buzzerActive ? 1 : 0);
    lastDebug = millis();
  }

  // LCD update for IDLE state only
  static unsigned long lastLcdUpdate = 0;
  if (millis() - lastLcdUpdate > 1000) {
    if (currentState == IDLE) updateLcdIdle();
    lastLcdUpdate = millis();
  }

  // Button: short tap vs long hold
  static unsigned long buttonPressStart = 0;
  static bool buttonWasPressed = false;
  static bool longPressFired = false;
  bool pressed = (digitalRead(BUTTON_PIN) == LOW);

  if (pressed && !buttonWasPressed) {
    delay(50);
    if (digitalRead(BUTTON_PIN) == LOW) {
      buttonPressStart = millis();
      buttonWasPressed = true;
      longPressFired = false;
    }
  } else if (pressed && buttonWasPressed && !longPressFired) {
    if (millis() - buttonPressStart >= LONG_PRESS_MS) {
      Serial.println("LONG PRESS");
      lcdMessage("Long press!", "Starting test");
      delay(500);
      longPressFired = true;
      if (currentState == IDLE) {
        startFullFeedPipeline("long_press");
      } else {
        Serial.println("Already in cycle, ignoring long press");
      }
    }
  } else if (!pressed && buttonWasPressed) {
    unsigned long heldFor = millis() - buttonPressStart;
    buttonWasPressed = false;
    if (!longPressFired && heldFor >= 50 && heldFor < LONG_PRESS_MS) {
      // Short tap
      if (currentState == IDLE) {
        Serial.println("SHORT TAP -> manual dispense");
        manualDispense();
      } else {
        Serial.println("SHORT TAP during cycle -> CANCEL");
        cancelToIdle("user_cancel");
      }
    }
  }

  // State machine
  switch (currentState) {
    case IDLE:            handleIdle();           break;
    case DISPENSING:      handleDispensing();     break;
    case WAIT_ULTRASONIC: handleWaitUltrasonic(); break;
    case WAIT_RFID:       handleWaitRfid();       break;
    case WAIT_AI:         handleWaitAi();         break;
    case MONITORING:      handleMonitoring();     break;
  }
}

// ==================== STATE HANDLERS ====================
void handleIdle() {
  if (millis() - lastScheduleCheck > 10000) {
    lastScheduleCheck = millis();
    DateTime now = rtc.now();
    for (int i = 0; i < NUM_FEEDINGS; i++) {
      if (now.hour() == feedingHours[i] &&
          now.minute() == feedingMinutes[i] &&
          lastFedHour != now.hour()) {
        lastFedHour = now.hour();
        startFullFeedPipeline("schedule");
        return;
      }
    }
  }
}

void handleDispensing() {
  lcdMessage("Dispensing...", "Open the door");
  Serial.println("Opening servo");
  feederServo.write(SERVO_OPEN_DEG);
  delay(SERVO_OPEN_MS);
  feederServo.write(SERVO_CLOSED_DEG);
  Serial.println("Dispensed");
  notifyServer("dispensed");

  currentState = WAIT_ULTRASONIC;
  stateTimer = millis();
}

void handleWaitUltrasonic() {
  static unsigned long lastLcdUpdate = 0;
  if (millis() - lastLcdUpdate > 1000) {
    unsigned long waitedSec = (millis() - stateTimer) / 1000;
    char line2[17];
    snprintf(line2, sizeof(line2), "Waiting %lus", waitedSec);
    lcdMessage("Pet? approach", line2);
    lastLcdUpdate = millis();
  }

  float distance = readUltrasonic();
  if (distance > 0 && distance < 30) {
    Serial.println("Ultrasonic: pet detected");
    notifyServer("ultrasonic_detected");
    currentState = WAIT_RFID;
    stateTimer = millis();
  }
}

void handleWaitRfid() {
  static unsigned long lastLcdUpdate = 0;

  if (millis() - lastLcdUpdate > 500) {
    unsigned long left = (RFID_TIMEOUT_MS - (millis() - stateTimer)) / 1000;
    char line2[17];
    snprintf(line2, sizeof(line2), "Tag: %lus left", left);
    lcdMessage("Scan tag...", line2);
    lastLcdUpdate = millis();
  }

  if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) {
    String uid = "";
    for (byte i = 0; i < rfid.uid.size; i++) {
      if (i > 0) uid += ":";
      if (rfid.uid.uidByte[i] < 0x10) uid += "0";
      uid += String(rfid.uid.uidByte[i], HEX);
    }
    uid.toUpperCase();
    uid.trim();

    String authorized = AUTHORIZED_TAG;
    authorized.toUpperCase();
    authorized.trim();

    Serial.println("Tag scanned: " + uid);
    Serial.println("Authorized : " + authorized);

    rfid.PICC_HaltA();

    if (uid.equals(authorized)) {
      Serial.println("Tag authorized!");
      notifyServer("rfid_verified");
      currentState = WAIT_AI;
      stateTimer = millis();
      aiStartTime = millis();
      lastAiTrigger = 0;
      aiTriggerSent = false;
      aiVerdictReceived = false;
    } else {
      Serial.println("Wrong tag!");
      cancelToIdle("wrong_tag");
    }
  } else if (millis() - stateTimer > RFID_TIMEOUT_MS) {
    cancelToIdle("rfid_timeout");
  }
}

void handleWaitAi() {
  static unsigned long lastLcdUpdate = 0;
  if (millis() - lastLcdUpdate > 1000) {
    unsigned long elapsed = (millis() - aiStartTime) / 1000;
    char line2[17];
    snprintf(line2, sizeof(line2), "Trying %lus", elapsed);
    lcdMessage("AI verifying...", line2);
    lastLcdUpdate = millis();
  }

  if (millis() - aiStartTime > AI_TOTAL_TIMEOUT_MS) {
    cancelToIdle("ai_max_timeout");
    return;
  }

  if (!aiTriggerSent &&
      (lastAiTrigger == 0 || millis() - lastAiTrigger >= AI_RETRY_INTERVAL_MS)) {
    Serial.println("Triggering AI capture...");
    aiVerdictReceived = false;
    triggerCamera();
    aiTriggerSent = true;
    lastAiTrigger = millis();
    return;
  }

  if (aiTriggerSent) {
    if (aiVerdictReceived) {
      if (aiPetDetected) {
        Serial.println("AI confirmed pet -> MONITORING");
        notifyServer("ai_verified");
        currentState = MONITORING;
        monitorStartTime = millis();
        lastCaptureTime = millis();
        return;
      } else {
        Serial.println("AI: no pet, will retry...");
        aiTriggerSent = false;
      }
    } else if (millis() - lastAiTrigger > AI_VERDICT_WAIT_MS) {
      Serial.println("AI verdict timeout, will retry...");
      aiTriggerSent = false;
    }
  }
}

void handleMonitoring() {
  unsigned long elapsed = millis() - monitorStartTime;
  unsigned long remaining = (elapsed < MONITOR_WINDOW_MS) ?
                            (MONITOR_WINDOW_MS - elapsed) / 1000 : 0;
  bool inGrace = (elapsed < MONITOR_GRACE_MS);

  static unsigned long lastLcdMonitor = 0;
  if (millis() - lastLcdMonitor > 1000) {
    char line1[17], line2[17];
    if (inGrace) {
      unsigned long graceLeft = (MONITOR_GRACE_MS - elapsed) / 1000;
      snprintf(line1, sizeof(line1), "Grace: %lus", graceLeft);
    } else {
      snprintf(line1, sizeof(line1), "%s", buzzerActive ? "NOT EATING!" : "Eating OK");
    }
    snprintf(line2, sizeof(line2), "%lum %lus left",
             remaining / 60, remaining % 60);
    lcdMessage(line1, line2);
    lastLcdMonitor = millis();
  }

  if (elapsed >= MONITOR_WINDOW_MS) {
    Serial.println("Monitor window ended");
    setBuzzer(false);
    notifyServer("monitor_ended");
    lcdMessage("Window ended", "");
    delay(2000);
    currentState = IDLE;
    return;
  }

  if (inGrace) return;

  if (millis() - lastCaptureTime >= CAPTURE_INTERVAL_MS) {
    lastCaptureTime = millis();
    Serial.printf("Eating check (elapsed: %lus)\n", elapsed / 1000);
    aiVerdictReceived = false;
    triggerCamera();

    unsigned long waitStart = millis();
    while (!aiVerdictReceived && millis() - waitStart < AI_VERDICT_WAIT_MS) {
      server.handleClient();
      updateBuzzer();
      delay(50);
    }

    if (aiVerdictReceived) {
      if (aiPetEating) {
        Serial.println("Pet eating -> buzzer OFF");
        setBuzzer(false);
        notifyServer("eating");
      } else {
        Serial.println("Pet NOT eating -> buzzer ON");
        setBuzzer(true);
        notifyServer("not_eating");
      }
    } else {
      Serial.println("AI no response - keep current buzzer state");
    }
  }
}

// ==================== HELPERS ====================
float readUltrasonic() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  long duration = pulseIn(ECHO_PIN, HIGH, 25000);
  if (duration == 0) return -1;
  return duration * 0.0343 / 2.0;
}

void manualDispense() {
  lcdMessage("Manual feed", "");
  feederServo.write(SERVO_OPEN_DEG);
  delay(SERVO_OPEN_MS);
  feederServo.write(SERVO_CLOSED_DEG);
  notifyServer("manual_dispense");
  delay(1500);
}

void lcdMessage(const String& line1, const String& line2) {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(line1);
  lcd.setCursor(0, 1);
  lcd.print(line2);
}

void updateLcdIdle() {
  if (currentState != IDLE) return;
  DateTime now = rtc.now();
  int h12; const char* ampm;
  to12Hour(now.hour(), h12, ampm);
  char buf[17];
  snprintf(buf, sizeof(buf), "%2d:%02d:%02d %s",
           h12, now.minute(), now.second(), ampm);
  lcd.setCursor(0, 0);
  lcd.print("Pet Feeder      ");
  lcd.setCursor(0, 1);
  lcd.print(buf);
  lcd.print("  ");
}

void triggerCamera() {
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http;
  String url = "http://" + String(CAM_IP) + "/capture";
  http.begin(url);
  http.setTimeout(5000);
  int code = http.GET();
  Serial.printf("Camera trigger: HTTP %d\n", code);
  http.end();
}

void notifyServer(const String& event) {
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http;
  String url = "http://" + String(SERVER_IP) + ":" + String(SERVER_PORT) + "/event";
  http.begin(url);
  http.addHeader("Content-Type", "application/json");
  String state = "";
  switch (currentState) {
    case IDLE:            state = "IDLE";      break;
    case DISPENSING:      state = "DISPENSE";  break;
    case WAIT_ULTRASONIC: state = "WAIT_US";   break;
    case WAIT_RFID:       state = "WAIT_RFID"; break;
    case WAIT_AI:         state = "WAIT_AI";   break;
    case MONITORING:      state = "MONITOR";   break;
  }
  String payload = "{\"event\":\"" + event + "\",\"state\":\"" + state + "\"}";
  http.POST(payload);
  http.end();
}

void handleAiResult() {
  if (!server.hasArg("plain")) {
    server.send(400, "text/plain", "no body");
    return;
  }
  String body = server.arg("plain");
  Serial.println("AI result: " + body);
  StaticJsonDocument<200> doc;
  if (deserializeJson(doc, body) == DeserializationError::Ok) {
    aiPetDetected = doc["detected"] | false;
    aiPetEating   = doc["eating"]   | false;
    aiVerdictReceived = true;
    server.send(200, "application/json", "{\"ok\":true}");
  } else {
    server.send(400, "text/plain", "bad json");
  }
}

void handleTestFeedEndpoint() {
  if (currentState != IDLE) {
    server.send(409, "text/plain", "Already in feed cycle");
    return;
  }
  startFullFeedPipeline("URL");
  server.send(200, "text/plain", "Pipeline triggered. Watch the LCD.");
}

void handleRoot() {
  String html = "<!DOCTYPE html><html><head><title>Pet Feeder</title></head>";
  html += "<body style='font-family:sans-serif;background:#222;color:#eee;padding:30px;text-align:center;'>";
  html += "<h1>Pet Feeder Main ESP32 v5</h1>";
  const char* stateNames[] = {"IDLE","DISPENSE","WAIT_ULTRASONIC","WAIT_RFID","WAIT_AI","MONITOR"};
  html += "<p>State: <b>" + String(stateNames[currentState]) + "</b></p>";
  html += "<p>Buzzer: <b>" + String(buzzerActive ? "ON" : "OFF") + "</b></p>";
  html += "<p><a href='/test_feed' style='display:inline-block;padding:15px 30px;background:#4caf50;color:white;text-decoration:none;border-radius:5px;font-size:18px;'>Trigger Full Feed Test</a></p>";
  html += "</body></html>";
  server.send(200, "text/html", html);
}
