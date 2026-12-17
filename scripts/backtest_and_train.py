#!/usr/bin/env python3
"""GoldPriceBarLite 量化回测与分布校准流水线 (Walk-Forward + Yang-Zhang/HAR-RV/EWMA + Bachelier-Levy + 非对称共形 + 跨市场领先信号)。

功能：
1. 读取 gold_extremes.db 中的 daily_bars / intraday_samples / secondary_quotes / forecast_logs；
2. 对 daily_bars 执行严格无前视偏差 (zero look-ahead) 的滚动 Walk-Forward 回测，对比：
   - 基准模型：静态 10 日 ATR 区间
   - 升级模型：Yang-Zhang/Rogers-Satchell + HAR-RV + EWMA 波动率 + Bachelier-Levy 漂移布朗最大极值分位数 + 非对称在线共形校准
   - 可选 LightGBM：传入 --train-lgbm 且本机已安装 numpy/lightgbm 时，执行滚动 Quantile (0.10/0.90) 训练对比
3. 提取 48 桶半小时分时波动率曲线（单步收益率缩尾防异常毛刺）与国内/伦敦金 FX 无关对数收益率差领先 Z-score；
4. 审计 forecast_logs 历史已结算预测的 原始明细 + 按交易日聚合 (1日=1样本) PICP 覆盖率 / Winkler 评分 / MAE。

用法：
  python scripts/backtest_and_train.py --source zs
  python scripts/backtest_and_train.py --db /path/to/gold_extremes.db --source gj --fee-rate 0.0
"""

from __future__ import annotations

import argparse
import configparser
import json
import math
import os
import sqlite3
import statistics
import sys
from pathlib import Path
from typing import Any

ORG = "GoldPriceBarLite"
APP = "GoldPriceBarLite"
DB_NAME = "gold_extremes.db"


def windows_appdata() -> Path:
    base = os.environ.get("APPDATA") or str(Path.home() / "AppData" / "Roaming")
    return Path(base)


def default_db_path() -> Path:
    if sys.platform.startswith("win"):
        return windows_appdata() / ORG / APP / DB_NAME
    xdg = os.environ.get("XDG_DATA_HOME") or str(Path.home() / ".local" / "share")
    return Path(xdg) / ORG / APP / DB_NAME


def candidate_ini_paths() -> list[Path]:
    paths: list[Path] = []
    if sys.platform.startswith("win"):
        paths.append(windows_appdata() / f"{ORG}.ini")
        paths.append(windows_appdata() / ORG / f"{APP}.ini")
    else:
        xdg_cfg = os.environ.get("XDG_CONFIG_HOME") or str(Path.home() / ".config")
        paths.append(Path(xdg_cfg) / ORG / f"{APP}.ini")
    return paths


def resolve_db_path(cli_db: str | None) -> Path:
    if cli_db:
        return Path(cli_db).expanduser().resolve()
    for ini_path in candidate_ini_paths():
        if ini_path.exists():
            cp = configparser.ConfigParser()
            try:
                cp.read(ini_path, encoding="utf-8")
                for section in cp.sections() + ["General"]:
                    if cp.has_option(section, "databaseDir"):
                        val = cp.get(section, "databaseDir").strip().strip('"')
                        if val:
                            return Path(val) / DB_NAME
            except Exception:
                pass
    return default_db_path()


def winkler_score(lower: float, upper: float, act_high: float, act_low: float, alpha: float = 0.20) -> float:
    width = max(0.0, upper - lower)
    miss_low = max(0.0, lower - act_low)
    miss_high = max(0.0, act_high - upper)
    return width + (2.0 / alpha) * (miss_low + miss_high)


def is_hit(pred: float, actual: float) -> bool:
    tol = max(0.30, pred * 0.0005)
    return abs(pred - actual) <= tol


def normal_cdf(x: float) -> float:
    return 0.5 * math.erfc(-x / math.sqrt(2.0))


