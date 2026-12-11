#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <esp_now.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <time.h>
#include <math.h>

// === ВПИШИТЕ ДАННЫЕ ВАШЕГО ДОМАШНЕГО WI-FI (ТОЛЬКО 2.4 ГГц) ===
const char* WIFI_SSID = "iPhone (Дарья)";
const char* WIFI_PASS = "12345678";
// ==============================================================

// --- ВАШИ РАБОЧИЕ ПИНЫ ---
#define TFT_CS     15
#define TFT_DC     27
#define TFT_RST    4
#define TFT_MOSI   23-
#define TFT_CLK    19
#define AUDIO_PIN  13

#define T_CLK      19
#define T_CS       33
#define T_DIN      23
#define T_OUT      18

#define SERVO_PIN  17  // Оранжевый провод на TX2 (GPIO 17)
// --------------------------

Adafruit_ILI9341 tft = Adafruit_ILI9341(TFT_CS, TFT_DC, TFT_MOSI, TFT_CLK, TFT_RST);

typedef struct struct_message {
  float ax;
  float ay;
  float az;
} struct_message;

struct_message incomingData;
volatile bool newDataReceived = false;
unsigned long lastPacketTime = 0;

// --- ПЕРЕМЕННЫЕ АЛГОРИТМА ФАЗ СНА ---
float prevAx = 0, prevAy = 0, prevAz = 0;
bool firstSample = true;

float activityScore = 0.0;
const float NOISE_DEADZONE = 0.04;
const float ACTIVITY_THRESHOLD = 18.0;
const int SMART_WINDOW_MIN = 30;
bool lightSleepDetected = false;

// --- ПЕРЕМЕННЫЕ ЧАСОВ И БУДИЛЬНИКА ---
int curHour = 12;
int curMin  = 0;
int curSec  = 0;
unsigned long lastTick = 0;
unsigned long lastNtpSync = 0;
bool timeSynced = false;

int alarmHour = 7;
int alarmMin  = 30;
bool alarmEnabled = true;
bool alarmRinging = false;
bool triggeredThisMinute = false;
bool isSmartWake = false;

// --- УПРАВЛЕНИЕ СЕРВОПРИВОДОМ 360° (ПО ВРЕМЕНИ) ---
// direction: 1 = вперёд (замкнуть контакт), -1 = назад (разомкнуть), 0 = стоп
void moveServo360(int direction, int durationMs) {
  if (direction == 0) {
    ledcWrite(SERVO_PIN, 0); // Полное отключение импульсов — мотор 100% стоит!
    return;
  }
  
  // 1000 мкс = вращение в одну сторону, 2000 мкс = в другую сторону
  int pulseWidthUs = (direction > 0) ? 1000 : 2000;
  uint32_t duty = (uint32_t)pulseWidthUs * 65535 / 20000;
  
  ledcWrite(SERVO_PIN, duty);
  delay(durationMs);
  ledcWrite(SERVO_PIN, 0); // Останавливаем мотор после поворота
}

void OnDataRecv(const esp_now_recv_info_t *info, const uint8_t *incomingDataPtr, int len) {
  if (len >= sizeof(incomingData)) {
    memcpy(&incomingData, incomingDataPtr, sizeof(incomingData));
    newDataReceived = true;
    lastPacketTime = millis();
  }
}

void syncTimeFromNTP() {
  struct tm timeinfo;
  if (getLocalTime(&timeinfo, 500)) {
    curHour = timeinfo.tm_hour;
    curMin  = timeinfo.tm_min;
    curSec  = timeinfo.tm_sec;
    timeSynced = true;
    lastNtpSync = millis();
  }
}

void processSleepData() {
  if (incomingData.ax > 7.0 && incomingData.ay > 7.0) return;

  if (firstSample) {
    prevAx = incomingData.ax;
    prevAy = incomingData.ay;
    prevAz = incomingData.az;
    firstSample = false;
    return;
  }

  float dx = incomingData.ax - prevAx;
  float dy = incomingData.ay - prevAy;
  float dz = incomingData.az - prevAz;
  float delta = sqrt(dx * dx + dy * dy + dz * dz);

  prevAx = incomingData.ax;
  prevAy = incomingData.ay;
  prevAz = incomingData.az;

  if (delta > NOISE_DEADZONE) {
    activityScore += (delta - NOISE_DEADZONE) * 25.0;
    if (activityScore > 100.0) activityScore = 100.0;
  } else {
    activityScore *= 0.94;
    if (activityScore < 0.1) activityScore = 0.0;
  }

  lightSleepDetected = (activityScore >= ACTIVITY_THRESHOLD);
}

