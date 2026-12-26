#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""声澜 Studio 专项小模型：任务契约、Prompt、校验与 smoke 银标。

只依赖 Python 标准库，Windows 本地即可运行。
正式训练标签必须由 GPU 上的老师模型通过 teacher_label.py 生成；
本文件里的 silver_label() 仅用于本地打通数据/评测链路，不用于正式训练。
"""
from __future__ import annotations

import json
import re
from typing import Any, Dict, List, Optional, Tuple

# ---------------- 枚举 ----------------
REMIX_ROLES = [
    "intro", "verse", "pre_chorus", "chorus", "bridge",
    "ethereal", "instrumental", "outro",
]
TRANSITION_TYPES = [
    "phrase_crossfade", "build_into_chorus", "soft_fade", "drop_impact",
    "wash_to_ethereal", "ethereal_to_build", "groove_entry", "outro_tail",
]
FX_ALLOWED = [
    "snare_fill", "riser", "reverse_cymbal", "crash", "impact",
    "reverb_wash", "sidechain_pump", "lowpass_sweep", "vocal_breath",
    "warm_pad",
]

LIVE_KINDS = ["vocal", "instrument", "playback", "other"]
INSTRUMENT_SOURCES = ["mic_acoustic", "line_di", None]
CHANNEL_ROLES = ["lead", "co_lead", "backing", "instrument", "ambient", "unknown"]
MIX_PROFILES = [
    "balanced", "warm_intimate", "energetic", "gentle",
    "clean_instrument", "full_push", "playback_bed",
]
VOLUME_MODES = ["balanced", "push_full"]

TASK_REMIX = "remix_arrangement"
TASK_LIVE = "live_mix"

SYSTEM_PROMPT = """你是声澜 Studio 的演出编排与现场混音专项小模型，只输出一个合法 JSON 对象，不要 Markdown 或解释。
task="remix_arrangement"：根据 bpm/bars/energy_summary/lyric_lines/candidate_boundaries_sec 输出
{"task":"remix_arrangement","sections":[{"id":"s1","role":"intro|verse|pre_chorus|chorus|bridge|ethereal|instrumental|outro","start_sec":0.0,"end_sec":32.0,"emotion":"简短情绪","energy":0.42,"vocal_intensity":0.45,"confidence":0.86}],"transitions":[{"from_section":"s1","to_section":"s2","type":"phrase_crossfade|build_into_chorus|soft_fade|drop_impact|wash_to_ethereal|ethereal_to_build|groove_entry|outro_tail","intensity":0.7,"crossfade_ms":320,"fx":["snare_fill","riser"],"reason":"中文<=30字"}]}
rules：sections 按时间升序、覆盖全曲、边界贴近候选/小节；相邻段都要 transition；fx 仅取 snare_fill,riser,reverse_cymbal,crash,impact,reverb_wash,sidechain_pump,lowpass_sweep,vocal_breath,warm_pad。
task="live_mix"：根据 event/programs/channels 输出
{"task":"live_mix","event_plan":{"scene":"婚礼","mood":"温暖","energy_target":0.62,"energy_curve":[{"program_id":"p1","role":"opening","intensity":0.55,"reason":"先暖场"}]},"program_plans":[{"program_id":"p1","mix_profile":"warm_intimate|balanced|energetic|gentle|clean_instrument|full_push|playback_bed","volume_mode":"balanced|push_full","fader_target":0.86,"noise_reduction":0.12,"high_shelf_db":1.5,"presence_boost_db":2.0,"low_cut_hz":90,"reverb_send":0.18,"duck_amount_db":3.0,"reason":"中文"}],"channel_plans":[{"channel_id":"ch1","role":"lead|co_lead|backing|instrument|ambient|unknown","is_lead":true,"priority":0.95,"fader_target":0.88,"gain_trim_db":2.0,"noise_reduction":0.15,"high_shelf_db":1.5,"presence_boost_db":2.0,"low_cut_hz":80,"reason":"中文"}],"live_rules":{"lead_priority":true,"backing_offset_db":-4.5,"music_duck_db":-2.5,"smooth_attack_ms":180,"smooth_release_ms":320,"safety_limiter_ceiling_db":-0.5}}
rules：id 与输入一一对应；mic_acoustic 乐器 noise_reduction 0.20~0.65、presence_boost_db 1.0~4.5、high_shelf_db 1.0~5.0；line_di noise_reduction 0~0.2；push_to_top 必须 push_full 且 fader_target 0.90~1.0；gentle 用 balanced 且 fader<=0.82；保留 ui_role="lead"，多位主演可 lead/co_lead 且 is_lead=true，backing 低 3~6dB；无标记按 remarks/features 推荐，勿全标主唱。
"""


def compact_json(obj: Any) -> str:
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":"))


def build_messages(task: str, input_obj: Dict[str, Any]) -> List[Dict[str, str]]:
    payload = dict(input_obj)
    payload["task"] = task
    return [
        {"role": "system", "content": SYSTEM_PROMPT},
        {"role": "user", "content": compact_json(payload)},
    ]


def extract_json(text: str) -> Optional[Dict[str, Any]]:
    if not isinstance(text, str):
        return None
    s = text.strip()
    s = re.sub(r"^```(?:json)?\s*", "", s, flags=re.I)
    s = re.sub(r"\s*```$", "", s)
    try:
        obj = json.loads(s)
        return obj if isinstance(obj, dict) else None
    except Exception:
        pass
    start = s.find("{")
    end = s.rfind("}")
    if start < 0 or end <= start:
        return None
    try:
        obj = json.loads(s[start:end + 1])
        return obj if isinstance(obj, dict) else None
    except Exception:
        return None


# ---------------- 校验辅助 ----------------
def _is_num(v: Any) -> bool:
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def _num(errors: List[str], obj: Dict[str, Any], key: str, lo: float, hi: float, path: str) -> None:
    v = obj.get(key)
    if not _is_num(v):
        errors.append(f"{path}.{key}: 不是数字 ({v!r})")
    elif not (lo <= float(v) <= hi):
        errors.append(f"{path}.{key}={v} 超出范围 [{lo}, {hi}]")


def _str(errors: List[str], obj: Dict[str, Any], key: str, path: str, max_len: int = 80, allow_empty: bool = False) -> None:
    v = obj.get(key)
    if not isinstance(v, str):
        errors.append(f"{path}.{key}: 不是字符串")
    elif (not allow_empty and not v.strip()) or len(v) > max_len:
        errors.append(f"{path}.{key}: 长度非法 ({len(v)})")


def _bool(errors: List[str], obj: Dict[str, Any], key: str, path: str) -> None:
    if not isinstance(obj.get(key), bool):
        errors.append(f"{path}.{key}: 不是布尔值")


def _enum(errors: List[str], obj: Dict[str, Any], key: str, allowed: List[Any], path: str) -> None:
    if obj.get(key) not in allowed:
        errors.append(f"{path}.{key}={obj.get(key)!r} 不在允许集合中")


def validate_remix_label(label: Dict[str, Any], inp: Optional[Dict[str, Any]] = None) -> List[str]:
    errors: List[str] = []
    if not isinstance(label, dict):
        return ["label 不是 JSON 对象"]
    if label.get("task") != TASK_REMIX:
        errors.append(f"task 应为 {TASK_REMIX}")
    sections = label.get("sections")
    if not isinstance(sections, list) or not (1 <= len(sections) <= 24):
        errors.append("sections 必须是 1~24 项数组")
        sections = []
    seen_ids = set()
    prev_end = -1.0
    input_duration = None
    if isinstance(inp, dict):
        d = inp.get("duration_sec")
        if _is_num(d) and d > 0:
            input_duration = float(d)
    last_start = -1.0
    for i, sec in enumerate(sections):
        p = f"sections[{i}]"
        if not isinstance(sec, dict):
            errors.append(f"{p}: 不是对象")
            continue
        sid = sec.get("id")
        if not isinstance(sid, str) or not sid.strip() or sid in seen_ids:
            errors.append(f"{p}.id: 缺失或重复")
        else:
            seen_ids.add(sid)
        _enum(errors, sec, "role", REMIX_ROLES, p)
        _str(errors, sec, "emotion", p, 30)
        _num(errors, sec, "start_sec", 0.0, 36000.0, p)
        _num(errors, sec, "end_sec", 0.0, 36000.0, p)
        _num(errors, sec, "energy", 0.0, 1.0, p)
        _num(errors, sec, "vocal_intensity", 0.0, 1.0, p)
        _num(errors, sec, "confidence", 0.0, 1.0, p)
        st, en = sec.get("start_sec"), sec.get("end_sec")
        if _is_num(st) and _is_num(en):
            if en <= st + 0.2:
                errors.append(f"{p}: end_sec 必须大于 start_sec")
            if st + 0.01 < last_start:
                errors.append(f"{p}: sections 没有按 start_sec 升序排列")
            last_start = max(last_start, float(st))
            if prev_end > 0 and st + 0.5 < prev_end:
                errors.append(f"{p}: 与上一段重叠")
            prev_end = float(en)
            if input_duration is not None and en > input_duration + 2.0:
                errors.append(f"{p}.end_sec={en:.2f} 超过输入时长 {input_duration:.2f}")
    transitions = label.get("transitions")
    if not isinstance(transitions, list):
        errors.append("transitions 必须是数组")
        transitions = []
    if len(sections) >= 2 and len(transitions) < len(sections) - 1:
        errors.append("transitions 数量少于段落边界数（每个相邻边界至少一条）")
    for i, tr in enumerate(transitions):
        p = f"transitions[{i}]"
        if not isinstance(tr, dict):
            errors.append(f"{p}: 不是对象")
            continue
        if tr.get("from_section") not in seen_ids:
            errors.append(f"{p}.from_section 不存在")
        if tr.get("to_section") not in seen_ids:
            errors.append(f"{p}.to_section 不存在")
        if tr.get("from_section") == tr.get("to_section"):
            errors.append(f"{p}: from_section 与 to_section 相同")
        _enum(errors, tr, "type", TRANSITION_TYPES, p)
        _num(errors, tr, "intensity", 0.0, 1.0, p)
        _num(errors, tr, "crossfade_ms", 10.0, 1500.0, p)
        fx = tr.get("fx")
        if not isinstance(fx, list) or any(x not in FX_ALLOWED for x in fx):
            errors.append(f"{p}.fx 含非法效果器或不是数组")
        _str(errors, tr, "reason", p, 60)
    return errors


def validate_live_label(label: Dict[str, Any], inp: Optional[Dict[str, Any]] = None) -> List[str]:
    errors: List[str] = []
    if not isinstance(label, dict):
        return ["label 不是 JSON 对象"]
    if label.get("task") != TASK_LIVE:
        errors.append(f"task 应为 {TASK_LIVE}")

    programs_in: List[Dict[str, Any]] = []
    channels_in: List[Dict[str, Any]] = []
    if isinstance(inp, dict):
        if isinstance(inp.get("programs"), list):
            programs_in = [p for p in inp["programs"] if isinstance(p, dict)]
        if isinstance(inp.get("channels"), list):
            channels_in = [c for c in inp["channels"] if isinstance(c, dict)]
    program_ids_in = [str(p.get("id")) for p in programs_in]
    channel_ids_in = [str(c.get("id")) for c in channels_in]

    ep = label.get("event_plan")
    if not isinstance(ep, dict):
        errors.append("event_plan 必须是对象")
        ep = {}
    else:
        _str(errors, ep, "scene", "event_plan", 40)
        _str(errors, ep, "mood", "event_plan", 40)
        _num(errors, ep, "energy_target", 0.0, 1.0, "event_plan")
        curve = ep.get("energy_curve")
        if not isinstance(curve, list):
            errors.append("event_plan.energy_curve 必须是数组")
            curve = []
        curve_ids = []
        for i, item in enumerate(curve):
            p = f"event_plan.energy_curve[{i}]"
            if not isinstance(item, dict):
                errors.append(f"{p}: 不是对象")
                continue
            pid = item.get("program_id")
            curve_ids.append(pid)
            if programs_in and pid not in program_ids_in:
                errors.append(f"{p}.program_id={pid!r} 不在输入节目单中")
            _str(errors, item, "role", p, 30)
            _num(errors, item, "intensity", 0.0, 1.0, p)
            _str(errors, item, "reason", p, 60)
        if programs_in and len(curve_ids) != len(program_ids_in):
            errors.append(f"energy_curve 应覆盖全部 {len(program_ids_in)} 个节目，实际 {len(curve_ids)}")

    pplans = label.get("program_plans")
    if not isinstance(pplans, list):
        errors.append("program_plans 必须是数组")
        pplans = []
    pplan_by_id = {}
    for i, plan in enumerate(pplans):
        p = f"program_plans[{i}]"
        if not isinstance(plan, dict):
            errors.append(f"{p}: 不是对象")
            continue
        pid = plan.get("program_id")
        if pid in pplan_by_id:
            errors.append(f"{p}.program_id={pid!r} 重复")
        pplan_by_id[pid] = plan
        if programs_in and pid not in program_ids_in:
            errors.append(f"{p}.program_id={pid!r} 不在输入节目单中")
        _enum(errors, plan, "mix_profile", MIX_PROFILES, p)
        _enum(errors, plan, "volume_mode", VOLUME_MODES, p)
        _num(errors, plan, "fader_target", 0.0, 1.0, p)
        _num(errors, plan, "noise_reduction", 0.0, 1.0, p)
        _num(errors, plan, "high_shelf_db", -6.0, 9.0, p)
        _num(errors, plan, "presence_boost_db", 0.0, 9.0, p)
        _num(errors, plan, "low_cut_hz", 30.0, 300.0, p)
        _num(errors, plan, "reverb_send", 0.0, 0.6, p)
        _num(errors, plan, "duck_amount_db", 0.0, 6.0, p)
        _str(errors, plan, "reason", p, 60)
        if plan.get("volume_mode") == "push_full":
            if _is_num(plan.get("fader_target")) and float(plan["fader_target"]) < 0.88:
                errors.append(f"{p}: push_full 时 fader_target 应 >= 0.88（推子接近/推到顶）")
    if programs_in:
        for pid in program_ids_in:
            if pid not in pplan_by_id:
                errors.append(f"program_plans 缺少节目 {pid}")
        for pin in programs_in:
            pid = str(pin.get("id"))
            plan = pplan_by_id.get(pid)
            if not isinstance(plan, dict):
                continue
            if pin.get("kind") == "instrument" and pin.get("instrument_source") == "mic_acoustic":
                if _is_num(plan.get("noise_reduction")) and float(plan["noise_reduction"]) < 0.15:
                    errors.append(f"节目 {pid}: mic_acoustic 乐器 noise_reduction 建议 >=0.15（消杂音）")
                if _is_num(plan.get("presence_boost_db")) and float(plan["presence_boost_db"]) < 0.5:
                    errors.append(f"节目 {pid}: mic_acoustic 乐器 presence_boost_db 建议 >=0.5（提亮）")
            if pin.get("kind") == "instrument" and pin.get("instrument_source") == "line_di":
                if _is_num(plan.get("noise_reduction")) and float(plan["noise_reduction"]) > 0.25:
                    errors.append(f"节目 {pid}: line_di 直插乐器 noise_reduction 不应过高")
            if pin.get("volume_preference") == "push_to_top":
                if plan.get("volume_mode") != "push_full" or (plan.get("fader_target", 0) < 0.88):
                    errors.append(f"节目 {pid}: 用户要求推到顶，应输出 push_full 且 fader_target>=0.88")

    cplans = label.get("channel_plans")
    if not isinstance(cplans, list):
        errors.append("channel_plans 必须是数组")
        cplans = []
    cplan_by_id = {}
    for i, plan in enumerate(cplans):
        p = f"channel_plans[{i}]"
        if not isinstance(plan, dict):
            errors.append(f"{p}: 不是对象")
            continue
        cid = plan.get("channel_id")
        if cid in cplan_by_id:
            errors.append(f"{p}.channel_id={cid!r} 重复")
        cplan_by_id[cid] = plan
        if channels_in and cid not in channel_ids_in:
            errors.append(f"{p}.channel_id={cid!r} 不在输入通道列表中")
        _enum(errors, plan, "role", CHANNEL_ROLES, p)
        _bool(errors, plan, "is_lead", p)
        _num(errors, plan, "priority", 0.0, 1.0, p)
        _num(errors, plan, "fader_target", 0.0, 1.0, p)
        _num(errors, plan, "gain_trim_db", -12.0, 9.0, p)
        _num(errors, plan, "noise_reduction", 0.0, 1.0, p)
        _num(errors, plan, "high_shelf_db", -6.0, 9.0, p)
        _num(errors, plan, "presence_boost_db", 0.0, 9.0, p)
        _num(errors, plan, "low_cut_hz", 30.0, 300.0, p)
        _str(errors, plan, "reason", p, 60)
        if plan.get("role") in ("lead", "co_lead") and plan.get("is_lead") is not True:
            errors.append(f"{p}: role={plan.get('role')} 时 is_lead 应为 true")
    if channels_in:
        for cid in channel_ids_in:
            if cid not in cplan_by_id:
                errors.append(f"channel_plans 缺少通道 {cid}")
    for cin in channels_in:
        cid = str(cin.get("id"))
        plan = cplan_by_id.get(cid)
        if isinstance(plan, dict) and cin.get("ui_role") == "lead" and plan.get("is_lead") is not True:
            errors.append(f"通道 {cid}: 用户已标记为主演，is_lead 必须为 true")

    rules = label.get("live_rules")
    if not isinstance(rules, dict):
        errors.append("live_rules 必须是对象")
    else:
        _bool(errors, rules, "lead_priority", "live_rules")
        _num(errors, rules, "backing_offset_db", -12.0, 0.0, "live_rules")
        _num(errors, rules, "music_duck_db", -12.0, 0.0, "live_rules")
        _num(errors, rules, "smooth_attack_ms", 20.0, 1000.0, "live_rules")
        _num(errors, rules, "smooth_release_ms", 50.0, 2000.0, "live_rules")
        _num(errors, rules, "safety_limiter_ceiling_db", -3.0, 0.0, "live_rules")
    return errors


def validate_label(task: str, label: Dict[str, Any], inp: Optional[Dict[str, Any]] = None) -> List[str]:
    if task == TASK_REMIX:
        return validate_remix_label(label, inp)
    if task == TASK_LIVE:
        return validate_live_label(label, inp)
    return [f"未知 task: {task!r}"]


def validate_input_record(rec: Dict[str, Any]) -> List[str]:
    errors: List[str] = []
    if not isinstance(rec, dict):
        return ["记录不是 JSON 对象"]
    if not isinstance(rec.get("id"), str) or not rec["id"].strip():
        errors.append("缺少字符串 id")
    task = rec.get("task")
    if task not in (TASK_REMIX, TASK_LIVE):
        errors.append(f"未知 task: {task!r}")
    inp = rec.get("input")
    if not isinstance(inp, dict):
        errors.append("缺少 input 对象")
        return errors
    if task == TASK_REMIX:
        for key in ("bpm", "bars", "duration_sec"):
            if not _is_num(inp.get(key)):
                errors.append(f"input.{key} 缺失或不是数字")
        if not isinstance(inp.get("lyric_lines"), list):
            errors.append("input.lyric_lines 必须是数组")
        if not isinstance(inp.get("energy_summary"), list):
            errors.append("input.energy_summary 必须是数组")
    elif task == TASK_LIVE:
        if not isinstance(inp.get("event"), dict):
            errors.append("input.event 必须是对象")
        if not isinstance(inp.get("programs"), list) or not inp["programs"]:
            errors.append("input.programs 必须是非空数组")
        if not isinstance(inp.get("channels"), list):
            errors.append("input.channels 必须是数组")
        for i, p in enumerate(inp.get("programs") or []):
            if not isinstance(p, dict):
                errors.append(f"input.programs[{i}] 不是对象")
                continue
            if p.get("kind") not in LIVE_KINDS:
                errors.append(f"input.programs[{i}].kind={p.get('kind')!r} 非法")
            if p.get("kind") == "instrument" and p.get("instrument_source") not in INSTRUMENT_SOURCES[:2]:
                errors.append(f"input.programs[{i}].instrument_source 非法")
        for i, c in enumerate(inp.get("channels") or []):
            if not isinstance(c, dict) or not c.get("id"):
                errors.append(f"input.channels[{i}] 缺少 id")
    return errors


# ---------------- smoke 银标（仅本地链路用） ----------------
def silver_label(rec: Dict[str, Any]) -> Dict[str, Any]:
    """用确定性启发式生成合法标签，只用于本地 smoke test / mock 老师。"""
    task = rec.get("task")
    inp = rec.get("input") or {}
    if task == TASK_REMIX:
        return _silver_remix(inp)
    if task == TASK_LIVE:
        return _silver_live(inp)
    raise ValueError(f"unknown task {task}")


def _silver_remix(inp: Dict[str, Any]) -> Dict[str, Any]:
    duration = float(inp.get("duration_sec") or 180.0)
    bar_sec = float(inp.get("bar_duration_sec") or (4 * 60.0 / max(40.0, float(inp.get("bpm") or 120.0))))
    lyric_lines = inp.get("lyric_lines") or []
    energy = inp.get("energy_summary") or []
    # 从能量摘要找高峰，按 8 小节段落粗切
    seg_len = max(4, int(inp.get("bars") or 64) // 8 or 8)
    seg_sec = max(bar_sec * 4, seg_len * bar_sec)
    n = max(2, min(6, int(round(duration / seg_sec))))
    sections = []
    has_vocals = bool(lyric_lines)
    for i in range(n):
        st = round(i * duration / n, 2)
        en = round(duration if i == n - 1 else (i + 1) * duration / n, 2)
        frac = (st + en) / 2.0 / max(1.0, duration)
        avg_energy = 0.55
        if energy:
            vals = [float(e.get("energy", 0.5)) for e in energy if isinstance(e, dict)]
            if vals:
                avg_energy = sum(vals) / len(vals)
        if not has_vocals:
            role = "intro" if i == 0 else ("outro" if i == n - 1 else "instrumental")
            emotion = "器乐推进"
        elif i == 0:
            role, emotion = "intro", "安静铺垫"
        elif i == n - 1:
            role, emotion = "outro", "收束回落"
        elif 0.45 <= frac <= 0.85 and avg_energy >= 0.5:
            role, emotion = "chorus", "明亮爆发"
        elif i == n // 2:
            role, emotion = "bridge", "转折蓄力"
        else:
            role, emotion = "verse", "克制叙述"
        sections.append({
            "id": f"s{i + 1}", "role": role,
            "start_sec": st, "end_sec": en, "emotion": emotion,
            "energy": round(min(1.0, max(0.1, avg_energy + (0.12 if role == "chorus" else 0.0))), 2),
            "vocal_intensity": round(0.75 if role == "chorus" else (0.35 if has_vocals else 0.0), 2),
            "confidence": 0.7,
        })
    transitions = []
    for i in range(len(sections) - 1):
        a, b = sections[i], sections[i + 1]
        if b["role"] == "chorus":
            t, fx = "build_into_chorus", ["snare_fill", "riser", "reverse_cymbal"]
        elif a["role"] == "chorus" and b["role"] in ("ethereal", "outro"):
            t, fx = "outro_tail" if b["role"] == "outro" else "wash_to_ethereal", ["reverb_wash", "lowpass_sweep"]
        elif b["role"] == "ethereal":
            t, fx = "wash_to_ethereal", ["reverb_wash"]
        else:
            t, fx = "phrase_crossfade", ["vocal_breath"]
        transitions.append({
            "from_section": a["id"], "to_section": b["id"], "type": t,
            "intensity": 0.75 if t == "build_into_chorus" else 0.5,
            "crossfade_ms": 320 if t in ("build_into_chorus", "wash_to_ethereal") else 220,
            "fx": fx, "reason": "依据能量与段落衔接",
        })
    return {"task": TASK_REMIX, "sections": sections, "transitions": transitions}


def _silver_live(inp: Dict[str, Any]) -> Dict[str, Any]:
    event = inp.get("event") or {}
    scene = str(event.get("scene") or "演出")
    atmosphere = str(event.get("desired_atmosphere") or "均衡")
    programs = [p for p in (inp.get("programs") or []) if isinstance(p, dict)]
    channels = [c for c in (inp.get("channels") or []) if isinstance(c, dict)]
    # 场景能量目标
    scene_energy = 0.6
    for key, val in (("婚礼", 0.58), ("清吧", 0.45), ("Livehouse", 0.82), ("派对", 0.86),
                     ("开业", 0.72), ("排练", 0.55), ("正式演出", 0.68)):
        if key in scene:
            scene_energy = val
            break
    if "炸" in atmosphere or "热烈" in atmosphere or "嗨" in atmosphere:
        scene_energy = min(1.0, scene_energy + 0.14)
    if "温柔" in atmosphere or "安静" in atmosphere or "轻柔" in atmosphere:
        scene_energy = max(0.25, scene_energy - 0.14)

    n = max(1, len(programs))
    energy_curve, program_plans = [], []
    for i, p in enumerate(programs):
        pid = str(p.get("id"))
        kind = p.get("kind", "vocal")
        src = p.get("instrument_source")
        pref = p.get("volume_preference", "ai_balance")
        # 开头略收、后段略推
        arc = 0.5 + 0.15 * (i / max(1, n - 1)) if n > 1 else 0.55
        intensity = round(min(1.0, max(0.2, 0.55 * scene_energy + 0.45 * arc)), 2)
        role = "opening" if i == 0 else ("finale" if i == n - 1 and n > 2 else "middle")
        energy_curve.append({
            "program_id": pid, "role": role, "intensity": intensity,
            "reason": "开场先暖场" if i == 0 else ("后段推高气氛" if i > n // 2 else "承接现场能量"),
        })
        if kind == "instrument" and src == "mic_acoustic":
            nr, hs, pb, lc = 0.45, 3.0, 2.5, 90.0
            profile = "clean_instrument"
        elif kind == "instrument" and src == "line_di":
            nr, hs, pb, lc = 0.08, 1.0, 1.0, 60.0
            profile = "clean_instrument"
        elif kind == "playback":
            nr, hs, pb, lc = 0.0, 0.0, 0.0, 30.0
            profile = "playback_bed"
        elif kind == "vocal":
            nr, hs, pb, lc = 0.18, 1.5, 2.0, 90.0
            profile = "warm_intimate" if scene_energy < 0.55 else "energetic"
        else:
            nr, hs, pb, lc = 0.1, 1.0, 1.0, 80.0
            profile = "balanced"

        volume_mode, fader = "balanced", 0.84
        if pref == "push_to_top":
            volume_mode, fader, profile = "push_full", 0.96, "full_push"
        elif pref == "gentle":
            volume_mode, fader = "balanced", 0.76
        if kind == "playback" and pref != "push_to_top":
            fader = 0.72
        program_plans.append({
            "program_id": pid, "mix_profile": profile, "volume_mode": volume_mode,
            "fader_target": fader, "noise_reduction": nr if kind != "playback" else 0.0,
            "high_shelf_db": hs, "presence_boost_db": pb, "low_cut_hz": lc,
            "reverb_send": 0.16 if scene_energy < 0.65 else 0.10,
            "duck_amount_db": 3.0 if kind == "vocal" else 1.5,
            "reason": "按节目形式与场景气氛设定" if pref != "push_to_top" else "用户要求推到顶，放开推子并由限幅器保护",
        })

    # 通道主次建议
    def _is_lead(c: Dict[str, Any]) -> bool:
        ui = c.get("ui_role")
        if ui == "lead":
            return True
        remark = str(c.get("remark") or "")
        return ("主演" in remark) or ("主唱" in remark)

    scored = []
    for c in channels:
        feat = c.get("features") or {}
        va = float(feat.get("vocal_activity", 0.0) or 0.0)
        rms = float(feat.get("rms_db", -40.0) or -40.0)
        scored.append((c, va + max(0.0, (rms + 50.0) / 50.0) * 0.4))
    explicit_leads = [c for c in channels if _is_lead(c)]
    auto_lead = None
    if not explicit_leads and scored:
        auto_lead = max(scored, key=lambda x: x[1])[0].get("id")
    channel_plans = []
    for c, score in scored:
        cid = str(c.get("id"))
        remark = str(c.get("remark") or "")
        ui = c.get("ui_role")
        role, is_lead = "unknown", False
        if ui == "lead" or _is_lead(c) or (not explicit_leads and cid == auto_lead):
            role, is_lead = ("co_lead" if explicit_leads and cid != str(explicit_leads[0].get("id")) else "lead"), True
        elif "伴唱" in remark or "和声" in remark or ui == "backing":
            role = "backing"
        elif "吉他" in remark or "乐器" in remark or ui == "instrument":
            role = "instrument"
        elif "环境" in remark or ui == "ambient":
            role = "ambient"
        if is_lead:
            prio, fader, gain, nr, hs, pb = 0.95, 0.88, 2.0, 0.12, 1.5, 2.0
            reason = "主唱优先，保证歌词清晰"
        elif role == "backing":
            prio, fader, gain, nr, hs, pb = 0.45, 0.72, -2.5, 0.15, 0.5, 1.0
            reason = "伴唱自动避让主唱"
        else:
            prio, fader, gain, nr, hs, pb = 0.55, 0.78, 0.0, 0.1, 1.0, 1.0
            reason = "保持通道清晰，不抢主唱"
        channel_plans.append({
            "channel_id": cid, "role": role, "is_lead": is_lead,
            "priority": prio, "fader_target": fader, "gain_trim_db": gain,
            "noise_reduction": nr, "high_shelf_db": hs, "presence_boost_db": pb,
            "low_cut_hz": 80.0, "reason": reason,
        })
    return {
        "task": TASK_LIVE,
        "event_plan": {
            "scene": scene, "mood": atmosphere, "energy_target": round(scene_energy, 2),
            "energy_curve": energy_curve,
        },
        "program_plans": program_plans,
        "channel_plans": channel_plans,
        "live_rules": {
            "lead_priority": True,
            "backing_offset_db": -4.5,
            "music_duck_db": -2.5,
            "smooth_attack_ms": 180,
            "smooth_release_ms": 320,
            "safety_limiter_ceiling_db": -0.5,
        },
    }