def drifted_brownian_max_quantile(mu_rem: float, sigma_rem: float, target_prob: float) -> float:
    """精确溢出安全 Bachelier-Levy 漂移布朗运动运行最大值分位数: P(sup_{0<=s<=1} (mu*s + sigma*W_s) <= y) = target_prob."""
    if sigma_rem <= 1e-9 or not math.isfinite(sigma_rem):
        return max(0.0, mu_rem)
    p = max(0.50, min(0.995, target_prob))

    def cdf(y: float) -> float:
        if y <= 0.0:
            return 0.0
        z1 = (y - mu_rem) / sigma_rem
        z2 = (-y - mu_rem) / sigma_rem
        t1 = normal_cdf(z1)
        u = -z2 / math.sqrt(2.0)
        if u > 6.0:
            # 渐近恒等式: exp(2*mu*y/sig^2)*Phi(z2) = 0.5*exp(-z1^2/2)*erfcx(u)
            erfcx_u = (1.0 / (math.sqrt(math.pi) * u)) * (1.0 - 0.5 / (u * u))
            t2 = 0.5 * math.exp(-0.5 * z1 * z1) * erfcx_u
        else:
            expo = (2.0 * mu_rem * y) / (sigma_rem * sigma_rem)
            if expo > 700.0:
                t2 = 0.0
            else:
                t2 = math.exp(expo) * normal_cdf(z2)
        return max(0.0, min(1.0, t1 - t2))

    lo = 0.0
    hi = max(0.0, mu_rem) + 6.0 * sigma_rem
    while cdf(hi) < p and hi < max(0.0, mu_rem) + 40.0 * sigma_rem:
        hi *= 1.5
    for _ in range(44):
        mid = 0.5 * (lo + hi)
        if cdf(mid) < p:
            lo = mid
        else:
            hi = mid
    return 0.5 * (lo + hi)


def yang_zhang_bar_range(o: float, h: float, l: float, c: float, prev_c: float | None) -> tuple[float, float]:
    """Yang-Zhang / Rogers-Satchell 漂移无关波动率 + close-only 日线 Close-to-Close 兜底."""
    tr = max(0.0, h - l)
    jump_var = 0.0
    cc_var = 0.0
    if prev_c and prev_c > 0.0:
        tr = max(tr, abs(h - prev_c), abs(l - prev_c))
        if o > 0.0:
            lg = math.log(o / prev_c)
            jump_var = lg * lg
        if c > 0.0:
            lc = math.log(c / prev_c)
            cc_var = lc * lc

    rs_var = 0.0
    has_ohlc_spread = (h > l * 1.00005) and (o > 0.0) and (c > 0.0)
    if has_ohlc_spread:
        u = math.log(h / o)
        d = math.log(l / o)
        co = math.log(c / o)
        # Rogers-Satchell: E[u(u-co) + d(d-co)] = sigma^2 (漂移无关)
        rs_var = max(0.0, u * (u - co) + d * (d - co))
        # Garman-Klass 交叉稳健项
        hl = math.log(h / l)
        gk_var = max(0.0, 0.5 * hl * hl - (2.0 * math.log(2.0) - 1.0) * co * co)
        intraday_var = 0.60 * rs_var + 0.40 * gk_var
        total_var = intraday_var + 0.50 * jump_var
    else:
        # 针对 close-only 补录日线 (O=H=L=C)，用 Close-to-Close 对数收益方差兜底，不再退化为 0
        total_var = cc_var

    # 离散 48 桶等价日振幅换算因子 1.48（与 C++ goldsdk 保持一致）
    yz_range = 1.48 * c * math.sqrt(max(0.0, total_var)) if c > 0.0 else tr
    if tr > 1e-9 and yz_range > 1e-9:
        blended = 0.45 * tr + 0.55 * yz_range
    else:
        blended = max(tr, yz_range)
    return tr, blended


