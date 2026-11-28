import { useEffect, useState, type FormEvent } from "react";
import { api, type DataSource, type SystemConfig, type SystemConfigOut } from "../api";

const TOKEN_KEY = "sfs_api_token";

function readToken(): string {
  try {
    return sessionStorage.getItem(TOKEN_KEY) ?? "vegas123";
  } catch {
    return "vegas123";
  }
}

export default function Settings({
  config,
  onSaved,
  source,
  onSourceChange,
  refreshSec,
  onRefreshSecChange,
  theme,
  onThemeChange,
}: {
  config: SystemConfigOut | null;
  onSaved: (c: SystemConfigOut) => void;
  source: DataSource;
  onSourceChange: (s: DataSource) => void;
  refreshSec: number;
  onRefreshSecChange: (sec: number) => void;
  theme: "light" | "dark";
  onThemeChange: (t: "light" | "dark") => void;
}) {
  const [draft, setDraft] = useState<SystemConfig | null>(null);
  const [token, setToken] = useState(readToken);
  const [msg, setMsg] = useState<{ ok: boolean; text: string } | null>(null);
  const [busy, setBusy] = useState(false);

  useEffect(() => {
    if (config) {
      const { installed_kwp: _k, data_mode: _d, ...rest } = config;
      void _k;
      void _d;
      setDraft(rest);
    }
  }, [config]);

  if (!draft) {
    return (
      <section className="card">
        <div className="empty">Ayarlar yükleniyor…</div>
      </section>
    );
  }

  const set = <K extends keyof SystemConfig>(k: K, v: SystemConfig[K]) =>
    setDraft((d) => (d ? { ...d, [k]: v } : d));

  async function savePatch(nextDraft: SystemConfig, note: string) {
    setDraft(nextDraft);
    setBusy(true);
    setMsg(null);
    try {
      sessionStorage.setItem(TOKEN_KEY, token);
    } catch {
      /* ignore */
    }
    try {
      const saved = await api.saveConfig(nextDraft, token);
      onSaved(saved);
      setMsg({ ok: true, text: note });
    } catch (err) {
      setMsg({ ok: false, text: err instanceof Error ? err.message : String(err) });
    } finally {
      setBusy(false);
    }
  }

  async function save(e: FormEvent) {
    e.preventDefault();
    if (!draft) return;
    await savePatch(draft, "Ayarlar kaydedildi ve UNO Q istasyonuna iletildi.");
  }

  return (
    <form className="stack" onSubmit={save}>
      <div className="grid-2">
        {/* ---- Ekran ve Görünüm Ayarları ---- */}
        <section className="card">
          <div className="card-head">
            <div>
              <h2>Ekran ve Okuma Ayarları</h2>
              <p className="card-sub">Verilerin ekranda nasıl gösterileceğini seçin</p>
            </div>
          </div>

          <div className="form">
            <label>
              Ekran Otomatik Yenileme Hızı
              <select
                value={String(refreshSec)}
                onChange={(e) => onRefreshSecChange(Number(e.target.value))}
              >
                <option value="0">Kapalı — Sadece açıldığında ve tarih seçildiğinde oku (Önerilen)</option>
                <option value="60">1 dakikada bir yenile</option>
                <option value="300">5 dakikada bir yenile</option>
                <option value="5">5 saniyede bir (Sensör / Fan testi yaparken)</option>
              </select>
            </label>

            <label>
              Gösterilen Veri Kaynağı
              <select
                value={source}
                onChange={(e) => onSourceChange(e.target.value as DataSource)}
              >
                <option value="simulation">12 Aylık Örnek Saha Verisi (Simülasyon)</option>
                <option value="hardware">Gerçek Sensör Kayıtları (INA226 + 2× DS18B20)</option>
              </select>
            </label>

            <label>
              D2 Pinindeki İki DS18B20 Sensör Sırası
              <select
                value={draft.ds18b20_swap ? "1" : "0"}
                onChange={(e) => set("ds18b20_swap", e.target.value === "1")}
              >
                <option value="0">Normal (Sensör 0 = Panel, Sensör 1 = Kasa)</option>
                <option value="1">Ters Çevir (Sensör 1 = Panel, Sensör 0 = Kasa)</option>
              </select>
              <span className="hint">
                İlk kurulumda sensörlerden birini elinizle ısıtın; panel yerine kasa artıyorsa buradan tek tıkla çevirin.
              </span>
            </label>

            <label>
              Görünüm Teması
              <select
                value={theme}
                onChange={(e) => onThemeChange(e.target.value as "light" | "dark")}
              >
                <option value="light">Açık Tema (Sade Beyaz)</option>
                <option value="dark">Koyu Tema</option>
              </select>
            </label>
          </div>
        </section>

        {/* ---- Devre ve İstasyon Ayarları ---- */}
        <section className="card">
          <div className="card-head">
            <div>
              <h2>İstasyon, Panel ve L298N Fan Ayarları</h2>
              <p className="card-sub">D5 pinindeki çift 12V fan eşikleri ve saha kayıt sıklığı</p>
            </div>
          </div>

          <div className="form">
            <label>
              İstasyon Veri Kayıt Sıklığı (Sahada Kaç Dakikada Bir Kaydetsin?)
              <select
                value={String(draft.measurement_interval_s)}
                onChange={(e) => set("measurement_interval_s", Number(e.target.value))}
              >
                <option value="300">5 dakikada bir (12 ay saha kullanımı — Önerilen)</option>
                <option value="900">15 dakikada bir</option>
                <option value="1800">30 dakikada bir</option>
                <option value="3600">1 saatte bir</option>
                <option value="5">5 saniyede bir (Masaüstü bağlantı testi)</option>
              </select>
            </label>

            <label>
              L298N Çift Fan Açılma / Kapanma Sıcaklığı (°C — Kasa DS18B20)
              <div className="row-gap">
                <input
                  type="number"
                  step="0.5"
                  value={draft.fan_on_c}
                  onChange={(e) => {
                    const v = Number(e.target.value);
                    setDraft((d) =>
                      d ? { ...d, fan_on_c: v, fan_off_c: Math.min(d.fan_off_c, v - 3) } : d,
                    );
                  }}
                  style={{ width: 110 }}
                />
                <span>°C açılır /</span>
                <input
                  type="number"
                  step="0.5"
                  value={draft.fan_off_c}
                  onChange={(e) => set("fan_off_c", Number(e.target.value))}
                  style={{ width: 110 }}
                />
                <span>°C kapanır</span>
              </div>
              <div className="row-gap" style={{ marginTop: 4 }}>
                <button
                  type="button"
                  className="btn"
                  disabled={busy}
                  onClick={() =>
                    void savePatch(
                      { ...draft, fan_on_c: 20, fan_off_c: 16 },
                      "Fan testi aktif: Kasa > 20 °C olduğunda D5 (iki fan) hemen çalışır.",
                    )
                  }
                >
                  🌀 Fanları Denemek İçin 20 °C Yap
                </button>
                <button
                  type="button"
                  className="btn"
                  disabled={busy}
                  onClick={() =>
                    void savePatch(
                      { ...draft, fan_on_c: 40, fan_off_c: 35 },
                      "Normal saha fan ayarlarına dönüldü (40 °C aç / 35 °C kapat).",
                    )
                  }
                >
                  40 °C Normal Ayara Dön
                </button>
              </div>
            </label>

            <label>
              Planlanan Tek Panel Gücü (Watt) ve Panel Sayısı
              <div className="row-gap">
                <input
                  type="number"
                  step="5"
                  value={draft.panel_power_w}
                  onChange={(e) => set("panel_power_w", Number(e.target.value))}
                  style={{ width: 120 }}
                />
                <span>Watt ×</span>
                <input
                  type="number"
                  step="1"
                  value={draft.panel_count}
                  onChange={(e) => set("panel_count", Number(e.target.value))}
                  style={{ width: 100 }}
                />
                <span>Adet = <b>{((draft.panel_power_w * draft.panel_count) / 1000).toFixed(2)} kW</b></span>
              </div>
            </label>
          </div>
        </section>
      </div>

      {/* ---- Bağlantı Şeması Hatırlatma Kartı ---- */}
      <section className="card">
        <div className="card-head">
          <div>
            <h2>Donanım Pin Bağlantı Özeti (UNO Q · 3,3 V Lojik)</h2>
            <p className="card-sub">Tüm GND uçları (Akü −, Kontrolcü LOAD−, UNO Q GND, L298N GND, INA226 GND, 100 Ω direnç) ortaktır</p>
          </div>
        </div>
        <div className="table-wrap">
          <table>
            <thead>
              <tr>
                <th>Modül / Parça</th>
                <th>UNO Q Bağlantısı</th>
                <th>Önemli Not</th>
              </tr>
            </thead>
            <tbody>
              <tr>
                <td><b>PWM Şarj Kontrolcüsü</b></td>
                <td><code>LOAD+</code> → UNO Q <code>VIN</code> & L298N <code>+12V</code></td>
                <td>Önce 12V 7Ah akü, sonra 20W ana panel, en son yük bağlanır</td>
              </tr>
              <tr>
                <td><b>INA226 + Referans Panel (12V 150mA)</b></td>
                <td><code>SDA / SCL</code> → UNO Q <code>SDA / SCL</code>, <code>VCC</code> → <code>3V3</code></td>
                <td><code>IN+</code> panel +, <code>IN−</code> → <code>100 Ω 3 W</code> → GND, <code>VBS ↔ IN−</code> jumper</td>
              </tr>
              <tr>
                <td><b>DS18B20 × 2 (Panel & Kasa)</b></td>
                <td>Sarı <code>DATA</code> → UNO Q <code>D2</code>, Kırmızı → <code>3V3</code></td>
                <td><code>D2</code> ile <code>3V3</code> arasına tek bir <code>4,7 kΩ</code> direnç</td>
              </tr>
              <tr>
                <td><b>L298N → İki 12V Fan</b></td>
                <td>UNO Q <code>D5</code> → <code>IN1 + IN3</code> birlikte</td>
                <td><code>IN2, IN4</code> → GND, <code>ENA/ENB</code> jumper takılı, <code>5V</code> klemensi boş kalır</td>
              </tr>
            </tbody>
          </table>
        </div>
      </section>

      <section className="card">
        <div className="row-gap" style={{ justifyContent: "space-between" }}>
          <label style={{ flexDirection: "row", alignItems: "center", gap: 10 }}>
            <span>Cihaz Şifresi:</span>
            <input
              type="password"
              value={token}
              onChange={(e) => setToken(e.target.value)}
              style={{ width: 160 }}
            />
          </label>
          <button type="submit" className="btn btn-primary" disabled={busy}>
            {busy ? "Kaydediliyor…" : "💾 Ayarları Kaydet"}
          </button>
        </div>

        {msg && (
          <div className={`alert ${msg.ok ? "alert-ok" : "alert-bad"}`} style={{ marginTop: 12 }}>
            {msg.ok ? "✓ " : "⚠️ "}
            {msg.text}
          </div>
        )}
      </section>
    </form>
  );
}
