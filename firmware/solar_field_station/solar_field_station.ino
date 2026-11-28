/*
 * Akülü Saha İstasyonu — Arduino UNO Q (STM32U585, Zephyr) Firmware
 *
 * Bağlantı Şeması Birebir Uyarlaması:
 *   - Güç: 20W Ana Panel + 12V 7Ah Akü -> PWM Şarj Kontrolcüsü -> LOAD (+12V bara) -> UNO Q VIN & L298N +12V
 *   - INA226 (0x40, SDA/SCL, VCC=3V3, şönt=0.1 Ohm, 64 örnek ortalama):
 *       Referans Panel (12V 150mA) -> IN+, IN- -> 100 Ohm 3W Yük Direnci -> GND (VBS <-> IN- jumper)
 *       Ölçülen: voltaj_V (V), akim_A (A), guc_W (W)
 *   - DS18B20 x 2 (UNO Q D2 pini, 4.7k pull-up -> 3V3):
 *       Sensör 0 (veya swap açıksa 1): Panel Sıcaklığı (panel_temperature_c)
 *       Sensör 1 (veya swap açıksa 0): Kasa Sıcaklığı  (case_temperature_c)
 *       (Aynı D2 hattına ek DS18B20 bağlanırsa 3. sensör ortam sıcaklığı olarak okunur)
 *   - L298N Çift 12V Fan Sürücüsü (UNO Q D5 pini -> IN1 + IN3 birlikte, IN2/IN4 -> GND, ENA/ENB takılı):
 *       kasa_sicaklik > fan_on_c (varsayılan 40.0 °C) -> D5 HIGH (iki fan açılır)
 *       kasa_sicaklik < fan_off_c (varsayılan 35.0 °C) -> D5 LOW  (iki fan kapanır)
 */

#include <Arduino.h>
#include <Arduino_RouterBridge.h>
#include <Wire.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// ---------------------------- Şemadaki Kesin Pin Tanımları ----------------------------
static const uint8_t PIN_ONEWIRE = 2;   // D2: İki DS18B20'nin sarı DATA kablosu (4.7k -> 3V3)
static const uint8_t PIN_FAN = 5;       // D5: L298N IN1 ve IN3 (iki 12V fan birlikte)

static const uint8_t INA226_ADDR = 0x40;
static const float INA226_SHUNT_OHM = 0.100f;  // Modüldeki şönt: 0.1 ohm (R100)

// Ayarlar sekmesinden canlı değiştirilebilen parametreler
static uint32_t g_interval_s = 300;     // Kayıt aralığı (sn) — varsayılan 5 dk (300 sn)
static float g_fan_on_c = 40.0f;        // Kasa bu sıcaklığı geçince fanlar açılır
static float g_fan_off_c = 35.0f;       // Kasa bunun altına inince fanlar kapanır
static bool g_swap_ds18b20 = false;     // DS18B20 0 ve 1 ters ise Ayarlar'dan çevrilebilir
static bool g_fan_open = false;

static char g_boot_id[12] = "unoq0000";
static uint32_t g_sequence = 0;
static uint32_t g_last_sample_ms = 0;
static uint32_t g_last_report_ms = 0;
static bool g_first_report_sent = false;

// ---------------------------- Pencere Ortalaması Akümülatörü ----------------------------
struct Acc {
  double sum;
  uint32_t count;
  void reset() { sum = 0.0; count = 0; }
  void add(float v) {
    if (isfinite(v)) {
      sum += v;
      count++;
    }
  }
  bool valid() const { return count > 0; }
  float mean() const { return count > 0 ? (float)(sum / (double)count) : NAN; }
};

static Acc acc_v, acc_i, acc_p;
static Acc acc_t_panel, acc_t_case, acc_t_ambient;

static bool st_ina226 = false;
static uint8_t ds18_roms[4][8];
static uint8_t ds18_count = 0;

// Son anlık değerler (2 saniyede bir seri monitör ve canlı test için)
static float last_v = NAN, last_i_ma = NAN, last_p_mw = NAN;
static float last_t_panel = NAN, last_t_case = NAN;

