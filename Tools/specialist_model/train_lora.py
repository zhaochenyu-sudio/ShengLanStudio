#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""LoRA SFT trainer for the ShengLan specialist model (Qwen2.5-1.5B-Instruct).

Designed for torch_musa (MTT S4000) but also runs on CUDA/CPU. Only completion
tokens are supervised; prompts come from spec_common.build_messages().
"""
from __future__ import annotations

import argparse
import json
import math
import random
import time
from pathlib import Path
from typing import Any, Dict, List

import torch
import spec_common as sc


def set_seed(seed: int) -> None:
    random.seed(seed)
    torch.manual_seed(seed)
    try:
        torch.musa.manual_seed(seed)
    except Exception:
        pass


def load_records(path: Path) -> List[Dict[str, Any]]:
    recs, seen = [], set()
    with path.open("r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            r = json.loads(line)
            if "label" not in r or not r.get("input") or not r.get("task"):
                continue
            if r.get("id") in seen:
                continue
            seen.add(r.get("id"))
            recs.append(r)
    return recs


def split_records(recs: List[Dict[str, Any]], eval_ratio: float, seed: int):
    rng = random.Random(seed)
    train, ev = [], []
    for task in sorted({r["task"] for r in recs}):
        grp = [r for r in recs if r["task"] == task]
        rng.shuffle(grp)
        n_ev = max(1, int(round(len(grp) * eval_ratio))) if len(grp) > 1 else 0
        ev.extend(grp[:n_ev])
        train.extend(grp[n_ev:])
    rng.shuffle(train)
    rng.shuffle(ev)
    return train, ev


def build_example(rec: Dict[str, Any], tok, max_seq: int) -> Dict[str, Any]:
    msgs = sc.build_messages(rec["task"], rec["input"])
    prompt_text = tok.apply_chat_template(msgs, tokenize=False, add_generation_prompt=True)
    target_text = json.dumps(rec["label"], ensure_ascii=False, separators=(",", ":"))
    eos = tok.eos_token or "<|im_end|>"
    # Qwen chat turns end with <|im_end|>\n when using apply_chat_template.
    end_text = "<|im_end|>\n" if "<|im_end|>" in (getattr(tok, "all_special_tokens", []) or []) else (eos + "\n")
    prompt_ids = tok(prompt_text, add_special_tokens=False).input_ids
    target_ids = tok(target_text + end_text, add_special_tokens=False).input_ids
    if len(prompt_ids) + len(target_ids) > max_seq:
        keep_prompt = min(len(prompt_ids), max_seq - 64)
        prompt_ids = prompt_ids[:keep_prompt]
        target_ids = target_ids[: max(0, max_seq - keep_prompt)]
    labels = [-100] * len(prompt_ids) + target_ids
    return {"input_ids": prompt_ids + target_ids, "labels": labels}


def collate(batch: List[Dict[str, Any]], pad_id: int):
    m = max(len(x["input_ids"]) for x in batch)
    ids, labs, attn = [], [], []
    for x in batch:
        n = len(x["input_ids"])
        ids.append(x["input_ids"] + [pad_id] * (m - n))
        labs.append(x["labels"] + [-100] * (m - n))
        attn.append([1] * n + [0] * (m - n))
    return {
        "input_ids": torch.tensor(ids, dtype=torch.long),
        "labels": torch.tensor(labs, dtype=torch.long),
        "attention_mask": torch.tensor(attn, dtype=torch.long),
    }


def move(batch, device):
    return {k: v.to(device) for k, v in batch.items()}


def eval_loss(model, data: List[Dict[str, Any]], device, pad_id: int, micro: int) -> Dict[str, float]:
    was_training = model.training
    model.eval()
    tot_loss, tot_tok, tot_correct, n_batch = 0.0, 0, 0, 0
    with torch.no_grad():
        for i in range(0, len(data), micro):
            b = move(collate(data[i:i + micro], pad_id), device)
            out = model(**b, use_cache=False)
            loss = out.loss
            tot_loss += float(loss.detach().float().cpu()) * b["input_ids"].numel()
            logits = out.logits[:, :-1, :].float()
            labs = b["labels"][:, 1:]
            mask = labs.ne(-100)
            if mask.any():
                pred = logits.argmax(dim=-1)
                tot_correct += int((pred[mask] == labs[mask]).sum().item())
                tot_tok += int(mask.sum().item())
            n_batch += 1
    if was_training:
        model.train()
    toks = sum(int((torch.tensor(x["labels"]) != -100).sum().item()) for x in data)
    return {
        "loss": round(tot_loss / max(1, sum(len(x["input_ids"]) for x in data)), 4),
        "token_acc": round(tot_correct / max(1, tot_tok), 4),
        "target_tokens": toks,
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", required=True)
    ap.add_argument("--data", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--epochs", type=float, default=2.0)
    ap.add_argument("--lr", type=float, default=2e-4)
    ap.add_argument("--max-seq", type=int, default=1664)
    ap.add_argument("--micro-batch", type=int, default=4)
    ap.add_argument("--grad-accum", type=int, default=4)
    ap.add_argument("--lora-r", type=int, default=16)
    ap.add_argument("--lora-alpha", type=int, default=32)
    ap.add_argument("--lora-dropout", type=float, default=0.05)
    ap.add_argument("--eval-ratio", type=float, default=0.1)
    ap.add_argument("--eval-limit", type=int, default=160)
    ap.add_argument("--seed", type=int, default=20261226)
    ap.add_argument("--log-every", type=int, default=10)
    ap.add_argument("--gradient-checkpointing", action="store_true")
    ap.add_argument("--smoke", action="store_true", help="tiny run for pipeline validation")
    args = ap.parse_args()

    set_seed(args.seed)
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    import torch_musa  # noqa: F401
    from transformers import AutoModelForCausalLM, AutoTokenizer
    from peft import LoraConfig, TaskType, get_peft_model

    device = "musa:0" if torch.musa.is_available() else ("cuda:0" if torch.cuda.is_available() else "cpu")
    print(f"device={device}", flush=True)

    tok = AutoTokenizer.from_pretrained(args.base, trust_remote_code=True)
    if tok.pad_token_id is None:
        tok.pad_token = tok.eos_token
    pad_id = int(tok.pad_token_id)

    recs = load_records(Path(args.data))
    if args.smoke:
        recs = recs[:48]
    train, ev = split_records(recs, args.eval_ratio, args.seed)
    ev = ev[: args.eval_limit]
    built_tr = [build_example(r, tok, args.max_seq) for r in train]
    built_ev = [build_example(r, tok, args.max_seq) for r in ev]
    tr_lens = [len(x["input_ids"]) for x in built_tr]
    ev_lens = [len(x["input_ids"]) for x in built_ev]
    print(f"records={len(recs)} train={len(built_tr)} eval={len(built_ev)} "
          f"len_train(avg/max)={sum(tr_lens)/max(1,len(tr_lens)):.0f}/{max(tr_lens) if tr_lens else 0} "
          f"len_eval(avg/max)={sum(ev_lens)/max(1,len(ev_lens)):.0f}/{max(ev_lens) if ev_lens else 0}", flush=True)

    t0 = time.time()
    load_kwargs = dict(trust_remote_code=True, low_cpu_mem_usage=True, attn_implementation="eager")
    try:
        model = AutoModelForCausalLM.from_pretrained(args.base, dtype=torch.bfloat16, **load_kwargs)
    except TypeError:
        model = AutoModelForCausalLM.from_pretrained(args.base, torch_dtype=torch.bfloat16, **load_kwargs)
    model = model.to(device)
    model.config.use_cache = False
    if args.gradient_checkpointing:
        try:
            model.gradient_checkpointing_enable(gradient_checkpointing_kwargs={"use_reentrant": False})
        except TypeError:
            model.gradient_checkpointing_enable()
        print("gradient_checkpointing=on", flush=True)

    lcfg = LoraConfig(
        task_type=TaskType.CAUSAL_LM, r=args.lora_r, lora_alpha=args.lora_alpha,
        lora_dropout=args.lora_dropout,
        target_modules=["q_proj", "k_proj", "v_proj", "o_proj", "gate_proj", "up_proj", "down_proj"],
        bias="none",
    )
    model = get_peft_model(model, lcfg)
    model.print_trainable_parameters()
    trainable = sum(p.numel() for p in model.parameters() if p.requires_grad)
    model.train()

    base_eval = eval_loss(model, built_ev, device, pad_id, max(1, args.micro_batch)) if built_ev else {}
    print(f"base_adapter_eval={base_eval}", flush=True)

    opt = torch.optim.AdamW([p for p in model.parameters() if p.requires_grad], lr=args.lr, weight_decay=0.01)
    total_micro_steps = max(1, math.ceil(len(built_tr) / args.micro_batch)) * args.epochs
    total_opt_steps = max(1, math.ceil(total_micro_steps / args.grad_accum))
    warmup = max(1, int(total_opt_steps * 0.05))

    def lr_at(step: int) -> float:
        if step < warmup:
            return args.lr * (step + 1) / warmup
        prog = (step - warmup) / max(1, total_opt_steps - warmup)
        return args.lr * (0.05 + 0.95 * 0.5 * (1.0 + math.cos(math.pi * min(1.0, prog))))

    metrics = {
        "args": vars(args), "device": device, "trainable_params": trainable,
        "records": len(recs), "train": len(built_tr), "eval": len(built_ev),
        "base_eval": base_eval, "steps": [],
    }
    opt_step, micro_step, running, run_n = 0, 0, 0.0, 0
    opt.zero_grad(set_to_none=True)
    stop = False
    for ep in range(int(math.ceil(args.epochs))):
        if stop:
            break
        order = list(range(len(built_tr)))
        random.Random(args.seed + ep).shuffle(order)
        for i in range(0, len(order), args.micro_batch):
            if opt_step >= total_opt_steps:
                stop = True
                break
            idx = order[i:i + args.micro_batch]
            b = move(collate([built_tr[j] for j in idx], pad_id), device)
            out = model(**b, use_cache=False)
            loss = out.loss
            (loss / args.grad_accum).backward()
            running += float(loss.detach().float().cpu())
            run_n += 1
            micro_step += 1
            if micro_step % args.grad_accum == 0 or i + args.micro_batch >= len(order):
                torch.nn.utils.clip_grad_norm_([p for p in model.parameters() if p.requires_grad], 1.0)
                for pg in opt.param_groups:
                    pg["lr"] = lr_at(opt_step)
                opt.step()
                opt.zero_grad(set_to_none=True)
                opt_step += 1
                if opt_step % args.log_every == 0 or opt_step == 1:
                    try:
                        torch.musa.synchronize()
                    except Exception:
                        pass
                    tr_loss = running / max(1, run_n)
                    el = time.time() - t0
                    rec = {"step": opt_step, "epoch": ep, "train_loss": round(tr_loss, 4),
                           "lr": f"{lr_at(opt_step):.2e}", "elapsed_sec": round(el, 1)}
                    if opt_step > 1:
                        rec["sec_per_step"] = round((el - metrics["steps"][-1]["elapsed_sec"]) / args.log_every, 2) if metrics["steps"][-1]["elapsed_sec"] else None
                    metrics["steps"].append(rec)
                    print(f"step {opt_step}/{total_opt_steps} loss={tr_loss:.4f} lr={lr_at(opt_step):.2e} elapsed={el:.0f}s", flush=True)
                    running, run_n = 0.0, 0
        if built_ev:
            evm = eval_loss(model, built_ev, device, pad_id, max(1, args.micro_batch))
            metrics.setdefault("epoch_eval", []).append({"epoch": ep, **evm})
            print(f"epoch {ep} eval={evm}", flush=True)
            model.save_pretrained(out_dir / "adapter_last")
            try:
                torch.musa.synchronize()
            except Exception:
                pass

    model.save_pretrained(out_dir / "adapter_final")
    metrics["elapsed_sec"] = round(time.time() - t0, 1)
    metrics["opt_steps"] = opt_step
    (out_dir / "metrics.json").write_text(json.dumps(metrics, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"DONE steps={opt_step} elapsed={metrics['elapsed_sec']}s out={out_dir}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())