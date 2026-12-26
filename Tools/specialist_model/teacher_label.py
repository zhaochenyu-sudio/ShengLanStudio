#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""用老师模型批量标注专项训练/评测集（运行在 GPU 服务器的 OpenAI 兼容服务上）。

推荐老师：Qwen2.5-14B-Instruct-AWQ（vLLM / llama-server 均可）。
本地无 GPU 时可用 --mock 走 smoke 银标，仅用于验证数据链路。

示例（GPU 服务器）:
  python teacher_label.py \
    --endpoint http://127.0.0.1:8000/v1/chat/completions \
    --model Qwen/Qwen2.5-14B-Instruct-AWQ \
    --inputs automation/specialist_model/inputs.jsonl \
    --out automation/specialist_model/labeled_teacher.jsonl \
    --workers 8
"""
from __future__ import annotations

import argparse
import concurrent.futures as cf
import json
import os
import time
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import spec_common as sc


def _post_chat(endpoint: str, api_key: str, model: str, messages: List[Dict[str, str]],
               timeout: float, max_tokens: int, temperature: float) -> str:
    body = {
        "model": model,
        "messages": messages,
        "temperature": temperature,
        "max_tokens": max_tokens,
        "stream": False,
    }
    data = json.dumps(body, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(endpoint, data=data, method="POST", headers={
        "Content-Type": "application/json",
        "Authorization": f"Bearer {api_key or 'sk-local'}",
    })
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        obj = json.loads(resp.read().decode("utf-8"))
    choices = obj.get("choices") or []
    if not choices:
        raise RuntimeError(f"响应无 choices: {str(obj)[:300]}")
    msg = choices[0].get("message") or {}
    content = msg.get("content") or ""
    if isinstance(content, list):
        content = "".join(str(x.get("text", "")) for x in content if isinstance(x, dict))
    return str(content)


def label_one(rec: Dict[str, Any], args: argparse.Namespace) -> Tuple[Dict[str, Any], Optional[Dict[str, Any]], Optional[str]]:
    if args.mock:
        label = sc.silver_label(rec)
        errs = sc.validate_label(rec["task"], label, rec["input"])
        out = {
            "id": rec["id"], "task": rec["task"], "input": rec["input"],
            "label": label, "label_source": "silver_mock",
        }
        return out, label, ("; ".join(errs) if errs else None)

    base_msgs = sc.build_messages(rec["task"], rec["input"])
    last_err: Optional[str] = None
    for attempt in range(args.max_retries + 1):
        msgs = list(base_msgs)
        if attempt > 0 and last_err:
            msgs.append({"role": "user", "content": "上一次输出未通过程序校验：" + last_err[:400] +
                         "。请只输出修正后的合法 JSON 对象，不要解释。"})
        try:
            text = _post_chat(args.endpoint, args.api_key, args.model, msgs,
                              args.timeout, args.max_tokens, 0.05 if attempt else 0.15)
            label = sc.extract_json(text)
            if label is None:
                last_err = "无法解析 JSON"
                continue
            errs = sc.validate_label(rec["task"], label, rec["input"])
            if errs:
                last_err = "; ".join(errs[:6])
                continue
            out = {
                "id": rec["id"], "task": rec["task"], "input": rec["input"],
                "label": label, "label_source": "teacher",
            }
            return out, label, None
        except (urllib.error.URLError, TimeoutError, OSError, RuntimeError, json.JSONDecodeError) as e:
            last_err = f"{type(e).__name__}: {str(e)[:180]}"
            time.sleep(min(4.0, 0.8 * (attempt + 1)))
    return {
        "id": rec["id"], "task": rec["task"], "input": rec["input"],
        "error": last_err or "unknown", "label_source": "teacher_failed",
    }, None, last_err or "unknown"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--inputs", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--endpoint", default="http://127.0.0.1:8000/v1/chat/completions")
    ap.add_argument("--api-key", default=os.environ.get("OPENAI_API_KEY", "sk-local"))
    ap.add_argument("--model", default="Qwen/Qwen2.5-14B-Instruct-AWQ")
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--max-retries", type=int, default=2)
    ap.add_argument("--timeout", type=float, default=90.0)
    ap.add_argument("--max-tokens", type=int, default=900)
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--mock", action="store_true", help="本地 smoke：不请求服务，用银标代打")
    args = ap.parse_args()

    in_path, out_path = Path(args.inputs), Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    records: List[Dict[str, Any]] = []
    with in_path.open("r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                records.append(json.loads(line))
    if args.limit > 0:
        records = records[:args.limit]

    done_ids = set()
    if out_path.is_file():
        with out_path.open("r", encoding="utf-8") as f:
            for line in f:
                try:
                    obj = json.loads(line)
                    if "label" in obj and obj.get("id"):
                        done_ids.add(obj["id"])
                except Exception:
                    pass
    todo = [r for r in records if r.get("id") not in done_ids]
    print(f"records={len(records)} already_done={len(done_ids)} todo={len(todo)} mock={args.mock}")
    if not todo:
        return 0

    fail_path = out_path.with_suffix(".failed.jsonl")
    ok = failed = 0
    t0 = time.time()
    with out_path.open("a", encoding="utf-8") as fout, (fail_path.open("w", encoding="utf-8") if fail_path.exists() else fail_path.open("w", encoding="utf-8")) as ffail:
        with cf.ThreadPoolExecutor(max_workers=max(1, args.workers)) as pool:
            futs = {pool.submit(label_one, rec, args): rec for rec in todo}
            for i, fut in enumerate(cf.as_completed(futs), 1):
                rec = futs[fut]
                try:
                    out, label, err = fut.result()
                except Exception as e:
                    out = {"id": rec.get("id"), "task": rec.get("task"), "error": f"worker: {e}"}
                    label, err = None, str(e)
                if label is not None and err is None:
                    fout.write(json.dumps(out, ensure_ascii=False) + "\n")
                    fout.flush()
                    ok += 1
                else:
                    out["error"] = err or "invalid"
                    ffail.write(json.dumps(out, ensure_ascii=False) + "\n")
                    ffail.flush()
                    failed += 1
                if i % 20 == 0 or i == len(todo):
                    print(f"progress {i}/{len(todo)} ok={ok} failed={failed} elapsed={time.time() - t0:.1f}s")
    print(f"done ok={ok} failed={failed} out={out_path} failed_log={fail_path if failed else '-'}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())