// ---------------------------- Basit JSON Ayar Okuyucu ----------------------------
static bool jsonExtractNumber(const char* json, const char* key, float* out) {
  char pattern[44];
  snprintf(pattern, sizeof(pattern), "\"%s\":", key);
  const char* pos = strstr(json, pattern);
  if (!pos) return false;
  pos += strlen(pattern);
  while (*pos == ' ' || *pos == '\t') pos++;
  bool neg = false;
  if (*pos == '-') { neg = true; pos++; }
  else if (*pos == '+') { pos++; }
  if (*pos < '0' || *pos > '9') return false;
  double val = 0.0;
  while (*pos >= '0' && *pos <= '9') {
    val = val * 10.0 + (double)(*pos - '0');
    pos++;
  }
  if (*pos == '.') {
    pos++;
    double scale = 0.1;
    while (*pos >= '0' && *pos <= '9') {
      val += (double)(*pos - '0') * scale;
      scale *= 0.1;
      pos++;
    }
  }
  *out = (float)(neg ? -val : val);
  return true;
}

static bool jsonExtractBool(const char* json, const char* key, bool* out) {
  char pattern[44];
  snprintf(pattern, sizeof(pattern), "\"%s\":", key);
  const char* pos = strstr(json, pattern);
  if (!pos) return false;
  pos += strlen(pattern);
  while (*pos == ' ' || *pos == '\t') pos++;
  if (strncmp(pos, "true", 4) == 0) { *out = true; return true; }
  if (strncmp(pos, "false", 5) == 0) { *out = false; return true; }
  return false;
}

// ---------------------------- INA226 (0x40, 0.1 Ohm, 64 Örnek Ortalama) ----------------------------
static bool i2cProbe(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

static bool i2cWrite16(uint8_t addr, uint8_t reg, uint16_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write((uint8_t)(val >> 8));
  Wire.write((uint8_t)(val & 0xFF));
  return Wire.endTransmission() == 0;
}

static bool i2cRead16(uint8_t addr, uint8_t reg, uint16_t* out) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)2) != 2) return false;
  uint16_t hi = Wire.read();
  uint16_t lo = Wire.read();
  *out = (hi << 8) | lo;
  return true;
}

static void initINA226() {
  st_ina226 = i2cProbe(INA226_ADDR);
  if (st_ina226) {
    // 0x4727 = 64 örnek ortalaması (INA226_64_SAMPLES), 1.1ms dönüşüm, sürekli şönt + bus okuma
    i2cWrite16(INA226_ADDR, 0x00, 0x4727);
  }
}

static bool readINA226(float* bus_v, float* current_a, float* power_w) {
  uint16_t raw_bus = 0, raw_shunt = 0;
  if (!i2cRead16(INA226_ADDR, 0x02, &raw_bus)) return false;
  if (!i2cRead16(INA226_ADDR, 0x01, &raw_shunt)) return false;
  float v = (float)raw_bus * 0.00125f;               // 1.25 mV / bit (VBS -> IN- jumper ile yük gerilimi)
  float shunt_v = (float)((int16_t)raw_shunt) * 0.0000025f;  // 2.5 uV / bit
  float i = shunt_v / INA226_SHUNT_OHM;              // 0.1 Ohm şönt akımı (A)
  if (i < 0.0f && i > -0.002f) i = 0.0f;             // gece sıfır gürültüsü temizliği
  *bus_v = v;
  *current_a = i;
  *power_w = v * i;
  return true;
}

// ---------------------------- 1-Wire DS18B20 Sürücüsü (D2 Pini) ----------------------------
static bool owReset() {
  pinMode(PIN_ONEWIRE, OUTPUT);
  digitalWrite(PIN_ONEWIRE, LOW);
  delayMicroseconds(480);
  pinMode(PIN_ONEWIRE, INPUT_PULLUP);
  delayMicroseconds(70);
  bool presence = (digitalRead(PIN_ONEWIRE) == LOW);
  delayMicroseconds(410);
  return presence;
}

static void owWriteBit(uint8_t b) {
  pinMode(PIN_ONEWIRE, OUTPUT);
  digitalWrite(PIN_ONEWIRE, LOW);
  if (b) {
    delayMicroseconds(6);
    pinMode(PIN_ONEWIRE, INPUT_PULLUP);
    delayMicroseconds(64);
  } else {
    delayMicroseconds(60);
    pinMode(PIN_ONEWIRE, INPUT_PULLUP);
    delayMicroseconds(10);
  }
}

