#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""
声澜 Studio · DJ Remix 回归基线与试听包生成脚本（2.9.0 自动化回归）

功能：
1. 使用默认参数（standard / CPU / 分轨缓存开启 / keepReference / addDrumLayer）通过
   `--dj-remix-worker` 运行现有测试素材，采样进程 CPU、峰值内存与 GPU 引擎占用；
2. 解析 events.jsonl / plan JSON，导出总指标与各段落指标 TSV；
3. 从生成的 .aistudio 工程还原混音预览（与工程分轨/片段/音量一致的 raw 求和），
   导出整曲预览、各段落原曲 vs Remix 对比片段，以及等响度 A/B 试听片段。

依赖：Python 3.9+、numpy；仅使用标准库解析 WAV / zip / JSON；GPU 占用通过
Windows 性能计数器 `\GPU Engine(*)\Utilization Percentage` 按进程 PID 采样。

用法示例：
  python Tools/dj_remix_regression.py --exe "D:\\ShengLanNative\\build\\ShengLanStudio_artefacts\\Release\\声澜 Studio.exe" \
      --out "D:\\ShengLanNative\\automation\\auditions\\dj_remix" --gpu-sampling
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import io
import json
import math
import os
import re
import shutil
import subprocess
import sys
import time
import wave
import zipfile
from pathlib import Path

import numpy as np

# 现有测试素材（位于 D:\Temp\remix_test，来源：昨日 2.9.0 阶段回归用素材）
DEFAULT_CASES = [
    {"id": "yidian_cold", "source": r"D:\Temp\remix_test\yidian_src.wav", "cache": "shared", "note": "真实歌曲 / 强节奏 / 冷缓存（完整默认流程）"},
    {"id": "lunak_cold", "source": r"D:\Temp\remix_test\lunak_source.wav", "cache": "shared", "note": "真实歌曲 / 强节奏 / 冷缓存（完整默认流程）"},
    {"id": "weak_ambient_cold", "source": r"D:\Temp\remix_test\weak_ambient.wav", "cache": "shared", "note": "弱节奏 / 合成氛围 / 冷缓存（触发 AI 重写鼓组分支）"},
    {"id": "yidian_warm", "source": r"D:\Temp\remix_test\yidian_src.wav", "cache": "shared", "note": "同 yidian / 命中分轨缓存（默认缓存加速路径）"},
]

# 真实歌曲验证集：来自本机 D:\Backup\Music，仅保留原曲；已排除文件名带备注的
# 分轨/伴奏/降调/duplicate(.1)/DJ 混音/Prism 录音等特殊裁剪文件。
REAL_CASES = [
    {"id": "guojing_nextdawn", "source": r"D:\ShengLanNative\automation\auditions\airemax_opt\real_bench\sources\guojing_nextdawn.wav",
     "cache": "shared", "note": "真实歌曲：郭静 - 下一个天亮（女声流行抒情，4:27）"},
    {"id": "fuhao_henan", "source": r"D:\ShengLanNative\automation\auditions\airemax_opt\real_bench\sources\fuhao_henan.wav",
     "cache": "shared", "note": "真实歌曲：付豪 - 只有河南（男声流行，3:15）"},
    {"id": "luogao_senlin", "source": r"D:\ShengLanNative\automation\auditions\airemax_opt\real_bench\sources\luogao_senlin.wav",
     "cache": "shared", "note": "真实歌曲：罗高丞 - 森林时光（短曲，1:01）"},
    {"id": "changluo_luoyang", "source": r"D:\ShengLanNative\automation\auditions\airemax_opt\real_bench\sources\changluo_luoyang.wav",
     "cache": "shared", "note": "真实歌曲：昌洛伟 - 四月洛阳（男声民谣/流行，5:08）"},
    {"id": "tobu_colors", "source": r"D:\ShengLanNative\automation\auditions\airemax_opt\real_bench\sources\tobu_colors.wav",
     "cache": "shared", "note": "真实歌曲：Tobu - Colors（电子器乐，4:39）"},
]


# ----------------------------------------------------------------------------- WAV I/O
def read_wav_bytes(data: bytes):
    w = wave.open(io.BytesIO(data), "rb")
    ch, sr, sw, n = w.getnchannels(), w.getframerate(), w.getsampwidth(), w.getnframes()
    raw = w.readframes(n)
    w.close()
    if sw == 2:
        x = np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0
    elif sw == 3:
        a = np.frombuffer(raw, dtype=np.uint8).reshape(-1, 3)
        v = (a[:, 0].astype(np.int32) | (a[:, 1].astype(np.int32) << 8) | (a[:, 2].astype(np.int32) << 16))
        v = np.where(v >= (1 << 23), v - (1 << 24), v)
        x = v.astype(np.float32) / 8388608.0
    elif sw == 4:
        x = np.frombuffer(raw, dtype="<i4").astype(np.float32) / 2147483648.0
    else:
        raise ValueError(f"unsupported wav sample width {sw}")
    x = x.reshape(-1, ch)
    if ch == 1:
        x = np.repeat(x, 2, axis=1)
    return x[:, :2].copy(), sr


