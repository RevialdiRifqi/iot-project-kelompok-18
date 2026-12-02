#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_BMP085.h>      // juga untuk BMP180
#include <Adafruit_SSD1306.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include "driver/rtc_io.h"

#define LEBAR_LAYAR 128
#define TINGGI_LAYAR 64
#define ALAMAT_OLED 0x3C
#define PIN_LED_STATUS 2
#define PIN_WAKEUP_TOMBOL GPIO_NUM_15
#define DURASI_TIDUR_DETIK 10

// 1 = MODE SIMULASI (Wokwi): data di flash NVS, tidur ditiru dengan menunggu
// 0 = MODE ASLI (perangkat fisik): RTC_DATA_ATTR + esp_deep_sleep_start()
#define PERSIST_NVS 1

Adafruit_SSD1306 display(LEBAR_LAYAR, TINGGI_LAYAR, &Wire, -1);
Adafruit_BMP085 bmp;              // BMP180 di alamat 0x77

#if PERSIST_NVS
int nomorSiklusBoot;
float riwayatSuhuTerakhir, riwayatTekananTerakhir, suhuMaks, suhuMin;
String pemicuSim = "POWER-ON";
Preferences prefs;

void muatState() {
  prefs.begin("cuaca", false);
  // prefs.clear();   // aktifkan SEKALI jika counter tidak mulai dari 1 pada simulasi baru
  nomorSiklusBoot = prefs.getInt("boot", 0);
  riwayatSuhuTerakhir = prefs.getFloat("suhu", 0.0f);
  riwayatTekananTerakhir = prefs.getFloat("tek", 0.0f);
  suhuMaks = prefs.getFloat("maks", -1000.0f);
  suhuMin = prefs.getFloat("min", 1000.0f);
  pemicuSim = prefs.getString("pemicu", "POWER-ON");
}
void simpanState() {
  prefs.putInt("boot", nomorSiklusBoot);
  prefs.putFloat("suhu", riwayatSuhuTerakhir);
  prefs.putFloat("tek", riwayatTekananTerakhir);
  prefs.putFloat("maks", suhuMaks);
  prefs.putFloat("min", suhuMin);
}
#else
RTC_DATA_ATTR int nomorSiklusBoot = 0;
RTC_DATA_ATTR float riwayatSuhuTerakhir = 0.0f;
RTC_DATA_ATTR float riwayatTekananTerakhir = 0.0f;
RTC_DATA_ATTR float suhuMaks = -1000.0f;
RTC_DATA_ATTR float suhuMin = 1000.0f;
void muatState() {}
void simpanState() {}
#endif

struct DataSensor {
  float suhu;
  float tekanan;
  float elevasi;
  bool valid;
} dataCuaca;

SemaphoreHandle_t mutexData;

const char* ambilLabelPemicu() {
#if PERSIST_NVS
  return pemicuSim.c_str();
#else
  esp_sleep_wakeup_cause_t alasan = esp_sleep_get_wakeup_cause();
  if (alasan == ESP_SLEEP_WAKEUP_EXT0) return "EXT0 BTN";
  if (alasan == ESP_SLEEP_WAKEUP_TIMER) return "TIMER";
  return "POWER-ON";
#endif
}

void cetakDiagnostikWakeup() {
  Serial.printf("\n========================================\n");
  Serial.printf("[RTC] Siklus Bangun Ke-%d\n", nomorSiklusBoot);
  Serial.printf("[RTC WAKEUP] Pemicu: %s%s\n", ambilLabelPemicu(),
                PERSIST_NVS ? " (SIMULASI)" : "");
  Serial.printf("[RTC MEM] Riwayat Siklus Lalu -> Suhu: %.2f C | Tekanan: %.2f hPa\n",
                riwayatSuhuTerakhir, riwayatTekananTerakhir);
}

void perbaruiTampilanOled(float t, float p, float alt, int siklus, const char* pemicu,
                          float tMaks, float tMin) {
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);

  display.setCursor(0, 0);
  display.print("UNIB IoT - CUACA");
  display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

  display.setCursor(0, 12);
  display.printf("Suhu    : %.1f C", t);
  display.setCursor(0, 22);
  display.printf("Tekanan : %.1f hPa", p);
  display.setCursor(0, 32);
  display.printf("Elevasi : %.1f m", alt);

  display.drawLine(0, 42, 127, 42, SSD1306_WHITE);
  display.setCursor(0, 45);
  display.printf("#%d | %s", siklus, pemicu);
  display.setCursor(0, 55);
  display.printf("Maks %.1f Min %.1f", tMaks, tMin);
  display.display();
}