def wilder_rsi(closes: list[float], period: int = 14) -> float:
    if len(closes) <= period:
        return 50.0
    gains = 0.0
    losses = 0.0
    for i in range(1, period + 1):
        d = closes[i] - closes[i - 1]
        if d >= 0.0:
            gains += d
        else:
            losses -= d
    avg_gain = gains / period
    avg_loss = losses / period
    for i in range(period + 1, len(closes)):
        d = closes[i] - closes[i - 1]
        g = d if d > 0.0 else 0.0
        lo = -d if d < 0.0 else 0.0
        avg_gain = (avg_gain * (period - 1) + g) / period
        avg_loss = (avg_loss * (period - 1) + lo) / period
    if avg_loss < 1e-12:
        return 50.0 if avg_gain < 1e-12 else 100.0
    rs = avg_gain / avg_loss
    return 100.0 - 100.0 / (1.0 + rs)


def kaufman_er(closes: list[float], window: int = 10) -> float:
    if len(closes) <= window:
        return 0.0
    net = abs(closes[-1] - closes[-1 - window])
    path = sum(abs(closes[i] - closes[i - 1]) for i in range(len(closes) - window, len(closes)))
    return min(1.0, net / path) if path > 1e-12 else 0.0


def asymmetric_conformal_scale(
    pred_highs: list[float],
    pred_lows: list[float],
    act_highs: list[float],
    act_lows: list[float],
    target_cov: float = 0.80,
) -> tuple[float, float, float]:
    """非对称在线共形校准，返回 (symmetric_scale, high_scale, low_scale)."""
    sym_ratios: list[float] = []
    hi_ratios: list[float] = []
    lo_ratios: list[float] = []
    for ph, pl, ah, al in zip(pred_highs, pred_lows, act_highs, act_lows):
        if ph <= pl or ah < al:
            continue
        half = max(0.10, 0.5 * (ph - pl))
        mid = 0.5 * (ph + pl)
        req_hi = max(0.0, ah - mid) / half
        req_lo = max(0.0, mid - al) / half
        req_sym = max(req_hi, req_lo)
        sym_ratios.append(max(0.50, min(2.20, req_sym)))
        hi_ratios.append(max(0.50, min(2.20, req_hi)))
        lo_ratios.append(max(0.50, min(2.20, req_lo)))

    n = len(sym_ratios)
    if n < 5:
        return 1.0, 1.0, 1.0

    def finite_quantile(vals: list[float], q: float) -> float:
        s = sorted(vals)
        # 有限样本共形修正: ceil((n + 1) * q) / n
        idx = min(len(s) - 1, max(0, math.ceil((len(s) + 1) * q) - 1))
        return s[idx]

    # 双边联合覆盖率 target_cov -> 单边目标覆盖率 sqrt(target_cov) (约 0.894 对应 80%)
    one_sided_q = max(0.65, min(0.96, 1.0 - 0.5 * (1.0 - target_cov)))
    alpha = min(1.0, n / 18.0)

    def shrink(raw_q: float) -> float:
        return max(0.75, min(1.50, 1.0 + alpha * (raw_q - 1.0)))

    sym_s = shrink(finite_quantile(sym_ratios, target_cov))
    hi_s = shrink(finite_quantile(hi_ratios, one_sided_q))
    lo_s = shrink(finite_quantile(lo_ratios, one_sided_q))
    return sym_s, hi_s, lo_s


