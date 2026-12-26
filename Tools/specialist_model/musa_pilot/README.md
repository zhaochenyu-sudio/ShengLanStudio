# 摩尔 MTT S4000（MUSA）兼容性试点

目标：在 1 元/小时的摩尔机器上，用最小代价验证它能不能承担
**老师模型批量标注 + 1.5B 专项模型 LoRA 微调**；确认能过再考虑长期用。

## 一、上机第一步（只采环境，不下载大模型）

```bash
bash collect_env.sh | tee musa_env.log
```

重点看：
- `mthreads-gmi` / `torch.musa.is_available()` 是否正常
- 当前 `python3` 是不是带 `torch_musa` 的环境；有没有现成的 conda env
- `/usr/local/musa*` 是否存在
- `transformers / peft` 是否已装；`vllm / bitsandbytes / llama.cpp` 是否可用
- 数据盘剩余空间（至少留 20GB）

如果 `torch` 是普通 CPU 版或 CUDA 版，不要直接 `pip install torch` 覆盖；
先在镜像/conda 环境里找 Moore 官方 `torch_musa` 环境，必要时按服务商文档切换环境。

## 二、第二步：1.5B 模型 + LoRA 单步试点

确认 `torch.musa.is_available()` 为 True 后：

```bash
export HF_ENDPOINT=https://hf-mirror.com   # 国内机器可选
python3 -m pip install -U transformers peft accelerate safetensors huggingface_hub
python3 smoke_test.py --model Qwen/Qwen2.5-1.5B-Instruct \
  --out musa_pilot_report.json | tee musa_pilot.log
```

脚本会依次验证并输出 JSON 报告：
1. `torch.musa` 设备识别、fp32/bf16/fp16 矩阵乘
2. `Qwen2.5-1.5B-Instruct` 加载、短前向、生成 24 token 的耗时与显存
3. `peft` LoRA 一次 forward + backward + AdamW step 是否跑通

也可以先只验环境：
```bash
python3 smoke_test.py --skip-model --out musa_torch_only.json
```

## 三、判断标准

| 项目 | 通过标准 |
|---|---|
| torch_musa | `torch.musa.is_available() == True`，能识别 MTT S4000 |
| 基础算子 | fp32 matmul 正常；bf16 或 fp16 至少一个正常 |
| 1.5B 模型 | 加载成功，20–60 字输出生成不报算子缺失 |
| LoRA 单步 | loss 为有限值、反向传播和 optimizer.step 不报错 |
| 32B/老师模型 | 不在试点必测；后续老师标注可测试 llama.cpp MUSA 或 7B/14B 量化/半精度 |

## 四、已知风险与降级

- **MUSA 不是 CUDA**：`vllm`、`bitsandbytes`、`flash-attn`、`xformers` 等很可能没有 MUSA 版本；
  训练脚本已只用 `transformers + peft + accelerate`，不依赖这些库。
- **老师模型标注**：如果 PyTorch 只能跑 1.5B，先测试 `llama.cpp` MUSA 或 7B/14B 半精度推理；
  若都不行，老师标注仍可临时用 RTX 5090 跑 2–3 小时，训练/量化放摩尔机器。
- 如果 15 分钟内卡在 `torch_musa` 安装/算子错误超过两轮，直接判定“不适合当主力”，不要烧时间。