uint16_t readTouchSafe(uint8_t command) {
  uint16_t value = 0;
  digitalWrite(TFT_CS, HIGH);
  pinMode(T_CLK, OUTPUT);
  pinMode(T_DIN, OUTPUT);
  pinMode(T_CS, OUTPUT);
  pinMode(T_OUT, INPUT);

  digitalWrite(T_CLK, LOW);
  digitalWrite(T_CS, LOW);
  delayMicroseconds(5);

  for (int i = 7; i >= 0; i--) {
    digitalWrite(T_DIN, (command >> i) & 1);
    delayMicroseconds(2);
    digitalWrite(T_CLK, HIGH);
    delayMicroseconds(5);
    digitalWrite(T_CLK, LOW);
    delayMicroseconds(5);
  }

  digitalWrite(T_CLK, HIGH);
  delayMicroseconds(5);
  digitalWrite(T_CLK, LOW);
  delayMicroseconds(5);

  for (int i = 11; i >= 0; i--) {
    digitalWrite(T_CLK, HIGH);
    delayMicroseconds(5);
    if (digitalRead(T_OUT)) value |= (1 << i);
    digitalWrite(T_CLK, LOW);
    delayMicroseconds(5);
  }

  digitalWrite(T_CS, HIGH);
  digitalWrite(TFT_CLK, LOW);
  delayMicroseconds(10);
  return value;
}

void clickSound() {
  ledcWrite(AUDIO_PIN, 35);
  delay(45);
  ledcWrite(AUDIO_PIN, 0);
}

void drawClock() {
  tft.setTextColor(ILI9341_WHITE, ILI9341_BLACK);
  tft.setTextSize(4);
  tft.setCursor(15, 20);
  
  char buf[10];
  sprintf(buf, "%02d:%02d:%02d", curHour, curMin, curSec);
  tft.print(buf);
}

void drawAlarmTime() {
  tft.setTextColor(alarmEnabled ? ILI9341_CYAN : ILI9341_DARKGREY, ILI9341_BLACK);
  tft.setTextSize(4);
  tft.setCursor(100, 114);
  
  char buf[6];
  sprintf(buf, "%02d:%02d", alarmHour, alarmMin);
  tft.print(buf);
}

void drawToggleButton() {
  uint16_t btnColor = alarmEnabled ? ILI9341_DARKGREEN : ILI9341_MAROON;
  tft.fillRoundRect(230, 14, 78, 42, 8, btnColor);
  tft.drawRoundRect(230, 14, 78, 42, 8, ILI9341_WHITE);
  
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(alarmEnabled ? 255 : 250, 28);
  tft.print(alarmEnabled ? "ON" : "OFF");
}

void drawSleepStatus() {
  tft.setTextSize(1);
  tft.setCursor(16, 165);

  if (lastPacketTime == 0 || millis() - lastPacketTime > 2000) {
    uint8_t ch;
    wifi_second_chan_t second;
    esp_wifi_get_channel(&ch, &second);

    tft.setTextColor(ILI9341_ORANGE, ILI9341_BLACK);
    char waitBuf[48];
    sprintf(waitBuf, "Waiting sensor (Ch:%d) | %s    ", ch, timeSynced ? "NTP:OK" : "NO NET");
    tft.print(waitBuf);
    return;
  }

  int currentTotalMin = curHour * 60 + curMin;
  int alarmTotalMin   = alarmHour * 60 + alarmMin;
  int diff = alarmTotalMin - currentTotalMin;
  if (diff < 0) diff += 1440;
  bool inWindow = (alarmEnabled && diff > 0 && diff <= SMART_WINDOW_MIN);

  tft.setTextColor(lightSleepDetected ? ILI9341_YELLOW : ILI9341_GREEN, ILI9341_BLACK);
  char buf[52];
  sprintf(buf, "Act:%4.1f/%2.0f | %s | %s   ", 
          activityScore, 
          ACTIVITY_THRESHOLD,
          lightSleepDetected ? "LIGHT" : "DEEP ",
          inWindow ? "WIN:ON" : "WIN:OFF");
  tft.print(buf);
}

