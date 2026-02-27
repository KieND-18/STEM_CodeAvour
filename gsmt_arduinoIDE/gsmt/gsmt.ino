#include <Arduino.h>
#include <Wire.h>
#include <Nokia_5110.h>
#include <Bonezegei_DHT11.h>
#include <WiFi.h>
#include <FirebaseESP32.h>
#include <addons/TokenHelper.h>
#include <addons/RTDBHelper.h>
#include <EEPROM.h>
#include "PMS.h"

// Hardware pins
#define PMSA003_RX 16
#define PMSA003_TX 17
#define LCD_RST 4
#define LCD_CE 32
#define LCD_DC 21
#define LCD_DIN 18
#define LCD_CLK 19
#define DHT11_PIN 23
#define MQ7_PIN 35
#define UART1_TX 1
#define UART1_RX 3

// WiFi & Firebase
#define WIFI_SSID "Nha4"
#define WIFI_PASSWORD "@24680@@"
#define API_KEY "AIzaSyApE5SkRt8Mk_B6I1vqIVwt53PutmLYK88"
#define DATABASE_URL "https://datn-chinh-default-rtdb.firebaseio.com/"

// MQ-7 Parameters
#define RL 10.0       // Load resistance (kΩ)
#define R0_ADDR 0     // EEPROM address for R0
#define CALIBRATION_TIME 30000  // 30s calibration

// Global objects
Nokia_5110 lcd(LCD_RST, LCD_CE, LCD_DC, LCD_DIN, LCD_CLK);
HardwareSerial SerialPMS(2);
PMS pms(SerialPMS);
PMS::DATA pmsData;
Bonezegei_DHT11 dht(DHT11_PIN);
FirebaseData fbdo;
FirebaseAuth auth;
FirebaseConfig config;
bool firebaseReady = false;
// Sensor data
float R0 = 10.0;
float ppm_CO = 0;
float temp = 0;
float hum = 0;
int aqi = 0;

// Timing controls
unsigned long lastSensorUpdate = 0;
unsigned long lastFirebaseUpdate = 0;
bool calibrated = false;
const unsigned long SENSOR_READ_INTERVAL = 5000; // 5 giây
const unsigned long FIREBASE_SEND_INTERVAL = 15000; // 15 giây

unsigned long lastSensorReadTime = 0;
unsigned long lastFirebaseSendTime = 0;

// EPA AQI Table for PM2.5
const struct {
  int I_low;
  int I_high;
  int C_low; 
  int C_high;
} aqiTable[] = {
  {0, 50, 0, 12},
  {51, 100, 12, 35},
  {101, 150, 35, 55},
  {151, 200, 55, 150},
  {201, 300, 150, 250},
  {301, 500, 250, 500}
};

void calibrateMQ7() {
  Serial.println("Calibrating MQ-7...");
  float avg = 0;
  
  for(int i=0; i<100; i++){
    avg += analogRead(MQ7_PIN) * (3.3/4095.0);
    delay(50);
  }
  
  float Vout = avg/100;
  float Rs = (3.3 - Vout)/(Vout/RL);
  R0 = Rs/9.8; // Rs/R0 = 9.8 in clean air
  
  EEPROM.put(R0_ADDR, R0);
  EEPROM.commit();
  calibrated = true;
  Serial.print("Calibrated R0: ");Serial.println(R0);
}

float readCO() {
  float Vout = analogRead(MQ7_PIN) * (3.3 / 4095.0);
  float Rs = (3.3 - Vout) / (Vout / RL);
  float ratio = Rs / R0;

  if (ratio <= 0) return 0;
  
  // Sửa lỗi: Thêm dấu đóng ngoặc cho hàm pow()
  if (ratio > 1.0) {
    return pow(10, (log10(ratio) - 0.6) / (-0.8)); // Dải 10-1000ppm
  }
  return pow(10, (log10(ratio) - 0.2) / (-0.4)); // Dải 0-10ppm
}

int calculateAQI(int pm25) {
  for(int i=0; i<6; i++){
    if(pm25 <= aqiTable[i].C_high){
      return map(pm25, 
                aqiTable[i].C_low, 
                aqiTable[i].C_high,
                aqiTable[i].I_low, 
                aqiTable[i].I_high);
    }
  }
  return 500;
}

void updateLCD() {
  // lcd.clear();
  lcd.setCursor(0,0);
  lcd.print("PM1.0:"); lcd.print(pmsData.PM_AE_UG_1_0);

  lcd.setCursor(0,1);
  lcd.print("PM10:"); lcd.print(pmsData.PM_AE_UG_10_0);

  lcd.setCursor(0,2);
  lcd.print("PM2.5:"); lcd.print(pmsData.PM_AE_UG_2_5);
  
  lcd.setCursor(45,3);
  lcd.print("AQI:"); lcd.print(aqi);
  
  lcd.setCursor(0,3);
  lcd.print("CO:"); lcd.print(ppm_CO,1);
  
  lcd.setCursor(0,4);
  lcd.print("T:"); lcd.print(temp,1); lcd.print("C");
  
  lcd.setCursor(0,5);
  lcd.print("H:"); lcd.print(hum,1); lcd.print("%");
}