def read_wav_file(path: Path):
    return read_wav_bytes(path.read_bytes())


def write_wav16(path: Path, x: np.ndarray, sr: int):
    path.parent.mkdir(parents=True, exist_ok=True)
    x = np.asarray(x, dtype=np.float32)
    if x.ndim == 1:
        x = np.stack([x, x], axis=1)
    if x.shape[1] == 1:
        x = np.repeat(x, 2, axis=1)
    y = np.clip(x, -1.0, 1.0)
    pcm = np.round(y * 32767.0).astype("<i2")
    with wave.open(str(path), "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(int(sr))
        w.writeframes(pcm.tobytes())


def fade_edges(x: np.ndarray, sr: int, ms: float = 12.0):
    n = int(sr * ms / 1000.0)
    if n <= 1 or len(x) <= n * 2:
        return x
    y = x.copy()
    ramp = np.linspace(0.0, 1.0, n, dtype=np.float32)[:, None]
    y[:n] *= ramp
    y[-n:] *= ramp[::-1]
    return y


def rms_normalize(x: np.ndarray, sr: int, target_rms_db: float = -18.0, peak_ceiling_db: float = -1.0):
    rms = float(np.sqrt(np.mean(x.astype(np.float64) ** 2) + 1e-20))
    target = 10.0 ** (target_rms_db / 20.0)
    gain = target / max(rms, 1e-9)
    y = x * gain
    peak = float(np.max(np.abs(y)) + 1e-12)
    ceil = 10.0 ** (peak_ceiling_db / 20.0)
    if peak > ceil:
        y *= ceil / peak
    return y


# ----------------------------------------------------------------------------- Windows perf sampling
class FILETIME(ctypes.Structure):
    _fields_ = [("low", wt.DWORD), ("high", wt.DWORD)]


class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("cb", wt.DWORD), ("PageFaultCount", wt.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t),
    ]


_kernel32 = ctypes.windll.kernel32
_psapi = ctypes.windll.psapi
_kernel32.GetProcessTimes.argtypes = [wt.HANDLE, ctypes.POINTER(FILETIME), ctypes.POINTER(FILETIME),
                                       ctypes.POINTER(FILETIME), ctypes.POINTER(FILETIME)]
_kernel32.GetProcessTimes.restype = wt.BOOL
_psapi.GetProcessMemoryInfo.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS), wt.DWORD]
_psapi.GetProcessMemoryInfo.restype = wt.BOOL


def _ft_seconds(ft: FILETIME) -> float:
    return ((ft.high << 32) | ft.low) / 1e7


def sample_process(handle):
    c, e, k, u = FILETIME(), FILETIME(), FILETIME(), FILETIME()
    ok = _kernel32.GetProcessTimes(handle, ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u))
    cpu_k = _ft_seconds(k) if ok else 0.0
    cpu_u = _ft_seconds(u) if ok else 0.0
    pmc = PROCESS_MEMORY_COUNTERS()
    pmc.cb = ctypes.sizeof(PROCESS_MEMORY_COUNTERS)
    ok2 = _psapi.GetProcessMemoryInfo(handle, ctypes.byref(pmc), pmc.cb)
    ws = float(pmc.WorkingSetSize) / 1048576.0 if ok2 else 0.0
    peak = float(pmc.PeakWorkingSetSize) / 1048576.0 if ok2 else 0.0
    return {"cpu_kernel_s": cpu_k, "cpu_user_s": cpu_u, "cpu_total_s": cpu_k + cpu_u,
            "working_set_mb": ws, "peak_working_set_mb": peak}


GPU_PS = r"""
$target = $env:REMIX_GPU_PID
while ($true) {
  try {
    $s = (Get-Counter '\GPU Engine(*)\Utilization Percentage' -ErrorAction Stop).CounterSamples
    $sum = ($s | Where-Object { $_.InstanceName -like "pid_${target}_*" } | Measure-Object CookedValue -Sum).Sum
    if ($null -eq $sum) { $sum = 0 }
    $ts = [DateTimeOffset]::Now.ToUnixTimeMilliseconds() / 1000.0
    [Console]::WriteLine(("{0:F3},{1:F3}" -f $ts, [double]$sum))
    [Console]::Out.Flush()
  } catch {}
  Start-Sleep -Milliseconds 750
}
"""


def start_gpu_sampler(pid: int, out_csv: Path):
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["REMIX_GPU_PID"] = str(pid)
    fh = open(out_csv, "w", encoding="utf-8")
    proc = subprocess.Popen(
        ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", GPU_PS],
        env=env, stdout=fh, stderr=subprocess.DEVNULL, creationflags=0x08000000)
    return proc, fh


def stop_gpu_sampler(proc, fh):
    try:
        proc.terminate()
        proc.wait(timeout=3)
    except Exception:
        try:
            proc.kill()
        except Exception:
            pass
    try:
        fh.close()
    except Exception:
        pass