static uint8_t owReadBit() {
  pinMode(PIN_ONEWIRE, OUTPUT);
  digitalWrite(PIN_ONEWIRE, LOW);
  delayMicroseconds(3);
  pinMode(PIN_ONEWIRE, INPUT_PULLUP);
  delayMicroseconds(10);
  uint8_t r = digitalRead(PIN_ONEWIRE) ? 1 : 0;
  delayMicroseconds(50);
  return r;
}

static void owWriteByte(uint8_t v) {
  for (uint8_t i = 0; i < 8; i++) owWriteBit((v >> i) & 0x01);
}

static uint8_t owReadByte() {
  uint8_t r = 0;
  for (uint8_t i = 0; i < 8; i++) {
    if (owReadBit()) r |= (1 << i);
  }
  return r;
}

static uint8_t owCrc8(const uint8_t* data, uint8_t len) {
  uint8_t crc = 0;
  for (uint8_t i = 0; i < len; i++) {
    uint8_t inbyte = data[i];
    for (uint8_t j = 0; j < 8; j++) {
      uint8_t mix = (crc ^ inbyte) & 0x01;
      crc >>= 1;
      if (mix) crc ^= 0x8C;
      inbyte >>= 1;
    }
  }
  return crc;
}

static void discoverDS18B20() {
  ds18_count = 0;
  uint8_t rom[8] = {0};
  int last_discrepancy = 0;
  bool last_device = false;

  while (!last_device && ds18_count < 4) {
    if (!owReset()) break;
    owWriteByte(0xF0);
    int id_bit_number = 1;
    int last_zero = 0;
    int rom_byte_number = 0;
    uint8_t rom_byte_mask = 1;
    bool search_ok = true;

    do {
      uint8_t id_bit = owReadBit();
      uint8_t cmp_id_bit = owReadBit();
      if (id_bit == 1 && cmp_id_bit == 1) { search_ok = false; break; }
      uint8_t dir;
      if (id_bit != cmp_id_bit) {
        dir = id_bit;
      } else {
        dir = (id_bit_number < last_discrepancy)
                ? (((rom[rom_byte_number] & rom_byte_mask) > 0) ? 1 : 0)
                : ((id_bit_number == last_discrepancy) ? 1 : 0);
        if (dir == 0) last_zero = id_bit_number;
      }
      if (dir == 1) rom[rom_byte_number] |= rom_byte_mask;
      else rom[rom_byte_number] &= ~rom_byte_mask;
      owWriteBit(dir);

      id_bit_number++;
      rom_byte_mask <<= 1;
      if (rom_byte_mask == 0) { rom_byte_number++; rom_byte_mask = 1; }
    } while (rom_byte_number < 8);

    if (!search_ok || id_bit_number <= 64) break;
    last_discrepancy = last_zero;
    if (last_discrepancy == 0) last_device = true;

    if (owCrc8(rom, 7) == rom[7] && (rom[0] == 0x28 || rom[0] == 0x10 || rom[0] == 0x22)) {
      memcpy(ds18_roms[ds18_count++], rom, 8);
    }
  }
}

static void startAllDS18B20() {
  if (ds18_count == 0) return;
  if (owReset()) {
    owWriteByte(0xCC);  // SKIP ROM
    owWriteByte(0x44);  // CONVERT T
  }
}

static bool readDS18B20(uint8_t idx, float* out_c) {
  if (idx >= ds18_count || !owReset()) return false;
  owWriteByte(0x55);
  for (uint8_t i = 0; i < 8; i++) owWriteByte(ds18_roms[idx][i]);
  owWriteByte(0xBE);
  uint8_t sp[9];
  for (uint8_t i = 0; i < 9; i++) sp[i] = owReadByte();
  if (owCrc8(sp, 8) != sp[8]) return false;
  int16_t raw = (int16_t)((sp[1] << 8) | sp[0]);
  float c = (float)raw / 16.0f;
  if (c == -127.0f || c == 85.0f) return false;
  *out_c = c;
  return true;
}

static void resetWindow() {
  acc_v.reset(); acc_i.reset(); acc_p.reset();
  acc_t_panel.reset(); acc_t_case.reset(); acc_t_ambient.reset();
}