void readSensors() {
  if(millis() - lastSensorUpdate >= 5000){
    lastSensorUpdate = millis();

    // Read PMS sensor
    pms.wakeUp();
    pms.requestRead();
    if(pms.readUntil(pmsData)){
      aqi = calculateAQI(pmsData.PM_AE_UG_2_5);

      // Thêm phần gửi UART
      String uartMessage = "";
      if (aqi < 50) {
        uartMessage = "1";
      } else if (aqi < 100) {
        uartMessage = "12";
      } else if (aqi < 150) {
        uartMessage = "123";
      } else if (aqi < 200) {
        uartMessage = "1234";
      } else if (aqi < 300) {
        uartMessage = "12345";
      } else {
        uartMessage = "123456";
      }

      Serial1.println(uartMessage);

      Serial.print("PM1.0 (ug/m3): ");
      Serial.println(pmsData.PM_AE_UG_1_0);
      Serial.print("PM2.5 (ug/m3): ");
      Serial.println(pmsData.PM_AE_UG_2_5);
      Serial.print("PM10 (ug/m3): ");
      Serial.println(pmsData.PM_AE_UG_10_0);
    }
    pms.sleep();

    // Read environmental sensors
    ppm_CO = readCO();
    if(dht.getData()){
      temp = dht.getTemperature();
      hum = dht.getHumidity();
    }
    
    updateLCD();
  }
}

void sendDataToFirebase() {
  if (millis() - lastFirebaseSendTime >= FIREBASE_SEND_INTERVAL) {
    lastFirebaseSendTime = millis();

    Serial.println("--- Gửi Dữ Liệu lên Firebase ---");
    Serial.print("  CO (ppm): ");
    Serial.println(ppm_CO);
    Serial.print("  Độ ẩm: ");
    Serial.println(hum);
    Serial.print("  Nhiệt độ (C): ");
    Serial.println(temp);
    Serial.print("  PM01: ");
    Serial.println(pmsData.PM_AE_UG_1_0);
    Serial.print("  PM25: ");
    Serial.println(pmsData.PM_AE_UG_2_5);
    Serial.print("  PM10: ");
    Serial.println(pmsData.PM_AE_UG_10_0);

    if (!firebaseReady || !Firebase.ready()) {
      Serial.println("Firebase chưa sẵn sàng để gửi dữ liệu");
      return;
    }
    Firebase.setFloat(fbdo, "/monitor/moniCo", ppm_CO);
    Firebase.setFloat(fbdo, "/monitor/moniHumi", hum);
    Firebase.setFloat(fbdo, "/monitor/moniTemp", temp);
    Firebase.setInt(fbdo, "/monitor/moniPM01", pmsData.PM_AE_UG_1_0);
    Firebase.setInt(fbdo, "/monitor/moniPM10", pmsData.PM_AE_UG_10_0);
    Firebase.setInt(fbdo, "/monitor/moniPM25", pmsData.PM_AE_UG_2_5);
    Firebase.setInt(fbdo, "/monitor/moniAQI",  calculateAQI(pmsData.PM_AE_UG_2_5)
);

    Serial.println("--- Dữ Liệu Đã Gửi lên Firebase ---");
  }
}

void connectToWiFi() {
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Đang kết nối WiFi...");
  int retryCount = 0;
  while (WiFi.status() != WL_CONNECTED && retryCount < 20) {
    delay(500);
    Serial.print(".");
    retryCount++;
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nĐã kết nối WiFi!");
  } else {
    Serial.println("\nKết nối WiFi thất bại!");
  }
}

void setupFirebase() {
  config.api_key = API_KEY;
  config.database_url = DATABASE_URL;
  config.token_status_callback = tokenStatusCallback;

  if (Firebase.signUp(&config, &auth, "", "")) {
    Serial.println("Firebase signup successful!");
  } else {
    Serial.printf("Signup error: %s\n", config.signer.signupError.message.c_str());
    firebaseReady = false;
    return;
  }

  Firebase.begin(&config, &auth);
  Firebase.reconnectWiFi(true);
  Serial.println("Firebase initialized.");
  firebaseReady = true;
}
void setup() {
  Serial.begin(9600);
  Serial1.begin(115200, SERIAL_8N1, UART1_RX, UART1_TX);
  connectToWiFi();
  setupFirebase();
  // Initialize EEPROM
  EEPROM.begin(512);
  EEPROM.get(R0_ADDR, R0);
  if(R0 < 1 || R0 > 100) calibrateMQ7();
  
  // Initialize sensors
  SerialPMS.begin(9600, SERIAL_8N1, PMSA003_RX, PMSA003_TX);
  pms.passiveMode();
  dht.begin();
  
  // LCD setup
  lcd.setContrast(60);
  // lcd.clear();
  lcd.print("System Init...");
  delay(3000);
  lcd.clear();
  // delay(3000);
}

void loop() {
  if(!calibrated && millis() > CALIBRATION_TIME){
    calibrateMQ7();
  }
  
  // wifiReconnect();
  readSensors();
  sendDataToFirebase();
}