def summarize_gpu(csv_path: Path):
    vals = []
    if csv_path.exists():
        for line in csv_path.read_text(encoding="utf-8", errors="ignore").splitlines():
            parts = line.strip().split(",")
            if len(parts) == 2:
                try:
                    vals.append(float(parts[1]))
                except ValueError:
                    pass
    if not vals:
        return {"gpuSamples": 0, "gpuAvgPct": None, "gpuMaxPct": None}
    return {"gpuSamples": len(vals), "gpuAvgPct": round(sum(vals) / len(vals), 3),
            "gpuMaxPct": round(max(vals), 3)}


# ----------------------------------------------------------------------------- run case
def run_case(case, exe: Path, out_root: Path, cache_dir: Path, gpu_sampling: bool):
    cdir = out_root / "cases" / case["id"]
    for sub in ["out", "logs", "work", "perf"]:
        (cdir / sub).mkdir(parents=True, exist_ok=True)
    result_file = cdir / "result.json"
    events_file = cdir / "events.jsonl"
    job_file = cdir / "job.json"
    if result_file.exists() and case.get("reuse", False):
        res = json.loads(result_file.read_text(encoding="utf-8"))
        if res.get("ok"):
            print(f"[skip] {case['id']} already ok -> {res.get('projectFile')}")
            return True

    job = {
        "useStemCache": True,
        "addDrumLayer": True,
        "logDir": str(cdir / "logs"),
        "preset": "standard",
        "sourceWav": case["source"],
        "keepReference": True,
        "workDataDir": str(cdir / "work"),
        "cacheDir": str(cache_dir),
        "useGpu": False,
        "outputDir": str(cdir / "out"),
        "refineWhisper": False,
        "sourceName": case["id"],
    }
    job_file.write_text(json.dumps(job, ensure_ascii=False, indent=2), encoding="utf-8")
    if result_file.exists():
        result_file.unlink()
    if events_file.exists():
        events_file.unlink()

    cmd = [str(exe), "--dj-remix-worker", str(job_file), str(events_file), str(result_file)]
    t0 = time.time()
    proc = subprocess.Popen(cmd, cwd=str(cdir), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    gpu_proc = gpu_fh = None
    gpu_csv = cdir / "perf" / f"gpu_{case['id']}.csv"
    if gpu_sampling:
        time.sleep(0.3)
        gpu_proc, gpu_fh = start_gpu_sampler(proc.pid, gpu_csv)

    samples = []
    last = sample_process(int(proc._handle))
    samples.append({"t": 0.0, **last})
    while proc.poll() is None:
        time.sleep(0.5)
        try:
            s = sample_process(int(proc._handle))
        except Exception:
            break
        last = s
        samples.append({"t": round(time.time() - t0, 2), **{k: round(v, 3) if isinstance(v, float) else v for k, v in s.items()}})
        # 避免抽样文件过大：只保留 1s 粒度数据点
        if len(samples) > 4 and samples[-1]["t"] - samples[-2]["t"] < 0.9:
            samples.pop(-2)

    try:
        final = sample_process(int(proc._handle))
        last = final
    except Exception:
        pass
    exit_code = proc.wait()
    wall = time.time() - t0
    if gpu_proc is not None:
        stop_gpu_sampler(gpu_proc, gpu_fh)

    n_logical = os.cpu_count() or 1
    cpu_total = last["cpu_total_s"]
    perf = {
        "case": case["id"],
        "source": case["source"],
        "note": case.get("note", ""),
        "exitCode": exit_code,
        "wallSec": round(wall, 3),
        "cpuUserSec": round(last["cpu_user_s"], 3),
        "cpuKernelSec": round(last["cpu_kernel_s"], 3),
        "cpuTotalSec": round(cpu_total, 3),
        "avgCpuSinglePct": round(cpu_total / max(wall, 1e-6) * 100.0, 2),
        "avgCpuLogicalPct": round(cpu_total / max(wall, 1e-6) / n_logical * 100.0, 2),
        "logicalCpus": n_logical,
        "peakWorkingSetMB": round(last["peak_working_set_mb"], 2),
        "gpuUsed": False,
        "gpuNote": "默认流程 useGpu=false，不启用 DirectML/Demucs GPU 路径；仅采样进程 GPU 引擎占用作为佐证",
        **summarize_gpu(gpu_csv),
        "samples": samples[-200:],
    }
    (cdir / "perf" / f"perf_{case['id']}.json").write_text(json.dumps(perf, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"[run] {case['id']} exit={exit_code} wall={wall:.1f}s cpu={cpu_total:.1f}s peakWS={last['peak_working_set_mb']:.0f}MB gpu={perf.get('gpuMaxPct')}")
    if exit_code != 0 or not result_file.exists():
        return False
    res = json.loads(result_file.read_text(encoding="utf-8"))
    if not res.get("ok"):
        print("  FAILED:", res.get("error"))
        return False
    return True


# ----------------------------------------------------------------------------- project preview rendering
def load_project(project_path: Path):
    with zipfile.ZipFile(project_path) as z:
        pj = json.loads(z.read("project.json").decode("utf-8"))
        assets = {}
        for aid in pj.get("assets", {}):
            name = f"assets/{aid}.wav"
            if name in z.namelist():
                assets[aid], _ = read_wav_bytes(z.read(name))
    return pj, assets


def render_project_mix(pj, assets):
    bpm = float(pj.get("bpm", 120.0))
    sr = 44100
    total = int(round(float(pj.get("loopEndBeats", 0.0)) * 60.0 / bpm * sr))
    if total <= 0:
        total = max([len(a) for a in assets.values()] or [1])
    mix = np.zeros((total, 2), dtype=np.float32)
    for t in pj.get("tracks", []):
        if t.get("muted", False):
            continue
        vol = float(t.get("volume", 1.0))
        for c in t.get("clips", []):
            src = assets.get(c.get("assetId"))
            if src is None:
                continue
            st = int(round(float(c.get("startBeats", 0.0)) * 60.0 / bpm * sr))
            off = int(round(float(c.get("offsetSec", 0.0)) * sr))
            dur = int(round(float(c.get("durationSec", 0.0)) * sr))
            n = min(dur, len(src) - off, total - st)
            if n <= 0 or st < 0 or off < 0:
                continue
            g = float(c.get("gain", 1.0)) * vol
            mix[st:st + n] += src[off:off + n] * g
            # 片段淡入淡出（工程 fadeInSec/fadeOutSec）
            fi = int(float(c.get("fadeInSec", 0.0)) * sr)
            fo = int(float(c.get("fadeOutSec", 0.0)) * sr)
            if fi > 0 and min(fi, n) > 1:
                ramp = np.linspace(0.0, 1.0, min(fi, n), dtype=np.float32)[:, None]
                mix[st:st + min(fi, n)] *= ramp
            if fo > 0 and min(fo, n) > 1:
                ramp = np.linspace(1.0, 0.0, min(fo, n), dtype=np.float32)[:, None]
                mix[st + n - min(fo, n):st + n] *= ramp
    return mix, sr


def slice_audio(x: np.ndarray, sr: int, start_sec: float, length_sec: float):
    st = max(0, int(round(start_sec * sr)))
    en = min(len(x), st + max(1, int(round(length_sec * sr))))
    y = x[st:en]
    if len(y) < 2:
        return np.zeros((max(1, int(round(length_sec * sr))), 2), dtype=np.float32)
    return y


def safe_name(text: str):
    return re.sub(r"[^0-9A-Za-z\u4e00-\u9fff_-]+", "_", text).strip("_")


def render_case_previews(case, cdir: Path, plan: dict, log_path: Path):
    project_path = Path(plan["projectFile"])
    source_path = Path(case["source"])
    if not project_path.exists():
        print("  [warn] project missing, skip preview:", project_path)
        return None
    pj, assets = load_project(project_path)
    mix, sr = render_project_mix(pj, assets)
    prev_dir = cdir / "preview"
    (prev_dir / "sections").mkdir(parents=True, exist_ok=True)
    (prev_dir / "compare").mkdir(parents=True, exist_ok=True)
    write_wav16(prev_dir / "mix_preview.wav", mix, sr)
    peak = float(np.max(np.abs(mix))) if len(mix) else 0.0
    rms = float(np.sqrt(np.mean(mix.astype(np.float64) ** 2))) if len(mix) else 0.0
    stats = {
        "previewFile": str(prev_dir / "mix_preview.wav"),
        "previewDurationSec": round(len(mix) / sr, 3),
        "previewPeakDb": round(20 * math.log10(max(peak, 1e-9)), 2),
        "previewRmsDb": round(20 * math.log10(max(rms, 1e-9)), 2),
        "planMixPeakDb": round(float(plan.get("mixPeakDb", 0.0)), 2),
        "planMixRmsDb": round(float(plan.get("mixRmsDb", 0.0)), 2),
        "previewMatch": abs(20 * math.log10(max(peak, 1e-9)) - float(plan.get("mixPeakDb", 0.0))) < 0.25,
    }
    # 原曲首拍相位（ms），用于将源小节对齐到原曲时间
    phase_sec = 0.0
    try:
        txt = log_path.read_text(encoding="utf-8", errors="ignore") if log_path.exists() else ""
        m = re.search(r"首拍相位\s*([0-9.]+)\s*ms", txt)
        if m:
            phase_sec = float(m.group(1)) / 1000.0
    except Exception:
        pass
    bpm = float(plan.get("bpm", 120.0))
    beat_sec = 60.0 / bpm
    secs = plan.get("sections", [])
    qsecs = plan.get("quality", {}).get("sections", [])

    src_audio = None
    try:
        src_audio, src_sr = read_wav_file(source_path)
    except Exception as e:
        print("  [warn] cannot read source for compare clips:", e)
    # 源音频可能采样率不同，按线性重采样到 44.1k 以便与 remix 拼接（现有素材都是 44.1k）
    if src_audio is not None and src_sr != sr:
        idx = np.linspace(0, len(src_audio) - 1, int(round(len(src_audio) * sr / src_sr))).astype(np.int64)
        src_audio = src_audio[idx]

    section_rows = []
    made = []
    for i, s in enumerate(secs):
        typ = s.get("type", "section")
        start_sec = float(s.get("startBeats", 0.0)) * beat_sec
        length_sec = float(s.get("lengthBeats", 0.0)) * beat_sec
        remix_clip = fade_edges(slice_audio(mix, sr, start_sec, length_sec), sr)
        rn = f"{i + 1:02d}_{typ}_remix.wav"
        write_wav16(prev_dir / "sections" / rn, remix_clip, sr)
        made.append(str(prev_dir / "sections" / rn))
        src_name = None
        if src_audio is not None:
            src_start = phase_sec + float(s.get("sourceStartBar", 0)) * 4.0 * beat_sec
            src_clip = fade_edges(slice_audio(src_audio, sr, src_start, length_sec), sr)
            src_name = f"{i + 1:02d}_{typ}_source.wav"
            write_wav16(prev_dir / "sections" / src_name, src_clip, sr)
            made.append(str(prev_dir / "sections" / src_name))
        q = qsecs[i] if i < len(qsecs) else {}
        section_rows.append({
            "case": case["id"], "index": i + 1, "name": s.get("name", ""), "type": typ,
            "startBar": s.get("startBar", 0), "lengthBars": s.get("lengthBars", 0),
            "sourceStartBar": s.get("sourceStartBar", 0),
            "altSourceStartBar": s.get("altSourceStartBar", -1),
            "drop2DiffLayers": s.get("drop2DiffLayers", 0),
            "startSec": round(start_sec, 2), "lengthSec": round(length_sec, 2),
            "lufs": round(float(q.get("lufs", 0.0)), 2),
            "targetLufs": round(float(q.get("targetLufs", 0.0)), 2),
            "peakDb": round(float(q.get("peakDb", 0.0)), 2),
            "crestDb": round(float(q.get("crestDb", 0.0)), 2),
            "centroidHz": round(float(q.get("centroidHz", 0.0)), 1),
            "lowRatioPct": round(float(q.get("lowRatio", 0.0)) * 100.0, 1),
            "stereoWidth": round(float(q.get("stereoWidth", 0.0)), 3),
            "tailRmsDb": round(float(q.get("tailRmsDb", 0.0)), 2),
            "boundaryJumpDb": round(float(q.get("boundaryJumpDb", 0.0)), 2),
            "boundaryStepRatio": round(float(q.get("boundaryStepRatio", 0.0)), 2),
            "clipSamples": int(q.get("clipSamples", 0)),
            "remixWav": rn, "sourceWav": src_name or "",
        })

    # 等响度 A/B 对比片段：优先 Drop 1、Ethereal Breakdown、Drop 2，每个段落前原曲后 Remix
    if src_audio is not None and secs:
        priority = []
        seen = set()
        for want in ["drop", "ethereal", "outro"]:
            for i, s in enumerate(secs):
                typ = s.get("type", "")
                if typ == want and i not in seen and (want != "drop" or sum(1 for x in priority if secs[x].get("type") == "drop") < 2):
                    priority.append(i)
                    seen.add(i)
        # 不足则补 Groove / Build
        for want in ["groove", "build"]:
            if len(priority) < 3:
                for i, s in enumerate(secs):
                    if s.get("type") == want and i not in seen:
                        priority.append(i)
                        seen.add(i)
                        break
        gap = np.zeros((int(0.35 * sr), 2), dtype=np.float32)
        parts = []
        for i in priority:
            s = secs[i]
            typ = s.get("type", "section")
            start_sec = float(s.get("startBeats", 0.0)) * beat_sec
            length_sec = float(s.get("lengthBeats", 0.0)) * beat_sec
            src_start = phase_sec + float(s.get("sourceStartBar", 0)) * 4.0 * beat_sec
            sc = fade_edges(slice_audio(src_audio, sr, src_start, length_sec), sr)
            rc = fade_edges(slice_audio(mix, sr, start_sec, length_sec), sr)
            sc = rms_normalize(sc, sr)
            rc = rms_normalize(rc, sr)
            parts.extend([sc, gap, rc, gap])
            # 单独导出等响度对
            write_wav16(prev_dir / "compare" / f"{i + 1:02d}_{typ}_source_norm.wav", sc, sr)
            write_wav16(prev_dir / "compare" / f"{i + 1:02d}_{typ}_remix_norm.wav", rc, sr)
            made.append(str(prev_dir / "compare" / f"{i + 1:02d}_{typ}_remix_norm.wav"))
        if parts:
            ab = np.concatenate(parts[:-1], axis=0)
            ab_path = prev_dir / "compare" / "ab_compare.wav"
            write_wav16(ab_path, ab, sr)
            stats["abCompare"] = str(ab_path)
            stats["abSections"] = [secs[i].get("name", "") for i in priority]
            stats["abNote"] = "顺序：原曲片段 → 0.35s 静音 → Remix 同段落，各片段 RMS 归一至 -18 dBFS 且峰值不超过 -1 dBFS"
            made.append(str(ab_path))
    stats["generated"] = made
    (prev_dir / "preview_stats.json").write_text(json.dumps(stats, ensure_ascii=False, indent=2), encoding="utf-8")
    return stats, section_rows


# ----------------------------------------------------------------------------- metrics parsing
SUMMARY_COLS = ["case", "note", "source", "exitCode", "wallSec", "cpuTotalSec", "avgCpuSinglePct", "avgCpuLogicalPct",
                "logicalCpus", "peakWorkingSetMB", "gpuUsed", "gpuSamples", "gpuAvgPct", "gpuMaxPct",
                "bpm", "bpmConfidence", "bars", "durationSec", "trackCount", "clipCount", "preset",
                "rhythmScore", "rhythmBeatCoverage", "rhythmGridAlignment", "rhythmPulseClarity",
                "rhythmStrong", "drumsRewritten", "drumMode", "mixPeakDb", "mixRmsDb", "mixLufs",
                "compMaxGrDb", "limMaxGrDb", "sidechainDepthDb", "qualityScore", "verdict",
                "loudnessScore", "dynamicsScore", "peakScore", "transitionScore", "structureScore", "hookScore",
                "mixScore", "musicScore", "sourceDiversityScore", "vocalCutScore", "duplicateSourceRatio",
                "structureConfidence", "conservativeMode", "phraseStep", "keyName", "keyConfidence",
                "gridStability", "gridDriftMs", "downbeatRotation", "reassignedSections", "candidateEvals",
                "vocalCutSafe", "vocalCutChecked", "reassignmentDetail",
                "candidatePlans", "selectedPlanIndex", "selectedPlanScore", "drop2DiffLayers", "drop2AltSourceBar",
                "drop2AltLayers", "vocalBreath", "vocalBreathSafe", "vocalBreathRepair", "candidateScores",
                "dropGrooveLu", "dropEtherealLu", "maxSectionLoudnessDeviation", "maxBoundaryStepRatio",
                "maxVocalJumpDb", "vocalBurstCount", "boundaryClickCount", "clipSamples", "phraseCount",
                "previewPeakDb", "previewRmsDb", "previewMatch", "projectFile", "planFile", "logFile"]

SECTION_COLS = ["case", "index", "name", "type", "startBar", "lengthBars", "sourceStartBar", "altSourceStartBar",
                "drop2DiffLayers", "startSec", "lengthSec",
                "lufs", "targetLufs", "peakDb", "crestDb", "centroidHz", "lowRatioPct", "stereoWidth", "tailRmsDb",
                "boundaryJumpDb", "boundaryStepRatio", "clipSamples", "remixWav", "sourceWav"]

STEP_COLS = ["case", "step", "title", "startSec", "endSec", "durationSec"]


def parse_steps(events_path: Path):
    rows = []
    if not events_path.exists():
        return rows
    by_step = {}
    for line in events_path.read_text(encoding="utf-8", errors="ignore").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            e = json.loads(line)
        except Exception:
            continue
        st = int(e.get("step", 0))
        el = float(e.get("elapsedSec", 0.0))
        rec = by_step.setdefault(st, {"title": e.get("title", ""), "first": el, "last": el,
                                      "maxOverall": float(e.get("overallProgress", 0.0))})
        rec["first"] = min(rec["first"], el)
        rec["last"] = max(rec["last"], el)
        rec["maxOverall"] = max(rec["maxOverall"], float(e.get("overallProgress", 0.0)))
        if e.get("title"):
            rec["title"] = e.get("title")
    prev_end = 0.0
    for st in sorted(by_step):
        r = by_step[st]
        start = r["first"]
        end = max(r["last"], start)
        rows.append({"step": st, "title": r["title"], "startSec": round(start, 2),
                     "endSec": round(end, 2), "durationSec": round(max(0.0, end - start), 2)})
    return rows


def write_tsv(path: Path, cols, rows):
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write("\t".join(cols) + "\n")
        for r in rows:
            vals = []
            for c in cols:
                v = r.get(c, "")
                if v is None:
                    v = ""
                vals.append(str(v).replace("\t", " ").replace("\n", " "))
            f.write("\t".join(vals) + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=r"D:\ShengLanNative\build\ShengLanStudio_artefacts\Release\声澜 Studio.exe")
    ap.add_argument("--out", default=r"D:\ShengLanNative\automation\auditions\dj_remix")
    ap.add_argument("--cache", default="")
    ap.add_argument("--only", default="")
    ap.add_argument("--suite", choices=["default", "real"], default="default")
    ap.add_argument("--cases-json", default="")
    ap.add_argument("--reuse", action="store_true")
    ap.add_argument("--no-gpu-sampling", action="store_true")
    ap.add_argument("--render", action="store_true")
    ap.add_argument("--parse-only", action="store_true")
    args = ap.parse_args()

    # 统一转绝对路径：run_case 的 cwd=cdir，若 out/cache 传相对路径，job.json 中路径会在子目录里解析失败。
    exe = Path(args.exe).resolve()
    out_root = Path(args.out).resolve()
    out_root.mkdir(parents=True, exist_ok=True)
    cache_dir = (Path(args.cache) if args.cache else out_root / "cache").resolve()
    cache_dir.mkdir(parents=True, exist_ok=True)

    if args.cases_json:
        base_cases = json.loads(Path(args.cases_json).read_text(encoding="utf-8"))
    else:
        base_cases = REAL_CASES if args.suite == "real" else DEFAULT_CASES
    cases = base_cases
    if args.only:
        ids = set(x.strip() for x in args.only.split(",") if x.strip())
        cases = [c for c in cases if c["id"] in ids]

    if not args.parse_only:
        for c in cases:
            c2 = dict(c)
            c2["reuse"] = args.reuse
            run_case(c2, exe, out_root, cache_dir, gpu_sampling=not args.no_gpu_sampling)

    summary_rows = []
    section_rows = []
    step_rows = []
    for c in base_cases:
        cdir = out_root / "cases" / c["id"]
        result_file = cdir / "result.json"
        if not result_file.exists():
            continue
        res = json.loads(result_file.read_text(encoding="utf-8"))
        if not res.get("ok"):
            continue
        plan_path = Path(res.get("planFile", ""))
        if not plan_path.exists():
            print(f"[warn] missing plan for {c['id']}: {plan_path}")
            continue
        plan = json.loads(plan_path.read_text(encoding="utf-8"))
        perf = {}
        pf = cdir / "perf" / f"perf_{c['id']}.json"
        if pf.exists():
            perf = json.loads(pf.read_text(encoding="utf-8"))
        q = plan.get("quality", {})
        master = plan.get("master", {})
        row = {
            "case": c["id"], "note": c.get("note", ""), "source": c["source"],
            "exitCode": perf.get("exitCode", 0), "wallSec": perf.get("wallSec", ""),
            "cpuTotalSec": perf.get("cpuTotalSec", ""), "avgCpuSinglePct": perf.get("avgCpuSinglePct", ""),
            "avgCpuLogicalPct": perf.get("avgCpuLogicalPct", ""), "logicalCpus": perf.get("logicalCpus", ""),
            "peakWorkingSetMB": perf.get("peakWorkingSetMB", ""),
            "gpuUsed": perf.get("gpuUsed", False), "gpuSamples": perf.get("gpuSamples", perf.get("gpu_samples", "")),
            "gpuAvgPct": perf.get("gpuAvgPct", perf.get("gpu_avg_pct", "")), "gpuMaxPct": perf.get("gpuMaxPct", perf.get("gpu_max_pct", "")),
            "bpm": round(float(plan.get("bpm", 0.0)), 2), "bpmConfidence": round(float(plan.get("bpmConfidence", 0.0)), 3),
            "bars": plan.get("bars", 0), "durationSec": round(float(plan.get("durationSec", 0.0)), 2),
            "trackCount": plan.get("trackCount", 0), "clipCount": plan.get("clipCount", 0), "preset": plan.get("preset", ""),
            "rhythmScore": round(float(plan.get("rhythmScore", 0.0)), 4),
            "rhythmBeatCoverage": round(float(plan.get("rhythmBeatCoverage", 0.0)), 4),
            "rhythmGridAlignment": round(float(plan.get("rhythmGridAlignment", 0.0)), 4),
            "rhythmPulseClarity": round(float(plan.get("rhythmPulseClarity", 0.0)), 4),
            "rhythmStrong": plan.get("rhythm", {}).get("strong", ""),
            "drumsRewritten": plan.get("drumsRewritten", False), "drumMode": plan.get("drumMode", ""),
            "mixPeakDb": round(float(plan.get("mixPeakDb", 0.0)), 2),
            "mixRmsDb": round(float(plan.get("mixRmsDb", 0.0)), 2),
            "mixLufs": round(float(plan.get("mixLufs", 0.0)), 2),
            "compMaxGrDb": round(float(master.get("compMaxGrDb", 0.0)), 2),
            "limMaxGrDb": round(float(master.get("limMaxGrDb", 0.0)), 2),
            "sidechainDepthDb": round(float(master.get("sidechainDepthDb", 0.0)), 2),
            "qualityScore": round(float(plan.get("qualityScore", 0.0)), 2), "verdict": q.get("verdict", ""),
            "loudnessScore": round(float(q.get("loudnessScore", 0.0)), 1),
            "dynamicsScore": round(float(q.get("dynamicsScore", 0.0)), 1),
            "peakScore": round(float(q.get("peakScore", 0.0)), 1),
            "transitionScore": round(float(q.get("transitionScore", 0.0)), 1),
            "structureScore": round(float(q.get("structureScore", 0.0)), 1),
            "hookScore": round(float(q.get("hookScore", 0.0)), 1),
            "mixScore": round(float(q.get("mixScore", 0.0)), 2),
            "musicScore": round(float(q.get("musicScore", 0.0)), 2),
            "dropGrooveLu": round(float(q.get("dropGrooveLu", 0.0)), 2),
            "dropEtherealLu": round(float(q.get("dropEtherealLu", 0.0)), 2),
            "maxSectionLoudnessDeviation": round(float(q.get("maxSectionLoudnessDeviation", 0.0)), 2),
            "maxBoundaryStepRatio": round(float(q.get("maxBoundaryStepRatio", 0.0)), 2),
            "maxVocalJumpDb": round(float(q.get("maxVocalJumpDb", 0.0)), 2),
            "vocalBurstCount": q.get("vocalBurstCount", 0), "boundaryClickCount": q.get("boundaryClickCount", 0),
            "clipSamples": q.get("totalClipSamples", 0), "phraseCount": q.get("phraseCount", 0),
            "projectFile": res.get("projectFile", ""), "planFile": str(plan_path), "logFile": res.get("logFile", ""),
        }
        arrangement = plan.get("arrangement", {}) or {}
        row["sourceDiversityScore"] = round(float(arrangement.get("sourceDiversityScore", q.get("sourceDiversityScore", 0.0))), 1)
        row["vocalCutScore"] = round(float(q.get("vocalCutScore", float(arrangement.get("vocalCutScore", 0.0)) * 100.0)), 1)
        row["duplicateSourceRatio"] = round(float(arrangement.get("duplicateSourceRatio", q.get("duplicateSourceRatio", 0.0))), 3)
        row["structureConfidence"] = round(float(plan.get("structureConfidence", q.get("structureConfidence", 0.0))), 3)
        row["conservativeMode"] = plan.get("conservativeMode", False)
        row["phraseStep"] = plan.get("phraseStep", "")
        row["keyName"] = plan.get("keyName", "")
        row["keyConfidence"] = round(float(plan.get("keyConfidence", 0.0)), 3)
        row["gridStability"] = round(float(plan.get("gridStability", 0.0)), 3)
        row["gridDriftMs"] = round(float(plan.get("gridDriftMs", 0.0)), 1)
        row["downbeatRotation"] = plan.get("downbeatRotation", 0)
        row["reassignedSections"] = arrangement.get("reassignedSections", 0)
        row["candidateEvals"] = arrangement.get("candidateEvaluations", 0)
        row["vocalCutSafe"] = arrangement.get("vocalCutSafe", 0)
        row["vocalCutChecked"] = arrangement.get("vocalCutChecked", 0)
        row["reassignmentDetail"] = arrangement.get("reassignmentDetail", "")
        row["candidatePlans"] = arrangement.get("candidatePlans", 1)
        row["selectedPlanIndex"] = arrangement.get("selectedPlanIndex", 0)
        row["selectedPlanScore"] = round(float(arrangement.get("selectedPlanScore", 0.0)), 2)
        row["drop2DiffLayers"] = arrangement.get("drop2DiffLayers", 0)
        row["drop2AltSourceBar"] = arrangement.get("drop2AltSourceBar", -1)
        row["drop2AltLayers"] = arrangement.get("drop2AltLayers", "")
        row["candidateScores"] = arrangement.get("candidateScores", "")
        vb = plan.get("vocalBreath", {}) or {}
        row["vocalBreath"] = vb.get("boundarySmoothCount", 0)
        row["vocalBreathSafe"] = vb.get("breathSafeCount", 0)
        row["vocalBreathRepair"] = vb.get("repairCount", 0)
        if args.render:
            try:
                out = render_case_previews(c, cdir, plan, Path(res.get("logFile", "")))
                if out:
                    stats, srows = out
                    row["previewPeakDb"] = stats.get("previewPeakDb", "")
                    row["previewRmsDb"] = stats.get("previewRmsDb", "")
                    row["previewMatch"] = stats.get("previewMatch", "")
                    section_rows.extend(srows)
            except Exception as e:
                print(f"[warn] preview render failed for {c['id']}: {e}")
                import traceback
                traceback.print_exc()
        else:
            ps = cdir / "preview" / "preview_stats.json"
            if ps.exists():
                try:
                    stats = json.loads(ps.read_text(encoding="utf-8"))
                    row["previewPeakDb"] = stats.get("previewPeakDb", "")
                    row["previewRmsDb"] = stats.get("previewRmsDb", "")
                    row["previewMatch"] = stats.get("previewMatch", "")
                except Exception:
                    pass
        summary_rows.append(row)
        # 若已有缓存的 sections TSV 行也可用，但 render 给出更多字段
        for r in parse_steps(cdir / "events.jsonl"):
            r["case"] = c["id"]
            step_rows.append(r)

    if summary_rows:
        write_tsv(out_root / "baseline_summary.tsv", SUMMARY_COLS, summary_rows)
        write_tsv(out_root / "baseline_steps.tsv", STEP_COLS, step_rows)
    if section_rows:
        write_tsv(out_root / "baseline_sections.tsv", SECTION_COLS, section_rows)
    print(f"done: cases={len(summary_rows)} sections={len(section_rows)} out={out_root}")


if __name__ == "__main__":
    main()