void drawMainScreen() {
  tft.fillScreen(ILI9341_BLACK);
  tft.drawRoundRect(2, 2, 316, 236, 10, ILI9341_CYAN);
  tft.drawLine(10, 72, 310, 72, ILI9341_DARKGREY);

  tft.setTextColor(ILI9341_YELLOW);
  tft.setTextSize(2);
  tft.setCursor(105, 82);
  tft.print("SET ALARM");

  tft.fillRoundRect(15, 104, 35, 50, 6, ILI9341_NAVY);
  tft.drawRoundRect(15, 104, 35, 50, 6, ILI9341_CYAN);
  tft.setTextColor(ILI9341_WHITE); tft.setTextSize(3);
  tft.setCursor(24, 118); tft.print("-");

  tft.fillRoundRect(55, 104, 35, 50, 6, ILI9341_NAVY);
  tft.drawRoundRect(55, 104, 35, 50, 6, ILI9341_CYAN);
  tft.setCursor(64, 118); tft.print("+");

  tft.fillRoundRect(230, 104, 35, 50, 6, ILI9341_NAVY);
  tft.drawRoundRect(230, 104, 35, 50, 6, ILI9341_CYAN);
  tft.setCursor(239, 118); tft.print("-");

  tft.fillRoundRect(270, 104, 35, 50, 6, ILI9341_NAVY);
  tft.drawRoundRect(270, 104, 35, 50, 6, ILI9341_CYAN);
  tft.setCursor(279, 118); tft.print("+");

  tft.fillRoundRect(105, 194, 115, 32, 6, ILI9341_DARKGREY);
  tft.setTextSize(2);
  tft.setCursor(135, 203);
  tft.print("TEST");

  drawClock();
  drawToggleButton();
  drawAlarmTime();
  drawSleepStatus();
}

void drawRingingScreen() {
  tft.fillScreen(isSmartWake ? ILI9341_DARKGREEN : ILI9341_RED);
  tft.drawRect(6, 6, 308, 228, ILI9341_WHITE);
  
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(4);
  tft.setCursor(55, 45);
  tft.print("WAKE UP!");

  tft.setTextSize(2);
  tft.setCursor(isSmartWake ? 65 : 85, 92);
  tft.print(isSmartWake ? "SMART LIGHT SLEEP" : "EXACT ALARM TIME");

  tft.fillRoundRect(50, 140, 220, 65, 12, ILI9341_BLACK);
  tft.drawRoundRect(50, 140, 220, 65, 12, ILI9341_WHITE);
  tft.setTextSize(3);
  tft.setCursor(75, 161);
  tft.print("STOP ALARM");
}

void triggerAlarm() {
  alarmRinging = true;
  triggeredThisMinute = true;
  drawRingingScreen();
  moveServo360(1, 250); // Поворачиваем рычажок вперёд (на 0.25 сек) к контакту!
}

