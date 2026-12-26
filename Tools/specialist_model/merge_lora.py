#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Merge a PEFT LoRA adapter into the base Qwen2.5 model for GGUF export."""
from __future__ import annotations

import argparse
import json
import shutil
import time
from pathlib import Path

import torch


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", required=True)
    ap.add_argument("--adapter", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--dtype", default="bfloat16", choices=["bfloat16", "float16", "float32"])
    args = ap.parse_args()

    from transformers import AutoModelForCausalLM, AutoTokenizer
    from peft import PeftModel

    t0 = time.time()
    dtype = {"bfloat16": torch.bfloat16, "float16": torch.float16, "float32": torch.float32}[args.dtype]
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    tok = AutoTokenizer.from_pretrained(args.base, trust_remote_code=True)
    tok.save_pretrained(out)
    for fn in ("generation_config.json",):
        src = Path(args.base) / fn
        if src.is_file():
            shutil.copy2(src, out / fn)

    print("loading base on CPU ...", flush=True)
    load_kwargs = dict(trust_remote_code=True, low_cpu_mem_usage=True)
    try:
        model = AutoModelForCausalLM.from_pretrained(args.base, dtype=dtype, **load_kwargs)
    except TypeError:
        model = AutoModelForCausalLM.from_pretrained(args.base, torch_dtype=dtype, **load_kwargs)
    print("loading adapter ...", flush=True)
    model = PeftModel.from_pretrained(model, args.adapter, is_trainable=False)
    print("merging ...", flush=True)
    merged = model.merge_and_unload()
    merged.eval()
    print("saving ...", flush=True)
    merged.save_pretrained(out, safe_serialization=True)
    report = {
        "base": args.base, "adapter": args.adapter, "out": str(out),
        "dtype": args.dtype, "elapsed_sec": round(time.time() - t0, 1),
        "files": sorted(p.name for p in out.iterdir()),
    }
    (out / "merge_report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())