#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""airemax 第 2 轮优化：A/B 试听包与指标对比生成器（本地离线、纯 Python + numpy）。"""
import argparse
import csv
import math
import wave
from pathlib import Path

import numpy as np


def read_tsv(path: Path):
    if not path.exists():
        return []
    with open(path, encoding="utf-8-sig") as f:
        return list(csv.DictReader(f, delimiter="\t"))


def read_wav(path: Path):
    with wave.open(str(path), "rb") as w:
        ch = w.getnchannels()
        sw = w.getsampwidth()
        sr = w.getframerate()
        n = w.getnframes()
        raw = w.readframes(n)
    if sw == 2:
        x = np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0
    elif sw == 4:
        x = np.frombuffer(raw, dtype="<i4").astype(np.float32) / 2147483648.0
    elif sw == 1:
        x = (np.frombuffer(raw, dtype=np.uint8).astype(np.float32) - 128.0) / 128.0
    else:
        raise ValueError(f"unsupported wav sample width {sw}: {path}")
    x = x.reshape(-1, ch)
    if ch == 1:
        x = np.repeat(x, 2, axis=1)
    elif ch > 2:
        x = x[:, :2]
    return x.astype(np.float32), sr


def write_wav16(path: Path, x: np.ndarray, sr: int):
    path.parent.mkdir(parents=True, exist_ok=True)
    x = np.clip(x, -0.999, 0.999)
    pcm = (x * 32767.0).astype("<i2")
    with wave.open(str(path), "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(sr)
        w.writeframes(pcm.tobytes())


def rms_of(x: np.ndarray) -> float:
    return float(np.sqrt(np.mean(x.astype(np.float64) ** 2))) if len(x) else 0.0


def norm_rms(x: np.ndarray, target_db=-18.0):
    r = rms_of(x)
    if r < 1e-7:
        return x.copy()
    g = (10.0 ** (target_db / 20.0)) / r
    y = x * g
    pk = float(np.max(np.abs(y))) if len(y) else 0.0
    if pk > 0.86:
        y *= 0.86 / pk
    return y.astype(np.float32)


def norm_pair(a: np.ndarray, b: np.ndarray, target_db=-18.0):
    # 同一组增益归一，保留 A/B 之间的相对响度差异，便于判断“等响度交叉过渡”
    comb = np.concatenate([a, b], axis=0)
    r = rms_of(comb)
    if r < 1e-7:
        return a.copy(), b.copy()
    g = (10.0 ** (target_db / 20.0)) / r
    aa, bb = a * g, b * g
    pk = max(float(np.max(np.abs(aa))) if len(aa) else 0.0, float(np.max(np.abs(bb))) if len(bb) else 0.0)
    if pk > 0.86:
        aa *= 0.86 / pk
        bb *= 0.86 / pk
    return aa.astype(np.float32), bb.astype(np.float32)


def fade_edges(x: np.ndarray, sr: int, ms=8.0):
    if len(x) == 0:
        return x
    n = min(len(x) // 2, int(sr * ms / 1000.0))
    if n <= 1:
        return x
    y = x.copy()
    ramp = np.linspace(0.0, 1.0, n, dtype=np.float32)[:, None]
    y[:n] *= ramp
    y[-n:] *= ramp[::-1]
    return y


def concat_with_gap(parts, sr: int, gap_sec=0.5):
    gap = np.zeros((int(round(gap_sec * sr)), 2), dtype=np.float32)
    out = []
    for i, p in enumerate(parts):
        if i:
            out.append(gap)
        out.append(p)
    return np.concatenate(out, axis=0) if out else np.zeros((0, 2), dtype=np.float32)


def section_rows_map(root: Path):
    m = {}
    for r in read_tsv(root / "baseline_sections.tsv"):
        m.setdefault(r["case"], []).append(r)
    for k in m:
        m[k].sort(key=lambda r: int(r.get("index", 0) or 0))
    return m


def pick_boundaries(rows):
    """基于 after 段落表选最多 5 个关键交界：Drop 入口 / Drop→Ethereal / Ethereal→Build / Drop→Outro。"""
    out = []
    drop_no = 0
    for i, r in enumerate(rows):
        if i == 0:
            continue
        typ = r.get("type", "")
        prev = rows[i - 1].get("type", "")
        t = float(r.get("startSec", 0.0))
        label = None
        cat = None
        if typ == "drop":
            drop_no += 1
            label = f"Drop{drop_no}_入口"
            cat = "Build_to_Drop"
        elif prev == "drop" and typ == "ethereal":
            label = "Drop_to_Ethereal"
            cat = "Drop_to_Ethereal"
        elif prev == "ethereal" and typ == "build":
            label = "Ethereal_to_Build"
            cat = "Ethereal_to_Build"
        elif prev == "drop" and typ == "outro":
            label = "Drop_to_Outro"
            cat = "Drop_to_Outro"
        if label:
            out.append({"index": int(r.get("index", i + 1)), "time": t, "label": label, "category": cat,
                        "from": prev, "to": typ})
    # 优先保留 Drop 入口、Drop->Ethereal、Drop->Outro；最多 5 个
    prio = {"Build_to_Drop": 0, "Drop_to_Ethereal": 1, "Drop_to_Outro": 2, "Ethereal_to_Build": 3}
    out.sort(key=lambda b: (b["time"]))
    if len(out) > 5:
        keep = set(sorted(out, key=lambda b: (prio.get(b["category"], 9), b["time"]))[:5])
        out = [b for b in out if b in keep]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--before", required=True)
    ap.add_argument("--after", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--title", default="airemax 第 2 轮优化")
    ap.add_argument("--before-label", default="第 1 轮 v4")
    ap.add_argument("--after-label", default="第 2 轮 round2")
    args = ap.parse_args()

    before = Path(args.before).resolve()
    after = Path(args.after).resolve()
    out = Path(args.out).resolve()
    (out / "full").mkdir(parents=True, exist_ok=True)
    (out / "boundaries").mkdir(parents=True, exist_ok=True)

    bsum = {r["case"]: r for r in read_tsv(before / "baseline_summary.tsv")}
    asum = {r["case"]: r for r in read_tsv(after / "baseline_summary.tsv")}
    bsec = section_rows_map(before)
    asec = section_rows_map(after)

    metric_cols = [
        "qualityScore", "mixScore", "musicScore", "loudnessScore", "dynamicsScore", "peakScore",
        "transitionScore", "structureScore", "hookScore", "sourceDiversityScore", "vocalCutScore",
        "duplicateSourceRatio", "structureConfidence", "maxSectionLoudnessDeviation", "maxBoundaryStepRatio",
        "maxVocalJumpDb", "vocalBurstCount", "boundaryClickCount", "clipSamples", "reassignedSections",
        "candidateEvals", "vocalCutSafe", "vocalCutChecked", "wallSec", "cpuTotalSec", "peakWorkingSetMB",
        "candidatePlans", "selectedPlanIndex", "selectedPlanScore", "drop2DiffLayers", "drop2AltSourceBar",
        "vocalBreath", "vocalBreathSafe", "vocalBreathRepair", "bpm", "bars", "durationSec",
    ]

    mrows = []
    idx_rows = []
    readme_cases = []
    for cid, ar in asum.items():
        br = bsum.get(cid, {})
        bprev = before / "cases" / cid / "preview" / "mix_preview.wav"
        aprev = after / "cases" / cid / "preview" / "mix_preview.wav"
        if not bprev.exists() or not aprev.exists():
            print(f"[warn] missing preview for {cid}: before={bprev.exists()} after={aprev.exists()}")
            continue
        bx, sr = read_wav(bprev)
        ax, sr2 = read_wav(aprev)
        if sr != sr2:
            print(f"[warn] sr mismatch {cid}: {sr} vs {sr2}")
        nx = norm_rms(bx, -18.0)
        axn = norm_rms(ax, -18.0)
        full_ab = concat_with_gap([nx, axn], sr, 0.6)
        fname = f"full/{cid}_v4_vs_round2_AB.wav"
        write_wav16(out / fname, full_ab, sr)
        idx_rows.append({"file": fname, "case": cid, "kind": "full", "label": "整曲 A→B", "durationSec": round(len(full_ab) / sr, 2),
                         "note": f"前= {args.before_label}；后= {args.after_label}；各归一至 -18 dBFS RMS"})

        rows = asec.get(cid, [])
        bnds = pick_boundaries(rows)
        for bnd in bnds:
            t = bnd["time"]
            pre_sec, post_sec = 3.0, 3.6
            a0 = max(0, int(round((t - pre_sec) * sr)))
            a1 = min(len(bx), int(round((t + post_sec) * sr)))
            b0 = max(0, int(round((t - pre_sec) * sr)))
            b1 = min(len(ax), int(round((t + post_sec) * sr)))
            if a1 - a0 < int(0.5 * sr) or b1 - b0 < int(0.5 * sr):
                continue
            ca = fade_edges(bx[a0:a1], sr)
            cb = fade_edges(ax[b0:b1], sr)
            ca, cb = norm_pair(ca, cb, -18.0)
            ab = concat_with_gap([ca, cb], sr, 0.35)
            bn = f"boundaries/{cid}__b{bnd['index']:02d}_{bnd['label']}_AB.wav"
            write_wav16(out / bn, ab, sr)
            idx_rows.append({"file": bn, "case": cid, "kind": "boundary", "label": f"{bnd['from']}→{bnd['to']}（{bnd['label']}）",
                             "durationSec": round(len(ab) / sr, 2),
                             "note": f"边界 {t:.2f}s，前 {pre_sec}s + 后 {post_sec}s；同增益等响度归一；前= {args.before_label}，后= {args.after_label}"})

        row = {"case": cid, "note_after": ar.get("note", ""), "note_before": br.get("note", "")}
        for c in metric_cols:
            row[f"before_{c}"] = br.get(c, "")
            row[f"after_{c}"] = ar.get(c, "")
        for c in ["candidateScores", "reassignmentDetail", "drop2AltLayers", "vocalBreath"]:
            row[f"before_{c}"] = br.get(c, "")
        for c in ["candidateScores", "reassignmentDetail", "drop2AltLayers"]:
            row[f"after_{c}"] = ar.get(c, "")
        mrows.append(row)
        readme_cases.append((cid, ar, br, fname, len(bnds)))

    if mrows:
        cols = ["case", "note_after", "note_before"]
        for c in metric_cols:
            cols += [f"before_{c}", f"after_{c}"]
        for c in ["candidateScores", "reassignmentDetail", "drop2AltLayers", "vocalBreath"]:
            cols += [f"before_{c}", f"after_{c}"]
        with open(out / "metrics_compare.tsv", "w", encoding="utf-8", newline="") as f:
            w = csv.DictWriter(f, fieldnames=cols, delimiter="\t", extrasaction="ignore")
            w.writeheader()
            w.writerows(mrows)
    with open(out / "index.tsv", "w", encoding="utf-8", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["file", "case", "kind", "label", "durationSec", "note"], delimiter="\t")
        w.writeheader()
        w.writerows(idx_rows)

    readme = [f"# {args.title} · 改动前后 A/B 试听包", "",
              f"- 顺序约定：A = {args.before_label}；B = {args.after_label}。",
              "- 文件内约定：A 片段 → 静音间隔（整曲 0.6s / 边界 0.35s）→ B 片段。",
              "- 响度约定：整曲 A/B 各自归一至约 -18 dBFS RMS；边界片段同一增益归一，保留相对响度差供判断等响度过渡；峰值均限制在 -1.3 dBFS 内。",
              "- 边界时间取自本轮 after 时间线；边界片段为交界前 3.0s + 交界后 3.6s。", "",
              "## 文件", "", "| 用例 | 说明 | 整曲 A/B | 边界 A/B 数 |", "| --- | --- | --- | --- |"]
    for cid, ar, br, fname, nb in readme_cases:
        readme.append(f"| {cid} | {ar.get('note','')} | `{fname}` | {nb} |")
    readme += ["", "## 指标对比", "", "详见 `metrics_compare.tsv`（包含 quality/mix/music/transition、响度偏差、边界跳变、人声突跳、人声切点、源多样性、Drop2 差异层数、候选编排评分与人声呼吸次数等）。"]
    (out / "README.md").write_text("\n".join(readme) + "\n", encoding="utf-8")
    print(f"packaged cases={len(mrows)} files={len(idx_rows)} out={out}")


if __name__ == "__main__":
    main()