def run_walk_forward(
    bars: list[tuple[str, float, float, float, float]],
    target_coverage: float,
    fee_rate: float,
    train_lgbm: bool,
) -> dict[str, Any]:
    if len(bars) < 35:
        return {"error": f"日线样本不足 ({len(bars)} 条，至少需要 35 条)"}

    trs: list[float] = []
    har_inputs: list[float] = []
    closes: list[float] = []
    ewma_var: float | None = None
    ewma_lambda = 0.80

    rec_ph: list[float] = []
    rec_pl: list[float] = []
    rec_ah: list[float] = []
    rec_al: list[float] = []

    model_cov = 0
    naive_cov = 0
    model_winkler = 0.0
    naive_winkler = 0.0
    model_mae_h = 0.0
    model_mae_l = 0.0
    naive_mae_h = 0.0
    naive_mae_l = 0.0
    model_hits = 0
    naive_hits = 0
    trade_signals = 0
    trade_net_pnl = 0.0

    lgbm_features: list[list[float]] = []
    lgbm_targets_h: list[float] = []
    lgbm_targets_l: list[float] = []

    eval_count = 0
    one_sided_prob = max(0.70, min(0.96, 1.0 - 0.5 * (1.0 - target_coverage)))
    for i, (_dt, o, h, l, c) in enumerate(bars):
        prev_c = closes[-1] if closes else None
        tr, blended = yang_zhang_bar_range(o, h, l, c, prev_c)

        if i >= 25 and prev_c and prev_c > 0.0:
            rv1 = har_inputs[-1]
            rv5 = sum(har_inputs[-5:]) / 5.0
            rv22 = sum(har_inputs[-22:]) / 22.0
            har_range = 0.28 * rv1 + 0.47 * rv5 + 0.25 * rv22
            ewma_range = math.sqrt(ewma_var) if (ewma_var is not None and ewma_var > 0.0) else har_range
            # 融合 HAR-RV 长期记忆与 EWMA 突变响应
            pred_range = 0.65 * har_range + 0.35 * ewma_range

            atr10 = sum(trs[-10:]) / 10.0
            er10 = kaufman_er(closes, 10)
            rsi14 = wilder_rsi(closes, 14)

            ma5 = sum(closes[-5:]) / 5.0
            ma20 = sum(closes[-20:]) / 20.0
            # 日内预期漂移 mu（受趋势效率比 ER 调制，避免震荡期过度偏移）
            sigma_est = max(0.15, pred_range / 1.48)
            drift_dir = 0.14 if ma5 > ma20 else -0.14
            if er10 < 0.25:
                drift_dir *= 0.40
            mu_day = drift_dir * sigma_est

            _sym_s, hi_scale, lo_scale = asymmetric_conformal_scale(
                rec_ph[-30:], rec_pl[-30:], rec_ah[-30:], rec_al[-30:], target_coverage
            )
            q_up = drifted_brownian_max_quantile(mu_day, sigma_est, one_sided_prob) * hi_scale
            q_dn = drifted_brownian_max_quantile(-mu_day, sigma_est, one_sided_prob) * lo_scale

            anchor = o if o > 0.0 else prev_c
            m_high = anchor + q_up
            m_low = anchor - q_dn

            n_high = anchor + atr10 * 0.55
            n_low = anchor - atr10 * 0.55

            tol = max(0.30, h * 0.0005)
            if h <= m_high + tol and l >= m_low - tol:
                model_cov += 1
            if h <= n_high + tol and l >= n_low - tol:
                naive_cov += 1

            model_winkler += winkler_score(m_low, m_high, h, l, alpha=1.0 - target_coverage)
            naive_winkler += winkler_score(n_low, n_high, h, l, alpha=1.0 - target_coverage)
            model_mae_h += abs(m_high - h)
            model_mae_l += abs(m_low - l)
            naive_mae_h += abs(n_high - h)
            naive_mae_l += abs(n_low - l)
            model_hits += int(is_hit(m_high, h)) + int(is_hit(m_low, l))
            naive_hits += int(is_hit(n_high, h)) + int(is_hit(n_low, l))
            eval_count += 1

            # 严格无前视偏差 (zero look-ahead)：仅用开盘已知的 anchor / m_high 估算卖出手续费，严禁使用未来收盘价 c 做入场过滤
            exp_gain = m_high - anchor
            exp_risk = max(0.10, anchor - m_low)
            est_sell_fee = m_high * fee_rate
            net_gain = exp_gain - est_sell_fee
            min_net_gain = max(1.2, anchor * 0.0015)
            if er10 >= 0.30 and rsi14 < 68.0 and net_gain >= min_net_gain and (net_gain / exp_risk) >= 1.4:
                trade_signals += 1
                trade_net_pnl += (c - anchor) - c * fee_rate

            rec_ph.append(m_high)
            rec_pl.append(m_low)
            rec_ah.append(h)
            rec_al.append(l)

            lgbm_features.append(
                [rv1, rv5, rv22, ewma_range, atr10, er10, rsi14, (closes[-1] / ma20 - 1.0) if ma20 > 0 else 0.0]
            )
            lgbm_targets_h.append(h - anchor)
            lgbm_targets_l.append(l - anchor)

        trs.append(tr)
        har_inputs.append(blended)
        if blended > 0.0:
            sq = blended * blended
            ewma_var = sq if ewma_var is None else (ewma_lambda * ewma_var + (1.0 - ewma_lambda) * sq)
        closes.append(c)

    out: dict[str, Any] = {
        "evaluated_days": eval_count,
        "har_ewma_bachelier_conformal": {
            "picp_pct": round(100.0 * model_cov / eval_count, 2),
            "winkler_score": round(model_winkler / eval_count, 3),
            "hit_rate_pct": round(100.0 * model_hits / (2 * eval_count), 2),
            "mae_high": round(model_mae_h / eval_count, 3),
            "mae_low": round(model_mae_l / eval_count, 3),
        },
        "naive_atr10": {
            "picp_pct": round(100.0 * naive_cov / eval_count, 2),
            "winkler_score": round(naive_winkler / eval_count, 3),
            "hit_rate_pct": round(100.0 * naive_hits / (2 * eval_count), 2),
            "mae_high": round(naive_mae_h / eval_count, 3),
            "mae_low": round(naive_mae_l / eval_count, 3),
        },
        "fee_aware_trades": {
            "count": trade_signals,
            "cumulative_net_pnl_per_unit": round(trade_net_pnl, 3),
        },
    }

    if train_lgbm:
        try:
            import lightgbm as lgb  # type: ignore
            import numpy as np  # type: ignore

            if len(lgbm_features) >= 80:
                X = np.asarray(lgbm_features, dtype=float)
                yh = np.asarray(lgbm_targets_h, dtype=float)
                yl = np.asarray(lgbm_targets_l, dtype=float)
                split = max(40, int(len(X) * 0.65))
                q_lo_model = lgb.LGBMRegressor(
                    objective="quantile",
                    alpha=(1.0 - target_coverage) * 0.5,
                    n_estimators=80,
                    learning_rate=0.05,
                    verbose=-1,
                )
                q_hi_model = lgb.LGBMRegressor(
                    objective="quantile",
                    alpha=1.0 - (1.0 - target_coverage) * 0.5,
                    n_estimators=80,
                    learning_rate=0.05,
                    verbose=-1,
                )
                q_lo_model.fit(X[:split], yl[:split])
                q_hi_model.fit(X[:split], yh[:split])
                pred_lo = q_lo_model.predict(X[split:])
                pred_hi = q_hi_model.predict(X[split:])
                cov = 0
                wink = 0.0
                for pl_off, ph_off, al_off, ah_off in zip(pred_lo, pred_hi, yl[split:], yh[split:]):
                    if ah_off <= ph_off and al_off >= pl_off:
                        cov += 1
                    wink += winkler_score(
                        float(pl_off), float(ph_off), float(ah_off), float(al_off), alpha=1.0 - target_coverage
                    )
                n_test = len(X) - split
                out["lgbm_quantile_oos"] = {
                    "oos_days": n_test,
                    "picp_pct": round(100.0 * cov / n_test, 2),
                    "winkler_score": round(wink / n_test, 3),
                }
            else:
                out["lgbm_quantile_oos"] = {"skipped": f"样本 {len(lgbm_features)} < 80，暂跳过 GBDT"}
        except ImportError:
            out["lgbm_quantile_oos"] = {"skipped": "未安装 lightgbm/numpy，已自动使用纯标准库 Yang-Zhang/HAR-RV/EWMA + Bachelier-Levy + 非对称共形引擎"}

    return out


