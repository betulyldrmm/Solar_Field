"""Date-range aggregation & parabolic smoothing tailored to the station schematic:
- Reference Panel (12V 150mA) + 100 Ohm 3W Load Resistor via INA226 (0x40):
  measures `voltage_v`, `current_a` (mA), and `power_w` (mW/W), plus planned PV scaling.
- 2x DS18B20 on D2: `panel_temperature_c` (Panel) and `case_temperature_c` (Kasa).
- L298N Dual 12V Fans on D5 (`fan_state`, controlled by case temperature).
"""

from __future__ import annotations

from collections import defaultdict
from datetime import UTC, datetime
from typing import Any, Literal
from zoneinfo import ZoneInfo

from app.models.schemas import Measurement, SystemConfig
from app.services.energy_calculator import irradiance_wm2

BucketMode = Literal["auto", "hour", "day", "month"]

MONTH_TR = (
    "", "Oca", "Şub", "Mar", "Nis", "May", "Haz",
    "Tem", "Ağu", "Eyl", "Eki", "Kas", "Ara",
)


def _smooth_series(vals: list[float | None], passes: int = 1) -> list[float | None]:
    out = list(vals)
    for _ in range(passes):
        nxt: list[float | None] = list(out)
        for i, cur in enumerate(out):
            if cur is None:
                continue
            prev_v = out[i - 1] if i > 0 else None
            next_v = out[i + 1] if i + 1 < len(out) else None
            if prev_v is not None and next_v is not None:
                nxt[i] = round(0.2 * prev_v + 0.6 * cur + 0.2 * next_v, 2)
        out = nxt
    return out


def _estimate_irradiance_wm2(m: Measurement, cfg: SystemConfig) -> float | None:
    if m.irradiance_measured_wm2 is not None:
        return m.irradiance_measured_wm2
    # In the 12V 150mA + 100 Ohm load schematic, current_a at 1000 W/m2 is ~0.120..0.150 A
    if m.current_a is not None:
        t_panel = m.panel_temperature_c if m.panel_temperature_c is not None else 25.0
        denom = cfg.ref_isc_per_wm2_a * (1.0 + cfg.ref_isc_temp_coeff_per_c * (t_panel - 25.0))
        if denom > 0:
            return max(0.0, m.current_a / denom)
    return irradiance_wm2(m.current_a, m.panel_temperature_c, cfg)


def _planned_watts(m: Measurement, cfg: SystemConfig) -> float | None:
    g = _estimate_irradiance_wm2(m, cfg)
    if g is not None:
        t_panel = m.panel_temperature_c if m.panel_temperature_c is not None else 25.0
        gamma = cfg.temp_coefficient_pct_per_c / 100.0
        f_t = max(0.5, 1.0 + gamma * (t_panel - 25.0))
        return max(0.0, (cfg.panel_power_w * cfg.panel_count) * (g / 1000.0) * f_t * cfg.performance_ratio)
    if m.power_w is not None:
        return max(0.0, m.power_w)
    return None


