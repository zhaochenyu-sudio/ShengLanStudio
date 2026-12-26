#!/usr/bin/env bash
# 摩尔 MTT S4000（MUSA）兼容性试点：环境采集 + 基础探测
# 用法：bash collect_env.sh | tee musa_env.log
set +e
echo "===== [1] OS / CPU / MEM / DISK ====="
uname -a
cat /etc/os-release 2>/dev/null | head -8
lscpu 2>/dev/null | grep -E "Model name|Architecture|CPU\(s\)|Thread|Core|Socket" | head -12
free -h
df -h
echo
echo "===== [2] MUSA / GPU TOOLS ====="
for c in mthreads-gmi musa-smi nvidia-smi rocm-smi; do
  if command -v "$c" >/dev/null 2>&1; then
    echo "--- $c ---"
    "$c" 2>&1 | head -40
  fi
done
echo "MUSA_SDK:"
ls -ld /usr/local/musa* /opt/musa* 2>/dev/null
echo "env:"
env | grep -iE "MUSA|CUDA|TORCH|HF_|HUGGING|PIP|CONDA|PATH" | sort
echo
echo "===== [3] PYTHON / CONDA / PIP ====="
command -v python python3 pip pip3 conda 2>/dev/null
python3 --version 2>&1
which -a python3 2>/dev/null
conda env list 2>/dev/null
echo "--- pip list (key packages) ---"
python3 -m pip list 2>/dev/null | grep -iE "torch|transformers|peft|accelerate|datasets|vllm|llama|safetensors|huggingface|numpy" || true
echo
echo "===== [4] PYTORCH MUSA PROBE ====="
python3 - <<'PY' 2>&1
import sys, traceback
print("python", sys.executable, sys.version)
try:
    import torch
    print("torch", torch.__version__)
    try:
        import torch_musa
        print("torch_musa", getattr(torch_musa, "__version__", "imported"))
    except Exception as e:
        print("torch_musa import failed:", type(e).__name__, e)
    print("has torch.musa:", hasattr(torch, "musa"))
    if hasattr(torch, "musa"):
        print("musa.is_available:", torch.musa.is_available())
        try:
            print("device_count:", torch.musa.device_count())
            print("device_name:", torch.musa.get_device_name(0))
        except Exception as e:
            print("device query failed:", type(e).__name__, e)
    try:
        import transformers, peft
        print("transformers", transformers.__version__, "peft", peft.__version__)
    except Exception as e:
        print("transformers/peft probe:", type(e).__name__, e)
except Exception as e:
    print("torch import failed:", type(e).__name__, e)
    traceback.print_exc()
PY
echo
echo "===== [5] LLAMA.CPP / VLLM / BUILD TOOLS ====="
for c in llama-server llama-cli llama-quantize cmake ninja git gcc g++ mcc; do
  printf "%-14s " "$c"; command -v "$c" || echo "(not found)"
done
python3 -c "import vllm; print('vllm', vllm.__version__)" 2>&1 | head -3
python3 -c "import bitsandbytes; print('bitsandbytes', bitsandbytes.__version__)" 2>&1 | head -3
echo "HF_ENDPOINT=${HF_ENDPOINT:-<unset>}  HF_HOME=${HF_HOME:-<unset>}"
echo "===== DONE ====="