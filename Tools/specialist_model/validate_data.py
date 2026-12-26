#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""校验专项模型 JSONL 数据：输入记录或带标签训练/评测集。

用法:
  python validate_data.py --file inputs.jsonl
  python validate_data.py --file labeled.jsonl --require-label
"""
from __future__ import annotations

import argparse
import json
from collections import Counter
from pathlib import Path
from typing import Any, Dict, List

import spec_common as sc


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--file", required=True)
    ap.add_argument("--require-label", action="store_true")
    ap.add_argument("--max-errors", type=int, default=30)
    args = ap.parse_args()

    path = Path(args.file)
    if not path.is_file():
        print(f"[ERROR] 文件不存在: {path}")
        return 2
    total = 0
    valid = 0
    errors_shown = 0
    err_count = 0
    task_counts = Counter()
    source_counts = Counter()
    ids = set()
    with path.open("r", encoding="utf-8") as f:
        for ln, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            total += 1
            try:
                rec = json.loads(line)
            except Exception as e:
                err_count += 1
                if errors_shown < args.max_errors:
                    print(f"[ERROR] line {ln}: JSON 解析失败: {e}")
                    errors_shown += 1
                continue
            errs: List[str] = []
            if not isinstance(rec, dict):
                errs.append("记录不是 JSON 对象")
            else:
                if rec.get("id") in ids:
                    errs.append(f"重复 id: {rec.get('id')}")
                ids.add(rec.get("id"))
                task = rec.get("task")
                task_counts[str(task)] += 1
                if "input" in rec and "label" in rec:
                    # labeled record
                    base = {"id": rec.get("id"), "task": task, "input": rec.get("input")}
                    errs.extend(sc.validate_input_record(base))
                    errs.extend(sc.validate_label(str(task), rec.get("label"), rec.get("input")))
                    source_counts[str(rec.get("label_source", "unknown"))] += 1
                else:
                    errs.extend(sc.validate_input_record(rec))
                    if args.require_label:
                        errs.append("缺少 label")
            if errs:
                err_count += 1
                if errors_shown < args.max_errors:
                    print(f"[ERROR] {rec.get('id', 'line ' + str(ln))}: " + " | ".join(errs[:8]))
                    errors_shown += 1
            else:
                valid += 1
    print(f"file: {path}")
    print(f"total={total} valid={valid} invalid={err_count}")
    print(f"tasks={dict(task_counts)}")
    if source_counts:
        print(f"label_source={dict(source_counts)}")
    if err_count > args.max_errors:
        print(f"... 还有 {err_count - args.max_errors} 条错误未显示")
    return 0 if err_count == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())