// Task FreeRTOS di Core 0: UI dan serialisasi JSON
void TaskTampilanDanSerial(void* pvParameters) {
  Serial.printf("[TASK UI] berjalan di Core %d\n", xPortGetCoreID());

  xSemaphoreTake(mutexData, portMAX_DELAY);
  DataSensor lokal = dataCuaca;
  xSemaphoreGive(mutexData);

  if (lokal.valid) {
    const char* labelPemicu = ambilLabelPemicu();

    if (lokal.suhu > suhuMaks) suhuMaks = lokal.suhu;
    if (lokal.suhu < suhuMin)  suhuMin  = lokal.suhu;

    perbaruiTampilanOled(lokal.suhu, lokal.tekanan, lokal.elevasi,
                         nomorSiklusBoot, labelPemicu, suhuMaks, suhuMin);

    JsonDocument doc;
    doc["device_id"] = "esp32-weather-st01";
    doc["boot_count"] = nomorSiklusBoot;
    doc["wakeup_cause"] = labelPemicu;
    doc["sleep_mode"] = PERSIST_NVS ? "SIMULASI" : "DEEP_SLEEP";
    doc["storage"] = PERSIST_NVS ? "NVS" : "RTC";
    doc["temp_c"] = serialized(String(lokal.suhu, 2));
    doc["pressure_hpa"] = serialized(String(lokal.tekanan, 2));
    doc["altitude_m"] = serialized(String(lokal.elevasi, 1));
    doc["prev_temp_c"] = serialized(String(riwayatSuhuTerakhir, 2));
    doc["temp_max_c"] = serialized(String(suhuMaks, 2));
    doc["temp_min_c"] = serialized(String(suhuMin, 2));
    serializeJson(doc, Serial);
    Serial.println();

    riwayatSuhuTerakhir = lokal.suhu;
    riwayatTekananTerakhir = lokal.tekanan;
  }
  vTaskDelete(NULL);
}

#if PERSIST_NVS
// Wokwi tidak menghormati timer deep sleep, jadi tidur DITIRU: LED mati,
// menunggu DURASI_TIDUR_DETIK, tombol GPIO 15 membangunkan lebih awal.
void tiruTidurDanBangun() {
  Serial.printf("[POWER-SIM] Meniru Deep Sleep %d detik (tahan tombol GPIO 15 = bangun dini)\n",
                DURASI_TIDUR_DETIK);
  Serial.flush();
  digitalWrite(PIN_LED_STATUS, LOW);

  unsigned long mulai = millis();
  const char* pemicu = "TIMER";
  while (millis() - mulai < (unsigned long)DURASI_TIDUR_DETIK * 1000UL) {
    if (digitalRead(PIN_WAKEUP_TOMBOL) == LOW) { pemicu = "EXT0 BTN"; break; }
    delay(10);
  }
  prefs.putString("pemicu", pemicu);
  Serial.printf("[POWER-SIM] Bangun oleh: %s setelah %lu ms\n", pemicu, millis() - mulai);
  Serial.flush();
  ESP.restart();
}
#endif

void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED_STATUS, OUTPUT);
  pinMode(PIN_WAKEUP_TOMBOL, INPUT_PULLUP);
  digitalWrite(PIN_LED_STATUS, HIGH);   // LED menyala: fase aktif

  muatState();
  nomorSiklusBoot++;
  cetakDiagnostikWakeup();
  Serial.printf("[SETUP] berjalan di Core %d\n", xPortGetCoreID());

  mutexData = xSemaphoreCreateMutex();
  Wire.begin(21, 22);

  if (!display.begin(SSD1306_SWITCHCAPVCC, ALAMAT_OLED)) {
    Serial.println("Gagal menemukan layar OLED SSD1306!");
  }

  if (!bmp.begin()) {
    Serial.println("Gagal mendeteksi sensor BMP180 pada alamat 0x77!");
    dataCuaca.valid = false;
  } else {
    xSemaphoreTake(mutexData, portMAX_DELAY);
    dataCuaca.suhu = bmp.readTemperature();
    dataCuaca.tekanan = bmp.readPressure() / 100.0F;
    dataCuaca.elevasi = bmp.readAltitude(101325);
    dataCuaca.valid = true;
    xSemaphoreGive(mutexData);
  }

  xTaskCreatePinnedToCore(TaskTampilanDanSerial, "TaskUI", 4096, NULL, 1, NULL, 0);
  delay(500);

  simpanState();   // simpan setelah task UI memperbarui riwayat
  Serial.printf("[POWER] Fase aktif selesai: %lu ms\n", millis());

#if PERSIST_NVS
  tiruTidurDanBangun();
#else
  esp_sleep_enable_timer_wakeup((uint64_t)DURASI_TIDUR_DETIK * 1000000ULL);
  esp_sleep_enable_ext0_wakeup(PIN_WAKEUP_TOMBOL, 0);
  rtc_gpio_pullup_en(PIN_WAKEUP_TOMBOL);
  rtc_gpio_pulldown_dis(PIN_WAKEUP_TOMBOL);
  digitalWrite(PIN_LED_STATUS, LOW);
  Serial.println("[POWER] Zzz... Memasuki Deep Sleep. Arus turun ke ~10-150 uA.");
  Serial.flush();
  esp_deep_sleep_start();
#endif
}

void loop() {}