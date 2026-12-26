#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""摩尔 MTT S4000（MUSA）兼容性试点脚本。

只做“会不会卡住”的最小验证，不下载不必要的大模型：
  1) torch_musa / 设备 / 基础张量算子 / bf16、fp16 支持
  2) transformers 加载 Qwen2.5-1.5B-Instruct、短前向与生成耗时
  3) peft LoRA 跑通一次 forward + backward + optimizer.step()

用法（在 MUSA 机器上）:
  python smoke_test.py --model Qwen/Qwen2.5-1.5B-Instruct --out musa_pilot_report.json
  python smoke_test.py --skip-model          # 只验 torch_musa
"""
from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import sys
import time
from pathlib import Path
from typing import Any, Dict, Optional


def _mem_info() -> Dict[str, Any]:
    out: Dict[str, Any] = {}
    try:
        out["cpu_count"] = os.cpu_count()
        out["platform"] = platform.platform()
        out["python"] = sys.version.split()[0]
    except Exception:
        pass
    try:
        with open("/proc/meminfo", "r", encoding="utf-8") as f:
            for line in f:
                if line.startswith("MemTotal:") or line.startswith("MemAvailable:"):
                    out[line.split(":")[0]] = line.split(":", 1)[1].strip()
    except Exception:
        pass
    try:
        du = shutil.disk_usage(str(Path.home()))
        out["home_disk_free_gb"] = round(du.free / 1024 ** 3, 2)
        out["home_disk_total_gb"] = round(du.total / 1024 ** 3, 2)
    except Exception:
        pass
    return out


def _gpu_mem(torch: Any) -> Dict[str, Any]:
    out: Dict[str, Any] = {}
    try:
        musa = getattr(torch, "musa", None)
        if musa is None:
            return out
        if hasattr(musa, "memory_allocated"):
            out["allocated_gb"] = round(musa.memory_allocated() / 1024 ** 3, 3)
        if hasattr(musa, "max_memory_allocated"):
            out["max_allocated_gb"] = round(musa.max_memory_allocated() / 1024 ** 3, 3)
        if hasattr(musa, "memory_reserved"):
            out["reserved_gb"] = round(musa.memory_reserved() / 1024 ** 3, 3)
    except Exception as e:
        out["error"] = str(e)
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="Qwen/Qwen2.5-1.5B-Instruct")
    ap.add_argument("--out", default="musa_pilot_report.json")
    ap.add_argument("--skip-model", action="store_true")
    ap.add_argument("--skip-train", action="store_true")
    ap.add_argument("--max-new-tokens", type=int, default=24)
    args = ap.parse_args()

    report: Dict[str, Any] = {"system": _mem_info(), "steps": {}, "ok": False}
    steps = report["steps"]

    # 1. PyTorch / MUSA
    torch = None
    try:
        import torch  # type: ignore
        steps["torch_import"] = {"ok": True, "version": getattr(torch, "__version__", "?")}
    except Exception as e:
        steps["torch_import"] = {"ok": False, "error": f"{type(e).__name__}: {e}"}
        _finish(report, args.out)
        return 2

    # 有些 MUSA 环境需要显式 import torch_musa 才会注册后端
    try:
        import torch_musa  # type: ignore  # noqa: F401
        steps["torch_musa_import"] = {"ok": True, "version": getattr(torch_musa, "__version__", "?")}
    except Exception as e:
        steps["torch_musa_import"] = {"ok": False, "error": f"{type(e).__name__}: {e}"}

    musa = getattr(torch, "musa", None)
    musa_ok = False
    if musa is None:
        steps["musa_device"] = {"ok": False, "error": "torch.musa 不存在（torch 不是 MUSA 版本或未 import torch_musa）"}
    else:
        try:
            avail = bool(musa.is_available())
            dev_count = int(musa.device_count()) if hasattr(musa, "device_count") else -1
            dev_name = musa.get_device_name(0) if avail and dev_count > 0 and hasattr(musa, "get_device_name") else ""
            total_mem = None
            if avail and dev_count > 0 and hasattr(musa, "get_device_properties"):
                try:
                    total_mem = round(musa.get_device_properties(0).total_memory / 1024 ** 3, 2)
                except Exception:
                    pass
            steps["musa_device"] = {
                "ok": avail, "available": avail, "count": dev_count,
                "name": dev_name, "total_mem_gb": total_mem,
            }
            musa_ok = avail
        except Exception as e:
            steps["musa_device"] = {"ok": False, "error": f"{type(e).__name__}: {e}"}

    if not musa_ok:
        _finish(report, args.out)
        return 3

    device = "musa:0"
    # 2. 基础算子与 dtype
    ops: Dict[str, Any] = {}
    try:
        t0 = time.time()
        a = torch.randn(1024, 1024, device=device)
        b = torch.randn(1024, 1024, device=device)
        c = a @ b
        musa.synchronize()
        ops["fp32_matmul"] = {"ok": True, "sec": round(time.time() - t0, 4), "sum": float(c.float().sum())}
    except Exception as e:
        ops["fp32_matmul"] = {"ok": False, "error": f"{type(e).__name__}: {e}"}
    for dt_name, dt in (("bf16", getattr(torch, "bfloat16", None)), ("fp16", getattr(torch, "float16", None))):
        if dt is None:
            continue
        try:
            x = torch.randn(64, 64, device=device, dtype=dt)
            y = x @ x
            musa.synchronize()
            ops[f"{dt_name}_matmul"] = {"ok": True, "dtype": str(y.dtype)}
        except Exception as e:
            ops[f"{dt_name}_matmul"] = {"ok": False, "error": f"{type(e).__name__}: {e}"}
    steps["basic_ops"] = ops
    if not all(ops.get(k, {}).get("ok") for k in ("fp32_matmul",)):
        _finish(report, args.out)
        return 4

    # 3. 生态包探测
    pkgs: Dict[str, Any] = {}
    for name in ("transformers", "peft", "accelerate", "datasets", "safetensors", "huggingface_hub"):
        try:
            m = __import__(name)
            pkgs[name] = {"ok": True, "version": getattr(m, "__version__", "?")}
        except Exception as e:
            pkgs[name] = {"ok": False, "error": f"{type(e).__name__}: {e}"}
    steps["packages"] = pkgs
    if args.skip_model:
        report["ok"] = True
        _finish(report, args.out)
        return 0
    if not pkgs.get("transformers", {}).get("ok"):
        _finish(report, args.out)
        return 5

    # 4. 加载 1.5B 模型并跑短前向 + 生成
    try:
        from transformers import AutoModelForCausalLM, AutoTokenizer  # type: ignore
        t_load0 = time.time()
        tokenizer = AutoTokenizer.from_pretrained(args.model, trust_remote_code=True)
        step_info: Dict[str, Any] = {"model": args.model, "load_sec": None, "dtype": None}
        model = None
        last_err: Optional[str] = None
        for dt_name, dt in (("bfloat16", getattr(torch, "bfloat16")), ("float16", getattr(torch, "float16")), ("float32", getattr(torch, "float32"))):
            try:
                model = AutoModelForCausalLM.from_pretrained(
                    args.model, torch_dtype=dt, trust_remote_code=True,
                    low_cpu_mem_usage=True, attn_implementation="eager",
                )
                model = model.to(device)
                model.eval()
                step_info["dtype"] = dt_name
                break
            except Exception as e:
                last_err = f"{dt_name}: {type(e).__name__}: {e}"
                model = None
        if model is None:
            raise RuntimeError(f"模型加载失败: {last_err}")
        step_info["load_sec"] = round(time.time() - t_load0, 2)
        msgs = [{"role": "system", "content": "你是声澜 Studio 的演出编排专项模型。只输出 JSON。"},
                {"role": "user", "content": '{"task":"live_mix","event":{"scene":"婚礼"},"programs":[{"id":"p1","kind":"instrument","instrument_source":"mic_acoustic"}],"channels":[{"id":"ch1","remark":"主演1"}]}'}]
        text = tokenizer.apply_chat_template(msgs, tokenize=False, add_generation_prompt=True)
        enc = tokenizer(text, return_tensors="pt").to(device)
        t0 = time.time()
        with torch.no_grad():
            out = model(**enc, use_cache=False)
        musa.synchronize()
        step_info["forward_sec"] = round(time.time() - t0, 3)
        step_info["loss"] = float(out.loss.detach().float().cpu()) if getattr(out, "loss", None) is not None else None
        t0 = time.time()
        with torch.no_grad():
            gen = model.generate(**enc, max_new_tokens=args.max_new_tokens, do_sample=False)
        musa.synchronize()
        step_info["generate_sec"] = round(time.time() - t0, 3)
        step_info["generated_tokens"] = int(gen.shape[1] - enc["input_ids"].shape[1])
        step_info["generated_preview"] = tokenizer.decode(gen[0][enc["input_ids"].shape[1]:], skip_special_tokens=True)[:160]
        step_info["peak_mem"] = _gpu_mem(torch)
        steps["model_inference"] = {"ok": True, **step_info}
    except Exception as e:
        steps["model_inference"] = {"ok": False, "error": f"{type(e).__name__}: {e}"}
        _finish(report, args.out)
        return 6

    # 5. LoRA 单步训练
    if not args.skip_train:
        try:
            if not pkgs.get("peft", {}).get("ok"):
                raise RuntimeError("peft 未安装: " + str(pkgs.get("peft")))
            from peft import LoraConfig, TaskType, get_peft_model  # type: ignore
            lcfg = LoraConfig(
                task_type=TaskType.CAUSAL_LM, r=8, lora_alpha=16, lora_dropout=0.05,
                target_modules=["q_proj", "k_proj", "v_proj", "o_proj", "gate_proj", "up_proj", "down_proj"],
            )
            pmodel = get_peft_model(model, lcfg)
            pmodel.train()
            trainable = sum(p.numel() for p in pmodel.parameters() if p.requires_grad)
            total = sum(p.numel() for p in pmodel.parameters())
            opt = torch.optim.AdamW([p for p in pmodel.parameters() if p.requires_grad], lr=1e-4)
            batch = tokenizer(text, return_tensors="pt", truncation=True, max_length=512).to(device)
            labels = batch["input_ids"].clone()
            t0 = time.time()
            out = pmodel(**batch, labels=labels, use_cache=False)
            loss = out.loss
            loss.backward()
            opt.step()
            opt.zero_grad(set_to_none=True)
            musa.synchronize()
            steps["lora_train_step"] = {
                "ok": True, "trainable_params": trainable, "total_params": total,
                "loss": float(loss.detach().float().cpu()), "step_sec": round(time.time() - t0, 3),
                "peak_mem": _gpu_mem(torch),
            }
        except Exception as e:
            steps["lora_train_step"] = {"ok": False, "error": f"{type(e).__name__}: {e}"}
    else:
        steps["lora_train_step"] = {"ok": True, "skipped": True}

    report["ok"] = bool(
        steps.get("musa_device", {}).get("ok")
        and steps.get("model_inference", {}).get("ok")
        and steps.get("lora_train_step", {}).get("ok", True)
    )
    _finish(report, args.out)
    return 0 if report["ok"] else 1


def _finish(report: Dict[str, Any], out_path: str) -> None:
    try:
        p = Path(out_path)
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
        print("REPORT:", p.resolve())
    except Exception as e:
        print("write report failed:", e)
    print(json.dumps(report, ensure_ascii=False, indent=2))
    ok = report.get("ok")
    print("PILOT_RESULT:", "PASS" if ok else "FAIL")


if __name__ == "__main__":
    raise SystemExit(main())