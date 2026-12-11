#include <esp_now.h>
#include <WiFi.h>
#include <esp_wifi.h> 
#include <Wire.h>

// Широковещательный адрес: гарантированно долетит до большой ESP32 на 1-м канале
uint8_t receiverAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}; 

typedef struct struct_message {
    float ax;
    float ay;
    float az;
} struct_message;

struct_message myData;
esp_now_peer_info_t peerInfo;

// --- ВАША ТОЧНАЯ РАСПИНОВКА НА ESP32-C3 ---
const int vccPin = 21; // VCC датчика
const int gndPin = 20; // GND датчика
const int sclPin = 9;  // SCL датчика
const int sdaPin = 10; // SDI (SDA) датчика
// -----------------------------------------

int MPU_addr = 0x68; // Автоматически переключится на 0x69, если нужно

void OnDataSent(const wifi_tx_info_t *info, esp_now_send_status_t status) {}

bool initMPU() {
  // Проверяем стандартный адрес 0x68
  Wire.beginTransmission(0x68);
  if (Wire.endTransmission() == 0) {
    MPU_addr = 0x68;
  } else {
    // Проверяем запасной адрес 0x69
    Wire.beginTransmission(0x69);
    if (Wire.endTransmission() == 0) {
      MPU_addr = 0x69;
    } else {
      return false; // Датчик не ответил ни по одному адресу
    }
  }

  // Пробуждение датчика MPU
  Wire.beginTransmission(MPU_addr);
  Wire.write(0x6B); 
  Wire.write(0);    
  Wire.endTransmission(true);
  return true;
}

void setup() {
  // 1. СРАЗУ ПОДАЁМ ПИТАНИЕ НА ДАТЧИК ЧЕРЕЗ ПИНЫ 21 И 20!
  pinMode(gndPin, OUTPUT);
  digitalWrite(gndPin, LOW);  // Пин 20 становится землёй (GND)
  
  pinMode(vccPin, OUTPUT);
  digitalWrite(vccPin, HIGH); // Пин 21 подаёт +3.3В (VCC)
  delay(100); // Даём датчику проснуться

  Serial.begin(115200);
  for (int i = 0; i < 20; i++) { 
    if (Serial) break;
    delay(50);
  }

  // 2. Запуск Wi-Fi и жёсткая установка 1-го канала
  WiFi.mode(WIFI_STA);
  esp_wifi_start();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE); 
  esp_wifi_set_promiscuous(false);

  // 3. Запуск I2C на ваших пинах SDA=10, SCL=9
  Wire.begin(sdaPin, sclPin); 
  delay(200);

  if (initMPU()) {
    Serial.printf("✓ Датчик MPU успешно найден по адресу 0x%02X!\n", MPU_addr);
  } else {
    Serial.println("⚠️ Датчик не ответил. Проверьте контакты 21, 20, 9, 10.");
  }

  // 4. Инициализация ESP-NOW
  if (esp_now_init() != ESP_OK) {
    Serial.println("Error initializing ESP-NOW");
    return;
  }

  esp_now_register_send_cb(OnDataSent);

  memset(&peerInfo, 0, sizeof(peerInfo));
  memcpy(peerInfo.peer_addr, receiverAddress, 6);
  peerInfo.channel = 1; 
  peerInfo.encrypt = false;
  
  esp_now_add_peer(&peerInfo);
  esp_wifi_set_max_tx_power(84);
}

void loop() {
  bool mpuReady = false;

  Wire.beginTransmission(MPU_addr);
  Wire.write(0x3B); 
  
  if (Wire.endTransmission(false) == 0) {
    Wire.requestFrom(MPU_addr, 6, true);
    if (Wire.available() >= 6) {
      int16_t raw_ax = Wire.read() << 8 | Wire.read();
      int16_t raw_ay = Wire.read() << 8 | Wire.read();
      int16_t raw_az = Wire.read() << 8 | Wire.read();

      myData.ax = raw_ax / 16384.0;
      myData.ay = raw_ay / 16384.0;
      myData.az = raw_az / 16384.0;
      mpuReady = true; 
    }
  }

  if (!mpuReady) {
    myData.ax = 7.77;
    myData.ay = 7.77; 
    myData.az = 7.77;
    
    Wire.end();
    delay(50);
    Wire.begin(sdaPin, sclPin);
    initMPU(); 
  }

  esp_now_send(receiverAddress, (uint8_t *) &myData, sizeof(myData));
  
  if (mpuReady) {
    Serial.printf("[ДАТЧИК] X=%.2f Y=%.2f Z=%.2f\n", myData.ax, myData.ay, myData.az);
  } else {
    Serial.println("[ТЕСТ СВЯЗИ] Отправка 7.77...");
  }

  delay(100);
}