// ---------------------------- Linux -> STM32 Ayar Güncelleme ----------------------------
bool onSetConfig(String jsonStr) {
  const char* s = jsonStr.c_str();
  float v = 0.0f;
  if (jsonExtractNumber(s, "measurement_interval_s", &v) && v >= 2.0f && v <= 3600.0f) {
    g_interval_s = (uint32_t)v;
  }
  if (jsonExtractNumber(s, "fan_on_c", &v) && v >= 15.0f && v <= 75.0f) {
    g_fan_on_c = v;
  }
  if (jsonExtractNumber(s, "fan_off_c", &v) && v >= 10.0f && v <= g_fan_on_c - 2.0f) {
    g_fan_off_c = v;
  }
  bool sw = false;
  if (jsonExtractBool(s, "ds18b20_swap", &sw)) {
    g_swap_ds18b20 = sw;
  }
  return true;
}

// ---------------------------- 2 Saniyede Bir Ölçüm & L298N Fan Kontrolü ----------------------------
static void sampleStation() {
  last_v = NAN; last_i_ma = NAN; last_p_mw = NAN;
  last_t_panel = NAN; last_t_case = NAN;

  if (!st_ina226) initINA226();
  if (st_ina226) {
    float v = 0.0f, i = 0.0f, p = 0.0f;
    if (readINA226(&v, &i, &p)) {
      acc_v.add(v);
      acc_i.add(i);
      acc_p.add(p);
      last_v = v;
      last_i_ma = i * 1000.0f;
      last_p_mw = p * 1000.0f;
    } else {
      st_ina226 = false;
    }
  }

  if (ds18_count == 0) {
    discoverDS18B20();
    startAllDS18B20();
  } else {
    uint8_t idx_panel = g_swap_ds18b20 ? 1 : 0;
    uint8_t idx_case = g_swap_ds18b20 ? 0 : 1;
    float tc0 = 0.0f, tc1 = 0.0f, tc2 = 0.0f;
    if (idx_panel < ds18_count && readDS18B20(idx_panel, &tc0)) {
      acc_t_panel.add(tc0);
      last_t_panel = tc0;
    }
    if (idx_case < ds18_count && readDS18B20(idx_case, &tc1)) {
      acc_t_case.add(tc1);
      last_t_case = tc1;
    }
    if (ds18_count >= 3 && readDS18B20(2, &tc2)) {
      acc_t_ambient.add(tc2);
    }
    startAllDS18B20();
  }

  // Şemadaki istasyon_test.ino fan mantığı (D5 -> L298N IN1 & IN3):
  if (isfinite(last_t_case)) {
    if (!g_fan_open && last_t_case > g_fan_on_c) g_fan_open = true;
    if (g_fan_open && last_t_case < g_fan_off_c) g_fan_open = false;
    digitalWrite(PIN_FAN, g_fan_open ? HIGH : LOW);
  }

  // Seri monitöre istasyon_test.ino formatında CSV satırı yaz:
  // voltaj_V,akim_mA,guc_mW,panelSicaklik_C,kasaSicaklik_C,fan
  char csvLine[128];
  snprintf(csvLine, sizeof(csvLine), "%.3f,%.2f,%.1f,%.2f,%.2f,%d",
           isfinite(last_v) ? (double)last_v : 0.0,
           isfinite(last_i_ma) ? (double)last_i_ma : 0.0,
           isfinite(last_p_mw) ? (double)last_p_mw : 0.0,
           isfinite(last_t_panel) ? (double)last_t_panel : -127.0,
           isfinite(last_t_case) ? (double)last_t_case : -127.0,
           g_fan_open ? 1 : 0);
  Monitor.println(csvLine);
}

static void appendField(char* buf, size_t cap, const char* key, const Acc& a, int dec) {
  if (!a.valid()) return;
  size_t len = strlen(buf);
  snprintf(buf + len, cap - len, ",\"%s\":%.*f", key, dec, (double)a.mean());
}

