# Akülü Saha İstasyonu — Bağlantı Şeması Özeti

12 V 7 Ah VRLA/AGM akü, PWM şarj kontrolcüsü (12V/24V · 30 A), Arduino UNO Q (3,3 V lojik),
L298N ile iki 12 V fan, INA226 (`0x40`, `0,1 Ω` şönt) + `100 Ω 3 W` yük direnci ile `12 V 150 mA`
referans panel ölçümü ve iki adet DS18B20 sıcaklık sensörü.

## 1. Güç Hattı
* **Önce akü:** `12 V 7 Ah Akü (+/-)` → Kontrolcü `BAT+ / BAT-` (kontrolcü 12V seçimini aküden yapar; sökerken en son akü sökülür).
* **Sonra ana panel:** `20 W Ana Panel (17,5 V · 1,14 A)` → Kontrolcü `PV+ / PV-`.
* **En son yük (`+12V bara`):** Kontrolcü `LOAD+` → **UNO Q `VIN`** ve **L298N `+12V`** (`220 µF + 100 nF` bara kondansatörü isteğe bağlı). Kontrolcü `LOAD-` → **Ortak GND**.

## 2. Sinyal Hattı (Arduino UNO Q — 3,3 V Pinler)
| Modül | Uç | Nereye | Not |
|---|---|---|---|
| **INA226 (`0x40`)** | `VCC / GND` | UNO Q `3V3 / GND` | **3V3'e bağlanır** (5V/12V değil) |
| **INA226 (`0x40`)** | `SDA / SCL` | UNO Q `SDA / SCL` | I²C hattı (`0,1 Ω` şönt, 64 örnek ort.) |
| **Referans Panel** | `Panel +` / `Panel -` | `INA226 IN+` / `Ortak GND` | `12 V · 150 mA` referans panel |
| **Yük Direnci** | `INA226 IN-` | `100 Ω 3 W` → `Ortak GND` | `INA226 VBS` ↔ `IN-` jumper takılı, `ALE` boş |
| **DS18B20 × 2** | `VCC` / `GND` / `DQ` | `3V3` / `GND` / UNO Q `D2` | `D2` ile `3V3` arası tek `4,7 kΩ` direnç (0=Panel, 1=Kasa) |
| **L298N Fan Sürücü** | `IN1` + `IN3` | UNO Q `D5` (ikisi birlikte) | `IN2, IN4` → `GND`, `ENA/ENB` jumper takılı, `5V` boş |
| **Fan 1 & Fan 2** | `OUT1/OUT2`, `OUT3/OUT4` | Fan 1 `+/-`, Fan 2 `+/-` | Kasa `> 40 °C` açılır, `< 35 °C` kapanır |