def analyze_intraday_profile(conn: sqlite3.Connection, source: str) -> dict[str, Any]:
    rows = conn.execute(
        "SELECT trade_date, minute_key, price FROM intraday_samples WHERE source = ? ORDER BY trade_date ASC, minute_key ASC",
        (source,),
    ).fetchall()
    if len(rows) < 20:
        return {"days": 0, "top_30min_buckets": []}

    bucket_sq = [0.0] * 48
    bucket_cnt = [0] * 48
    days = set()
    prev_day = None
    prev_px = 0.0
    for day, mk, px in rows:
        days.add(day)
        if px is None or px <= 0.0:
            continue
        px_f = float(px)
        if day == prev_day and prev_px > 0.0 and mk and len(mk) >= 5:
            try:
                hh, mm = int(mk[:2]), int(mk[3:5])
                b = max(0, min(47, (hh * 60 + mm) // 30))
                # 单步对数收益率缩尾至 [-4%, +4%]，防止异常毛刺或停盘补录污染分时波动权重
                ret = max(-0.04, min(0.04, math.log(px_f / prev_px)))
                bucket_sq[b] += ret * ret
                bucket_cnt[b] += 1
            except ValueError:
                pass
        prev_day = day
        prev_px = px_f

    per_step_var = [(bucket_sq[i] / bucket_cnt[i]) if bucket_cnt[i] >= 3 else 0.0 for i in range(48)]
    total = sum(per_step_var)
    if total <= 0.0:
        return {"days": len(days), "top_30min_buckets": []}
    ranked = sorted(
        [
            (
                f"{(i * 30) // 60:02d}:{(i * 30) % 60:02d}-{((i + 1) * 30) // 60:02d}:{((i + 1) * 30) % 60:02d}",
                round(100.0 * per_step_var[i] / total, 2),
                bucket_cnt[i],
            )
            for i in range(48)
            if per_step_var[i] > 0.0
        ],
        key=lambda x: x[1],
        reverse=True,
    )
    return {"days": len(days), "top_30min_buckets": ranked[:8]}


def analyze_cross_market_lead(conn: sqlite3.Connection, source: str) -> dict[str, Any]:
    expected_sec = "zs" if source.lower() in ("gj", "xau") else "gj"
    rows = conn.execute(
        """SELECT ts, primary_price, secondary_price
           FROM secondary_quotes
           WHERE primary_source = ? AND secondary_source = ?
             AND primary_price > 0 AND secondary_price > 0
           ORDER BY ts DESC LIMIT 80""",
        (source, expected_sec),
    ).fetchall()
    if len(rows) < 12:
        return {"samples": len(rows), "expected_secondary": expected_sec, "latest_lead_z": None}
    # 按时间升序，计算 FX 无关的 5 步对数收益率差 (secondary_ret - primary_ret)
    rows.reverse()
    p_px = [float(r[1]) for r in rows]
    s_px = [float(r[2]) for r in rows]
    step = 5
    spreads: list[float] = []
    for i in range(step, len(rows)):
        r_p = math.log(p_px[i] / p_px[i - step])
        r_s = math.log(s_px[i] / s_px[i - step])
        spreads.append(max(-0.04, min(0.04, r_s - r_p)))
    if len(spreads) < 6:
        return {"samples": len(rows), "expected_secondary": expected_sec, "latest_lead_z": None}
    mean_sp = statistics.fmean(spreads)
    stdev_sp = max(0.0004, statistics.pstdev(spreads))  # 4bp 波动地板，防平稳期除零放大噪声
    z = max(-3.0, min(3.0, (spreads[-1] - mean_sp) / stdev_sp))
    return {
        "samples": len(rows),
        "expected_secondary": expected_sec,
        "latest_5step_spread_bps": round(spreads[-1] * 10000.0, 2),
        "mean_5step_spread_bps": round(mean_sp * 10000.0, 2),
        "latest_lead_z": round(z, 3),
    }


def _summarize_forecast_rows(rows: list[tuple[float, float, float, float]]) -> dict[str, Any]:
    if not rows:
        return {"count": 0}
    cov = 0
    hits = 0
    wink = 0.0
    mae = 0.0
    for ph, pl, ah, al in rows:
        tol = max(0.30, ph * 0.0005)
        if ah <= ph + tol and al >= pl - tol:
            cov += 1
        hits += int(is_hit(ph, ah)) + int(is_hit(pl, al))
        wink += winkler_score(pl, ph, ah, al, alpha=0.20)
        mae += 0.5 * (abs(ph - ah) + abs(pl - al))
    n = len(rows)
    return {
        "count": n,
        "picp_pct": round(100.0 * cov / n, 2),
        "hit_rate_pct": round(100.0 * hits / (2 * n), 2),
        "mean_winkler": round(wink / n, 3),
        "mae": round(mae / n, 3),
    }


def audit_forecast_logs(conn: sqlite3.Connection, source: str) -> dict[str, Any]:
    raw_rows = conn.execute(
        """SELECT pred_high, pred_low, actual_high, actual_low
           FROM forecast_logs
           WHERE settled = 1 AND source = ? AND actual_high > 0 AND actual_low > 0
           ORDER BY made_at DESC LIMIT 200""",
        (source,),
    ).fetchall()
    if not raw_rows:
        return {"settled_count": 0}

    # 按交易日聚合 (1 交易日 = 1 独立样本)，避免单日高频刷新导致覆盖率失真
    daily_rows = conn.execute(
        """SELECT AVG(pred_high), AVG(pred_low), MAX(actual_high), MIN(actual_low)
           FROM forecast_logs
           WHERE settled = 1 AND source = ? AND actual_high > 0 AND actual_low > 0
           GROUP BY substr(made_at, 1, 10)
           ORDER BY substr(made_at, 1, 10) DESC
           LIMIT 60""",
        (source,),
    ).fetchall()

    raw_summary = _summarize_forecast_rows([(float(a), float(b), float(c), float(d)) for a, b, c, d in raw_rows])
    daily_summary = _summarize_forecast_rows([(float(a), float(b), float(c), float(d)) for a, b, c, d in daily_rows])
    return {
        "settled_count": raw_summary["count"],
        "picp_pct": raw_summary["picp_pct"],
        "hit_rate_pct": raw_summary["hit_rate_pct"],
        "mean_winkler": raw_summary["mean_winkler"],
        "mae": raw_summary["mae"],
        "daily_aggregated": daily_summary,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="GoldPriceBarLite 量化回测与模型审计脚本")
    parser.add_argument("--db", help="gold_extremes.db 路径（可选，默认自动读取软件配置）")
    parser.add_argument("--source", default="zs", help="品种数据源: zs / ms / gj (默认 zs)")
    parser.add_argument("--fee-rate", type=float, default=None, help="卖出费率（zs/ms默认0.004, gj默认0.0）")
    parser.add_argument("--target-coverage", type=float, default=0.80, help="共形目标区间覆盖率 (默认 0.80)")
    parser.add_argument("--train-lgbm", action="store_true", help="尝试运行 LightGBM Quantile 对比训练")
    parser.add_argument("--json-out", help="将结果输出为 JSON 文件")
    args = parser.parse_args()

    db_path = resolve_db_path(args.db)
    if not db_path.exists():
        print(f"未找到数据库文件: {db_path}", file=sys.stderr)
        return 1

    fee_rate = args.fee_rate
    if fee_rate is None:
        fee_rate = 0.0 if args.source.lower() in ("gj", "xau") else 0.004

    conn = sqlite3.connect(str(db_path))
    try:
        bars = conn.execute(
            """SELECT trade_date, open_price, high_price, low_price, close_price
               FROM daily_bars WHERE source = ? AND close_price > 0
               ORDER BY trade_date ASC""",
            (args.source,),
        ).fetchall()

        report = {
            "db_path": str(db_path),
            "source": args.source,
            "fee_rate": fee_rate,
            "walk_forward": run_walk_forward(bars, args.target_coverage, fee_rate, args.train_lgbm),
            "intraday_variance_profile": analyze_intraday_profile(conn, args.source),
            "cross_market_lead": analyze_cross_market_lead(conn, args.source),
            "forecast_logs_audit": audit_forecast_logs(conn, args.source),
        }
    finally:
        conn.close()

    print(json.dumps(report, ensure_ascii=False, indent=2))
    if args.json_out:
        Path(args.json_out).write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
