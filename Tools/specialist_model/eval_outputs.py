#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Compare specialist model generations against silver reference labels."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
from typing import Any, Dict, List

import spec_common as sc


def load_jsonl(p: Path) -> List[Dict[str, Any]]:
    out = []
    if not p.is_file():
        return out
    for line in p.open("r", encoding="utf-8"):
        line = line.strip()
        if line:
            out.append(json.loads(line))
    return out


def role_seq(label: Dict[str, Any]) -> List[str]:
    return [str(s.get("role")) for s in (label.get("sections") or []) if isinstance(s, dict)]


def trans_seq(label: Dict[str, Any]) -> List[str]:
    return [str(t.get("type")) for t in (label.get("transitions") or []) if isinstance(t, dict)]


def seq_agree(a: List[str], b: List[str]) -> float:
    if not a and not b:
        return 1.0
    if not a or not b:
        return 0.0
    n = min(len(a), len(b))
    return sum(1 for i in range(n) if a[i] == b[i]) / max(len(a), len(b))


def evaluate(inputs: List[Dict[str, Any]], preds: List[Dict[str, Any]], refs: List[Dict[str, Any]]) -> Dict[str, Any]:
    pred_by_id = {p["id"]: p for p in preds if isinstance(p.get("label"), dict)}
    ref_by_id = {r["id"]: r for r in refs if isinstance(r.get("label"), dict)}
    res: Dict[str, Any] = {
        "total": len(inputs),
        "valid_generated": len([i for i in inputs if i["id"] in pred_by_id]),
        "per_task": {},
    }
    for task in (sc.TASK_REMIX, sc.TASK_LIVE):
        ids = [i["id"] for i in inputs if i["task"] == task]
        got = [pred_by_id[i] for i in ids if i in pred_by_id]
        info: Dict[str, Any] = {
            "total": len(ids),
            "valid": len(got),
            "valid_rate": round(len(got) / max(1, len(ids)), 4),
        }
        if task == sc.TASK_REMIX:
            role_scores, trans_scores, boundary_errs, emo = [], [], [], []
            for p in got:
                if p["id"] not in ref_by_id:
                    continue
                a, b = p["label"], ref_by_id[p["id"]]["label"]
                role_scores.append(seq_agree(role_seq(a), role_seq(b)))
                trans_scores.append(seq_agree(trans_seq(a), trans_seq(b)))
                for sa, sb in zip(a.get("sections") or [], b.get("sections") or []):
                    if isinstance(sa, dict) and isinstance(sb, dict):
                        boundary_errs.append(abs(float(sa.get("start_sec", 0)) - float(sb.get("start_sec", 0))))
                        emo.append(1.0 if str(sa.get("emotion", "")) == str(sb.get("emotion", "")) else 0.0)
            info["role_match"] = round(sum(role_scores) / max(1, len(role_scores)), 4)
            info["transition_match"] = round(sum(trans_scores) / max(1, len(trans_scores)), 4)
            info["boundary_mae_sec"] = round(sum(boundary_errs) / max(1, len(boundary_errs)), 2)
            info["emotion_match"] = round(sum(emo) / max(1, len(emo)), 4)
        else:
            lead_exact, push_ok, push_n, mic_ok, mic_n, energy_err = [], 0, 0, 0, 0, []
            for p in got:
                if p["id"] not in ref_by_id:
                    continue
                a, b = p["label"], ref_by_id[p["id"]]["label"]
                lead_a = {c.get("channel_id") for c in (a.get("channel_plans") or []) if c.get("is_lead")}
                lead_b = {c.get("channel_id") for c in (b.get("channel_plans") or []) if c.get("is_lead")}
                lead_exact.append(1.0 if lead_a == lead_b else 0.0)
                try:
                    energy_err.append(abs(float((a.get("event_plan") or {}).get("energy_target", 0)) -
                                          float((b.get("event_plan") or {}).get("energy_target", 0))))
                except Exception:
                    energy_err.append(1.0)
                inp = p["input"]
                plans = {pp.get("program_id"): pp for pp in (a.get("program_plans") or []) if isinstance(pp, dict)}
                for pin in inp.get("programs") or []:
                    pid = pin.get("id")
                    plan = plans.get(pid)
                    if not isinstance(plan, dict):
                        continue
                    if pin.get("volume_preference") == "push_to_top":
                        push_n += 1
                        if plan.get("volume_mode") == "push_full" and float(plan.get("fader_target", 0)) >= 0.88:
                            push_ok += 1
                    if pin.get("kind") == "instrument" and pin.get("instrument_source") == "mic_acoustic":
                        mic_n += 1
                        if (float(plan.get("noise_reduction", 0)) >= 0.20 and
                                float(plan.get("presence_boost_db", 0)) >= 1.0 and
                                float(plan.get("high_shelf_db", 0)) >= 1.0):
                            mic_ok += 1
            info["lead_exact_match"] = round(sum(lead_exact) / max(1, len(lead_exact)), 4)
            info["push_to_top_compliance"] = round(push_ok / max(1, push_n), 4)
            info["mic_acoustic_compliance"] = round(mic_ok / max(1, mic_n), 4)
            info["energy_target_mae"] = round(sum(energy_err) / max(1, len(energy_err)), 4)
        res["per_task"][task] = info
    return res


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--inputs", required=True)
    ap.add_argument("--predictions", required=True)
    ap.add_argument("--reference", required=True)
    ap.add_argument("--report", default="")
    args = ap.parse_args()
    inputs = load_jsonl(Path(args.inputs))
    preds = load_jsonl(Path(args.predictions))
    refs = load_jsonl(Path(args.reference))
    # Validate generated labels again and filter only structurally valid ones.
    by_input = {x["id"]: x for x in inputs}
    valid_preds = []
    for p in preds:
        inp = by_input.get(p.get("id"))
        if not inp or not isinstance(p.get("label"), dict):
            continue
        errs = sc.validate_label(inp["task"], p["label"], inp["input"])
        if not errs:
            valid_preds.append(p)
    res = evaluate(inputs, valid_preds, refs)
    res["raw_predictions"] = len(preds)
    print(json.dumps(res, ensure_ascii=False, indent=2))
    if args.report:
        Path(args.report).write_text(json.dumps(res, ensure_ascii=False, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())