void checkAlarmLogic() {
  if (!alarmEnabled || alarmRinging) return;

  int currentTotalMin = curHour * 60 + curMin;
  int alarmTotalMin   = alarmHour * 60 + alarmMin;
  int diff = alarmTotalMin - currentTotalMin;
  if (diff < 0) diff += 1440;

  if (diff > 0 && diff <= SMART_WINDOW_MIN && lightSleepDetected && !triggeredThisMinute) {
    isSmartWake = true;
    triggerAlarm();
    return;
  }

  if (curHour == alarmHour && curMin == alarmMin) {
    if (!triggeredThisMinute) {
      isSmartWake = false;
      triggerAlarm();
    }
  } else {
    triggeredThisMinute = false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(T_CS, OUTPUT);
  digitalWrite(T_CS, HIGH);

  pinMode(TFT_RST, OUTPUT);
  digitalWrite(TFT_RST, HIGH);
  delay(50);
  digitalWrite(TFT_RST, LOW);
  delay(50);
  digitalWrite(TFT_RST, HIGH);
  delay(150);

  tft.begin();
  tft.setRotation(1);
  tft.fillScreen(ILI9341_BLACK);
  tft.setTextColor(ILI9341_CYAN);
  tft.setTextSize(2);
  tft.setCursor(35, 105);
  tft.print("Connecting Wi-Fi...");

  // 1. Настраиваем сервопривод 360° и сразу выключаем его (чтобы стоял неподвижно!)
  ledcAttachChannel(SERVO_PIN, 50, 16, 5);
  moveServo360(0, 0);

  // 2. Подключаемся к домашнему Wi-Fi
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    configTime(10800, 0, "pool.ntp.org", "time.nist.gov");
    for (int i = 0; i < 10; i++) {
      syncTimeFromNTP();
      if (timeSynced) break;
      delay(300);
    }
  } else {
    esp_wifi_set_promiscuous(true);
    esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
esp_wifi_set_promiscuous(false);
}
// 3. Инициализируем ESP-NOW и звук
if (esp_now_init() == ESP_OK) {
esp_now_register_recv_cb(OnDataRecv);
}
esp_wifi_set_ps(WIFI_PS_NONE);
ledcAttachChannel(AUDIO_PIN, 2800, 8, 4);
drawMainScreen();
lastTick = millis();
}
unsigned long lastStatusDraw = 0;
void loop() {
if (millis() - lastTick >= 1000) {
lastTick += 1000;
curSec++;
if (curSec >= 60) {
curSec = 0;
curMin++;
if (curMin >= 60) {
curMin = 0;
curHour = (curHour + 1) % 24;
}
}
if (!alarmRinging) {
drawClock();
}
checkAlarmLogic();
}
if (WiFi.status() == WL_CONNECTED && millis() - lastNtpSync >= 1800000) {
syncTimeFromNTP();
}
if (newDataReceived) {
newDataReceived = false;
processSleepData();
checkAlarmLogic();
if (!alarmRinging && millis() - lastStatusDraw >= 250) {
lastStatusDraw = millis();
drawSleepStatus();
}
} else if (!alarmRinging && lastPacketTime != 0 && millis() - lastPacketTime > 2000 && millis() - lastStatusDraw >= 500) {
lastStatusDraw = millis();
drawSleepStatus();
}
if (alarmRinging) {
if ((millis() / 300) % 2 == 0) {
ledcWrite(AUDIO_PIN, 35);
} else {
ledcWrite(AUDIO_PIN, 0);
}
}
uint16_t z = readTouchSafe(0xB1);
if (z > 80 && z < 4050) {
uint16_t rawX = readTouchSafe(0x91);
uint16_t rawY = readTouchSafe(0xD1);
int x = constrain(map(rawX, 3770, 440, 0, 320), 0, 319);
int y = constrain(map(rawY, 3560, 540, 0, 240), 0, 239);
if (alarmRinging) {
alarmRinging = false;
lightSleepDetected = false;
activityScore = 0.0;
ledcWrite(AUDIO_PIN, 0);
moveServo360(-1, 250); // Отводим рычажок назад (0.25 сек) от контакта!
delay(200);
while (readTouchSafe(0xB1) > 80) {
delay(20);
}
delay(50);
drawMainScreen();
lastTick = millis();
return;
}
if (x >= 225 && y <= 68) {
alarmEnabled = !alarmEnabled;
triggeredThisMinute = false;
drawToggleButton();
drawSleepStatus();
clickSound();
delay(250);
}
else if (y >= 95 && y <= 170 && x >= 5 && x <= 98) {
if (x < 52) alarmHour = (alarmHour + 23) % 24;
else        alarmHour = (alarmHour + 1) % 24;
triggeredThisMinute = false;
drawAlarmTime();
drawSleepStatus();
clickSound();
delay(180);
}
else if (y >= 95 && y <= 170 && x >= 222 && x <= 315) {
if (x < 267) alarmMin = (alarmMin + 59) % 60;
else         alarmMin = (alarmMin + 1) % 60;
triggeredThisMinute = false;
drawAlarmTime();
drawSleepStatus();
clickSound();
delay(180);
}
else if (y >= 190 && x >= 105 && x <= 220) {
isSmartWake = false;
triggerAlarm();
delay(300);
}
}
delay(15);
}