def build_range_overview(
    rows: list[Measurement],
    cfg: SystemConfig,
    *,
    start_utc: datetime,
    end_utc: datetime,
    timezone: str,
    bucket: BucketMode = "auto",
    source: str,
) -> dict[str, Any]:
    tz = ZoneInfo(timezone)
    span_days = max(0.1, (end_utc - start_utc).total_seconds() / 86400.0)
    if bucket == "auto":
        if span_days <= 2.2:
            resolved_bucket: Literal["hour", "day", "month"] = "hour"
        elif span_days <= 95.0:
            resolved_bucket = "day"
        else:
            resolved_bucket = "month"
    else:
        resolved_bucket = bucket

    total_energy_kwh = 0.0
    total_ref_wh = 0.0
    max_gap_s = max(3.5 * cfg.measurement_interval_s, 5400.0)
    prev_m: Measurement | None = None
    prev_w: float | None = None
    prev_ref_w: float | None = None

    groups: dict[str, dict[str, Any]] = defaultdict(
        lambda: {
            "watts": [], "peak_w": 0.0, "ref_mw": [], "v": [], "i_ma": [],
            "t_panel": [], "t_case": [], "energy_kwh": 0.0, "fan_on_samples": 0, "label": "",
        }
    )

    all_watts: list[float] = []
    all_ref_mw: list[float] = []
    all_v: list[float] = []
    all_i_ma: list[float] = []
    all_t_panel: list[float] = []
    all_t_case: list[float] = []
    peak_watts = 0.0
    peak_ref_mw = 0.0
    peak_panel_c: float | None = None
    peak_case_c: float | None = None
    fan_active_any = False

    if resolved_bucket == "hour" and span_days <= 1.5:
        local_day = start_utc.astimezone(tz).date()
        for h in range(5, 21):
            key = f"{local_day.isoformat()}T{h:02d}"
            groups[key]["label"] = f"{h:02d}:00"

    for m in rows:
        lt = m.timestamp_utc.astimezone(tz)
        w = _planned_watts(m, cfg)
        ref_w = m.power_w if m.power_w is not None else (
            (m.voltage_v * m.current_a) if (m.voltage_v is not None and m.current_a is not None) else None
        )

        e_step_kwh = 0.0
        if prev_m is not None:
            dt_s = (m.timestamp_utc - prev_m.timestamp_utc).total_seconds()
            if 0 < dt_s <= max_gap_s:
                if w is not None and prev_w is not None:
                    e_step_kwh = 0.5 * (prev_w + w) * (dt_s / 3600.0) / 1000.0
                    total_energy_kwh += e_step_kwh
                if ref_w is not None and prev_ref_w is not None:
                    total_ref_wh += 0.5 * (prev_ref_w + ref_w) * (dt_s / 3600.0)

        prev_m, prev_w, prev_ref_w = m, w, ref_w

        if resolved_bucket == "hour":
            key = f"{lt.date().isoformat()}T{lt.hour:02d}"
            label = (
                f"{lt.hour:02d}:00"
                if span_days <= 1.5
                else f"{lt.day:02d} {MONTH_TR[lt.month]} {lt.hour:02d}:00"
            )
        elif resolved_bucket == "day":
            key = lt.date().isoformat()
            label = f"{lt.day:02d} {MONTH_TR[lt.month]}"
        else:
            key = f"{lt.year:04d}-{lt.month:02d}"
            label = f"{MONTH_TR[lt.month]} {lt.year}"

        g = groups[key]
        g["label"] = label
        g["energy_kwh"] += e_step_kwh
        if m.fan_state:
            g["fan_on_samples"] += 1
            fan_active_any = True

        if w is not None:
            g["watts"].append(w)
            if w > g["peak_w"]:
                g["peak_w"] = w
            if w > 1.0:
                all_watts.append(w)
            if w > peak_watts:
                peak_watts = w

        if ref_w is not None:
            mw = ref_w * 1000.0
            g["ref_mw"].append(mw)
            if mw > 1.0:
                all_ref_mw.append(mw)
            if mw > peak_ref_mw:
                peak_ref_mw = mw

        if m.voltage_v is not None:
            g["v"].append(m.voltage_v)
            if m.voltage_v > 0.05:
                all_v.append(m.voltage_v)

        if m.current_a is not None:
            ima = m.current_a * 1000.0
            g["i_ma"].append(ima)
            if ima > 0.5:
                all_i_ma.append(ima)

        if m.panel_temperature_c is not None:
            g["t_panel"].append(m.panel_temperature_c)
            all_t_panel.append(m.panel_temperature_c)
            if peak_panel_c is None or m.panel_temperature_c > peak_panel_c:
                peak_panel_c = m.panel_temperature_c

        case_val = m.case_temperature_c if m.case_temperature_c is not None else m.ambient_temperature_c
        if case_val is not None:
            g["t_case"].append(case_val)
            all_t_case.append(case_val)
            if peak_case_c is None or case_val > peak_case_c:
                peak_case_c = case_val

    sorted_keys = sorted(groups.keys())
    raw_power: list[float | None] = []
    raw_ref_mw: list[float | None] = []
    raw_tpanel: list[float | None] = []
    raw_tcase: list[float | None] = []

    for k in sorted_keys:
        g = groups[k]
        is_day_zero = resolved_bucket == "hour" and bool(rows)
        raw_power.append(
            round(sum(g["watts"]) / len(g["watts"]), 1) if g["watts"] else (0.0 if is_day_zero else None)
        )
        raw_ref_mw.append(
            round(sum(g["ref_mw"]) / len(g["ref_mw"]), 1) if g["ref_mw"] else (0.0 if is_day_zero else None)
        )
        raw_tpanel.append(round(sum(g["t_panel"]) / len(g["t_panel"]), 1) if g["t_panel"] else None)
        raw_tcase.append(round(sum(g["t_case"]) / len(g["t_case"]), 1) if g["t_case"] else None)

    passes = 2 if resolved_bucket == "hour" else 1
    sm_power = _smooth_series(raw_power, passes=passes)
    sm_ref_mw = _smooth_series(raw_ref_mw, passes=passes)
    sm_tpanel = _smooth_series(raw_tpanel, passes=1)
    sm_tcase = _smooth_series(raw_tcase, passes=1)

    points: list[dict[str, Any]] = []
    for idx, k in enumerate(sorted_keys):
        g = groups[k]
        peak_pt = (
            round(g["peak_w"], 1)
            if g["watts"]
            else (0.0 if resolved_bucket == "hour" and rows else None)
        )
        points.append({
            "key": k,
            "label": g["label"],
            "power_w": sm_power[idx],
            "peak_power_w": peak_pt,
            "ref_power_mw": sm_ref_mw[idx],
            "voltage_v": round(sum(g["v"]) / len(g["v"]), 2) if g["v"] else None,
            "current_ma": round(sum(g["i_ma"]) / len(g["i_ma"]), 1) if g["i_ma"] else None,
            "energy_kwh": round(g["energy_kwh"], 2),
            "panel_temperature_c": sm_tpanel[idx],
            "case_temperature_c": sm_tcase[idx],
            "fan_active": g["fan_on_samples"] > 0,
        })

    last_row = rows[-1] if rows else None

    return {
        "source": source,
        "bucket": resolved_bucket,
        "start_utc": start_utc.astimezone(UTC).isoformat(),
        "end_utc": end_utc.astimezone(UTC).isoformat(),
        "sample_count": len(rows),
        "installed_watts": round(cfg.panel_power_w * cfg.panel_count, 0),
        "summary": {
            "total_energy_kwh": round(total_energy_kwh, 2),
            "total_ref_wh": round(total_ref_wh, 2),
            "avg_daylight_power_w": round(sum(all_watts) / len(all_watts), 1) if all_watts else None,
            "peak_power_w": round(peak_watts, 1) if rows else None,
            "avg_ref_power_mw": round(sum(all_ref_mw) / len(all_ref_mw), 1) if all_ref_mw else None,
            "peak_ref_power_mw": round(peak_ref_mw, 1) if rows else None,
            "avg_voltage_v": round(sum(all_v) / len(all_v), 2) if all_v else None,
            "avg_current_ma": round(sum(all_i_ma) / len(all_i_ma), 1) if all_i_ma else None,
            "avg_panel_temperature_c": round(sum(all_t_panel) / len(all_t_panel), 1) if all_t_panel else None,
            "peak_panel_temperature_c": round(peak_panel_c, 1) if peak_panel_c is not None else None,
            "avg_case_temperature_c": round(sum(all_t_case) / len(all_t_case), 1) if all_t_case else None,
            "peak_case_temperature_c": round(peak_case_c, 1) if peak_case_c is not None else None,
            "last_fan_state": last_row.fan_state if last_row else None,
            "fan_triggered_in_range": fan_active_any,
        },
        "points": points,
    }