static void sendLiveSnapshot(uint32_t now_ms) {
  char live[420];
  snprintf(live, sizeof(live),
           "{\"schema_version\":1,\"boot_id\":\"%s\",\"sequence\":%lu,\"uptime_ms\":%lu,\"fan_state\":%s",
           g_boot_id, (unsigned long)g_sequence, (unsigned long)now_ms,
           g_fan_open ? "true" : "false");
  if (isfinite(last_v)) {
    size_t l = strlen(live);
    snprintf(live + l, sizeof(live) - l, ",\"voltage_v\":%.4f,\"current_a\":%.5f,\"power_w\":%.6f",
             (double)last_v, (double)(last_i_ma / 1000.0f), (double)(last_p_mw / 1000.0f));
  }
  if (isfinite(last_t_panel)) {
    size_t l = strlen(live);
    snprintf(live + l, sizeof(live) - l, ",\"panel_temperature_c\":%.2f", (double)last_t_panel);
  }
  if (isfinite(last_t_case)) {
    size_t l = strlen(live);
    snprintf(live + l, sizeof(live) - l, ",\"case_temperature_c\":%.2f", (double)last_t_case);
  }
  size_t l = strlen(live);
  snprintf(live + l, sizeof(live) - l,
           ",\"extra_sensors\":{\"ds18b20_probes\":%u,\"ina226_ok\":%u}}",
           (unsigned)ds18_count, st_ina226 ? 1U : 0U);
  Bridge.notify("live", String(live));
}

static void publishStoredMeasurement(uint32_t now_ms) {
  g_sequence++;
  char json[640];
  snprintf(json, sizeof(json),
           "{\"schema_version\":1,\"boot_id\":\"%s\",\"sequence\":%lu,\"uptime_ms\":%lu,\"fan_state\":%s",
           g_boot_id, (unsigned long)g_sequence, (unsigned long)now_ms,
           g_fan_open ? "true" : "false");

  appendField(json, sizeof(json), "voltage_v", acc_v, 4);
  appendField(json, sizeof(json), "current_a", acc_i, 5);
  appendField(json, sizeof(json), "power_w", acc_p, 6);
  appendField(json, sizeof(json), "panel_temperature_c", acc_t_panel, 2);
  appendField(json, sizeof(json), "case_temperature_c", acc_t_case, 2);
  appendField(json, sizeof(json), "ambient_temperature_c", acc_t_ambient, 2);

  size_t len = strlen(json);
  snprintf(json + len, sizeof(json) - len,
           ",\"sensor_status\":\"OK\",\"sensors\":{"
           "\"ina_ref\":\"%s\",\"ina_batt\":\"NOT_INSTALLED\","
           "\"t_panel\":\"%s\",\"t_case\":\"%s\",\"t_ambient\":\"%s\"},"
           "\"extra_sensors\":{\"ds18b20_probes\":%u}}",
           acc_v.valid() ? "OK" : "NOT_INSTALLED",
           acc_t_panel.valid() ? "OK" : "NOT_INSTALLED",
           acc_t_case.valid() ? "OK" : "NOT_INSTALLED",
           acc_t_ambient.valid() ? "OK" : "NOT_INSTALLED",
           (unsigned)ds18_count);

  Bridge.notify("measurement", String(json));
  resetWindow();
}

void setup() {
  pinMode(PIN_FAN, OUTPUT);
  digitalWrite(PIN_FAN, LOW);

  Wire.begin();
  Wire.setClock(100000);

  uint32_t entropy = ((uint32_t)analogRead(A0) << 12) ^ micros();
  snprintf(g_boot_id, sizeof(g_boot_id), "uq%06lx", (unsigned long)(entropy & 0xFFFFFFUL));

  Bridge.begin();
  Monitor.begin();
  Bridge.provide_safe("set_config", onSetConfig);

  initINA226();
  discoverDS18B20();
  startAllDS18B20();
  resetWindow();

  Monitor.print("Bulunan DS18B20 sayisi: ");
  Monitor.println(ds18_count);
  Monitor.println("voltaj_V,akim_mA,guc_mW,sicaklik1_C,sicaklik2_C,fan");

  g_last_sample_ms = millis();
  g_last_report_ms = g_last_sample_ms;
}

void loop() {
  uint32_t now = millis();

  if (now - g_last_sample_ms >= 2000UL) {
    g_last_sample_ms = now;
    sampleStation();
    sendLiveSnapshot(now);
  }

  uint32_t target_ms = g_first_report_sent ? (g_interval_s * 1000UL) : 5000UL;
  if (now - g_last_report_ms >= target_ms) {
    publishStoredMeasurement(now);
    g_last_report_ms = now;
    g_first_report_sent = true;
    discoverDS18B20();
    startAllDS18B20();
  }

  delay(25);
}
