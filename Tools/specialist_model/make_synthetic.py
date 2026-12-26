#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""声澜专项小模型：本地合成输入样本生成器（不依赖 GPU / Python 第三方库）。

生成两类任务输入（不含正式标签）：
  - remix_arrangement：带时间戳歌词、能量摘要、候选边界
  - live_mix：演出背景 + 节目单（演唱/乐器/话筒拾音或直插/推到顶）+ 现场输入通道

生成的样本用于：
  1) 本地跑通 validate_data / eval_predictions 链路；
  2) 上传到 GPU 机器让老师模型批量标注（teacher_label.py）；
  3) 与老师标注结果一起切分训练/验证集。

注意：歌词为脚本原创模板，不含任何现有版权歌曲歌词。
"""
from __future__ import annotations

import argparse
import json
import random
from pathlib import Path
from typing import Any, Dict, List, Tuple

import spec_common as sc

MOOD_LYRICS = {
    "gentle": [
        "晚风吹过安静的街", "灯光落在你的侧脸", "我们慢慢走过夏天",
        "把心事写进纸页", "远处传来轻轻和弦", "星光还留在窗前",
        "别急着说再见", "让这一刻慢一点", "回忆在掌心发甜",
        "等一场温柔晴天",
    ],
    "sad": [
        "雨落在旧站台", "你的名字还在口袋", "列车开往没有你的未来",
        "路灯照着空白", "说好的话被风吹散", "我一个人撑伞",
        "回忆慢慢变淡", "眼泪却不肯干", "把昨天锁进抽屉",
        "等时间给出答案",
    ],
    "energetic": [
        "心跳敲响整座舞台", "灯光亮起来别等待", "把音量推到最开",
        "今夜没有人能置身事外", "跟着节拍向前迈", "把烦恼全部抛开",
        "让汗水划过山脉", "我们冲进人海", "这一刻就要痛快",
        "把名字喊出来",
    ],
    "romantic": [
        "星星落在你眼睛", "玫瑰藏着小小约定", "你笑起来像风铃",
        "把拥抱留给黄昏", "手牵手走过长街", "每一朵云都像你",
        "心愿写进瓶中信", "时间停在这一瞬", "月光替我说动心",
        "余生都与你同行",
    ],
    "ethereal": [
        "云在海面轻轻漂流", "梦在指尖慢慢穿透", "回声飘向宇宙尽头",
        "让呼吸变得温柔", "星尘落在肩头", "所有声音变成丝绸",
        "我听见远方在招手", "光从指缝里流走", "把心事交给白昼",
        "在空灵里停留",
    ],
    "instrumental": [],
}

REMIX_STRUCTURE_TEMPLATES = [
    [("intro", 4), ("verse", 16), ("pre_chorus", 8), ("chorus", 16), ("verse", 12), ("chorus", 16), ("bridge", 8), ("ethereal", 8), ("chorus", 16), ("outro", 8)],
    [("intro", 4), ("verse", 12), ("chorus", 12), ("verse", 12), ("chorus", 12), ("bridge", 8), ("ethereal", 12), ("chorus", 16), ("outro", 8)],
    [("intro", 8), ("verse", 16), ("chorus", 16), ("verse", 12), ("pre_chorus", 8), ("chorus", 16), ("bridge", 8), ("chorus", 16), ("outro", 8)],
    [("intro", 4), ("instrumental", 12), ("verse", 12), ("chorus", 16), ("instrumental", 8), ("verse", 12), ("chorus", 16), ("outro", 8)],
]

LIVE_SCENES = [
    {"scene": "婚礼", "atmosphere": "温暖浪漫，中段有一点小高潮", "notes": "新人入场时音乐温柔，仪式后段可以明亮一点"},
    {"scene": "清吧", "atmosphere": "安静、轻柔、有故事感", "notes": "人声要清楚，不要盖过说话声"},
    {"scene": "Livehouse", "atmosphere": "热烈、炸一点，但主唱不能被伴奏盖住", "notes": "观众近，返送别啸叫"},
    {"scene": "派对", "atmosphere": "热闹、欢快、有推动力", "notes": "主持说话时音乐自动收一点"},
    {"scene": "开业活动", "atmosphere": "明亮、喜庆、偏轻快", "notes": "循环几轮表演，注意别失衡"},
    {"scene": "正式演出", "atmosphere": "开场稳、中段推进、结尾爆发", "notes": "整场要有起承转合"},
    {"scene": "安静分享会", "atmosphere": "轻柔、克制、突出讲述和人声", "notes": "背景音乐保持很低"},
    {"scene": "排练", "atmosphere": "均衡、清楚、方便听细节", "notes": "所有通道平衡即可，不用太炸"},
]

INSTRUMENTS_MIC = ["木吉他", "手风琴", "小提琴", "古筝", "萨克斯", "口琴", "原声钢琴", "打击箱鼓"]
INSTRUMENTS_DI = ["电吉他", "电贝斯", "合成器", "电子鼓", "电钢琴", "手风琴直插", "吉他 DI"]
CHANNEL_REMARKS = ["主演1", "主演2", "主唱", "主唱A", "伴唱A", "伴唱B", "和声1", "吉他麦", "环境麦", "主持麦", ""]
PROGRAM_NOTES = [
    "开场先稳住", "这一段要突出乐器细节", "副歌想更炸一点", "整体轻一点，不要压过讲述",
    "独奏部分推满一点", "人声为主，其它让一让", "结尾收得干净", "",
]


def _round2(v: float) -> float:
    return round(float(v), 2)


def gen_remix(idx: int, rng: random.Random) -> Dict[str, Any]:
    mood = rng.choice(list(MOOD_LYRICS.keys()))
    is_instrumental = (mood == "instrumental")
    template = rng.choice(REMIX_STRUCTURE_TEMPLATES)
    if is_instrumental:
        # 器乐样本不安排纯人声角色
        structure = [("intro", 4), ("instrumental", 16), ("chorus", 16), ("instrumental", 12),
                     ("pre_chorus", 8), ("chorus", 16), ("bridge", 8), ("outro", 8)]
    else:
        structure = list(template)
    bpm_ranges = {
        "gentle": (72, 104), "sad": (68, 96), "energetic": (110, 140),
        "romantic": (80, 112), "ethereal": (76, 104), "instrumental": (88, 132),
    }
    bpm = rng.randint(*bpm_ranges[mood])
    bar_sec = 4.0 * 60.0 / bpm
    total_bars = sum(b for _, b in structure)
    duration = total_bars * bar_sec
    title = f"合成曲目 {idx:04d}"

    # 按小节计算段落起止（隐藏真值，不写进输入）
    cur = 0
    sec_spans: List[Tuple[str, int, int]] = []
    for role, bars in structure:
        sec_spans.append((role, cur, cur + bars))
        cur += bars

    energy_summary = []
    lyrics: List[Dict[str, Any]] = []
    candidates = set()
    phrase_pool = MOOD_LYRICS[mood]
    phrase_cursor = rng.randrange(max(1, len(phrase_pool))) if phrase_pool else 0
    for role, b0, b1 in sec_spans:
        t0, t1 = b0 * bar_sec, b1 * bar_sec
        if 0 < b0 < total_bars:
            candidates.add(_round2(t0))
        if 0 < b1 < total_bars:
            candidates.add(_round2(t1))
        base_energy = {
            "intro": 0.28, "verse": 0.46, "pre_chorus": 0.60, "chorus": 0.88,
            "bridge": 0.55, "ethereal": 0.38, "instrumental": 0.58, "outro": 0.30,
        }.get(role, 0.5)
        vocal_base = {
            "intro": 0.25, "verse": 0.78, "pre_chorus": 0.88, "chorus": 0.96,
            "bridge": 0.65, "ethereal": 0.55, "instrumental": 0.0, "outro": 0.5,
        }.get(role, 0.5)
        # 每 4 小节给一条摘要
        for b in range(b0, b1, 4):
            frac = (b - b0) / max(1, b1 - b0)
            energy_val = max(0.05, min(1.0, base_energy + 0.06 * frac + rng.uniform(-0.04, 0.04)))
            energy_summary.append({
                "start_bar": b + 1,
                "end_bar": min(b1, b + 4),
                "energy": _round2(energy_val),
                "vocal_activity": _round2(max(0.0, min(1.0, vocal_base + rng.uniform(-0.05, 0.05)))),
                "rms_db": _round2(-28.0 + 18.0 * energy_val + rng.uniform(-1.0, 1.0)),
                "brightness": _round2(max(0.0, min(1.0, 0.25 + 0.55 * energy_val + rng.uniform(-0.05, 0.05)))),
            })
        if is_instrumental or role in ("intro", "outro"):
            continue
        if role == "ethereal":
            line_bars = list(range(b0 + 2, b1 - 1, 4))
        else:
            line_bars = list(range(b0, b1 - 1, 2))
        for b in line_bars:
            if not phrase_pool:
                break
            text = phrase_pool[phrase_cursor % len(phrase_pool)]
            phrase_cursor += 1
            st = b * bar_sec + rng.uniform(0.0, 0.12)
            en = st + bar_sec * 1.65
            if en > t1 - 0.1:
                en = t1 - 0.1
            if en - st < 0.5:
                continue
            lyrics.append({"start_sec": _round2(st), "end_sec": _round2(en), "text": text})
    # 加一些干扰候选边界（4 小节整数倍）
    for bar in range(4, total_bars, 4):
        candidates.add(_round2(bar * bar_sec))
    candidates = sorted(x for x in candidates if 0.5 < x < duration - 0.5)
    # 压缩输入长度，便于 1.5B 在 2048 上下文内稳定训练/推理
    if len(energy_summary) > 5:
        step = len(energy_summary) / 5.0
        energy_summary = [energy_summary[min(len(energy_summary) - 1, int(i * step))] for i in range(5)]
    if len(lyrics) > 4:
        step = len(lyrics) / 4.0
        lyrics = [lyrics[min(len(lyrics) - 1, int(i * step))] for i in range(4)]
    if len(candidates) > 6:
        step = len(candidates) / 6.0
        candidates = sorted({candidates[min(len(candidates) - 1, int(i * step))] for i in range(6)})
    inp = {
        "title": title,
        "bpm": bpm,
        "bars": total_bars,
        "time_signature": "4/4",
        "duration_sec": _round2(duration),
        "bar_duration_sec": round(bar_sec, 4),
        "has_vocals": not is_instrumental,
        "energy_summary": energy_summary,
        "lyric_lines": lyrics,
        "candidate_boundaries_sec": candidates,
    }
    return {"id": f"remix_{idx:05d}", "task": sc.TASK_REMIX, "input": inp}


def gen_live(idx: int, rng: random.Random) -> Dict[str, Any]:
    scene_obj = rng.choice(LIVE_SCENES)
    n_prog = rng.randint(2, 3)
    programs = []
    for pi in range(n_prog):
        kind_roll = rng.random()
        if kind_roll < 0.48:
            kind, src, inst = "vocal", None, None
            title = f"演唱节目 {pi + 1}"
        elif kind_roll < 0.80:
            kind = "instrument"
            src = rng.choice(["mic_acoustic", "line_di"])
            inst = rng.choice(INSTRUMENTS_MIC if src == "mic_acoustic" else INSTRUMENTS_DI)
            title = f"{inst}演奏 {pi + 1}"
        elif kind_roll < 0.93:
            kind, src, inst = "playback", None, None
            title = f"伴奏播放 {pi + 1}"
        else:
            kind, src, inst = "other", None, None
            title = f"互动环节 {pi + 1}"
        pref_roll = rng.random()
        if pref_roll < 0.18:
            pref = "push_to_top"
        elif pref_roll < 0.34:
            pref = "gentle"
        else:
            pref = "ai_balance"
        auto_next = rng.random() < 0.65
        programs.append({
            "id": f"p{pi + 1}",
            "title": title,
            "kind": kind,
            "instrument_source": src,
            "instrument": inst,
            "duration_sec": rng.randint(120, 320),
            "gap_after_sec": rng.choice([0, 2, 4, 6, 8, 10, 12]),
            "auto_next": auto_next,
            "volume_preference": pref,
            "notes": rng.choice(PROGRAM_NOTES),
        })

    n_ch = rng.randint(1, 2)
    channels = []
    # 保证部分样本有多位主演/主唱提示
    remarks = list(CHANNEL_REMARKS)
    rng.shuffle(remarks)
    lead_marked = rng.randrange(n_ch) if rng.random() < 0.25 else None
    for ci in range(n_ch):
        remark = remarks[ci % len(remarks)]
        ui_role = "unknown"
        if lead_marked == ci:
            ui_role = "lead"
            if not remark:
                remark = "主演1"
        elif remark.startswith("伴唱") or remark.startswith("和声"):
            ui_role = "backing"
        elif "吉他" in remark:
            ui_role = "instrument"
        elif "环境" in remark:
            ui_role = "ambient"
        has_signal = rng.random() < 0.92
        channels.append({
            "id": f"ch{ci + 1}",
            "device_name": rng.choice(["USB Audio Mic", "声卡输入", "无线麦接收器", "调音台 USB"]),
            "remark": remark,
            "ui_role": ui_role,
            "features": {
                "has_signal": has_signal,
                "rms_db": _round2(rng.uniform(-38.0, -16.0) if has_signal else -80.0),
                "peak_db": _round2(rng.uniform(-20.0, -4.0) if has_signal else -90.0),
                "vocal_activity": _round2(rng.uniform(0.0, 1.0) if has_signal else 0.0),
                "brightness": _round2(rng.uniform(0.15, 0.8) if has_signal else 0.0),
            },
        })
    inp = {
        "event": {
            "scene": scene_obj["scene"],
            "desired_atmosphere": scene_obj["atmosphere"],
            "notes": scene_obj["notes"],
            "phase": rng.choice(["opening", "middle", "climax", "finale"]),
            "next_mode": "auto_gap" if rng.random() < 0.5 else "manual",
        },
        "programs": programs,
        "channels": channels,
    }
    return {"id": f"live_{idx:05d}", "task": sc.TASK_LIVE, "input": inp}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--n-remix", type=int, default=60)
    ap.add_argument("--n-live", type=int, default=40)
    ap.add_argument("--seed", type=int, default=20261226)
    ap.add_argument("--out", required=True, help="输出目录")
    ap.add_argument("--with-silver", action="store_true", help="同时生成本地 smoke 银标与预测样例")
    args = ap.parse_args()

    rng = random.Random(args.seed)
    records = [gen_remix(i + 1, rng) for i in range(args.n_remix)]
    records += [gen_live(i + 1, rng) for i in range(args.n_live)]
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    inputs_path = out_dir / "inputs.jsonl"
    with inputs_path.open("w", encoding="utf-8") as f:
        for rec in records:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")
    print(f"inputs: {inputs_path} ({len(records)} 条: remix={args.n_remix}, live={args.n_live})")

    if args.with_silver:
        labels_path = out_dir / "labels_silver_smoke.jsonl"
        preds_path = out_dir / "predictions_silver_smoke.jsonl"
        bad = 0
        with labels_path.open("w", encoding="utf-8") as lf, preds_path.open("w", encoding="utf-8") as pf:
            for rec in records:
                label = sc.silver_label(rec)
                errs = sc.validate_label(rec["task"], label, rec["input"])
                if errs:
                    bad += 1
                    print(f"[WARN] silver invalid {rec['id']}: {errs[:3]}")
                lf.write(json.dumps({
                    "id": rec["id"], "task": rec["task"], "input": rec["input"],
                    "label": label, "label_source": "silver_smoke",
                }, ensure_ascii=False) + "\n")
                pf.write(json.dumps({
                    "id": rec["id"], "label": label, "raw_output": json.dumps(label, ensure_ascii=False),
                }, ensure_ascii=False) + "\n")
        print(f"silver labels: {labels_path} (invalid={bad})")
        print(f"smoke predictions: {preds_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())