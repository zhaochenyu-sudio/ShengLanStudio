# 声澜 Studio

> 官网：https://studio.yunshuhulian.cn/

> 本地优先的 Windows 原生 AI 音频工作站（DAW）：多轨编曲、现场混音、Warp 保音高拉伸、VST3 插件宿主、AI 分轨 / 作曲，以及一键 DJ Remix。

声澜 Studio 使用 **C++17 + JUCE** 编写，不依赖云端服务，音频处理、AI 推理与工程文件全部在本机完成。目标是对标 Ableton Live 的“编曲 + 现场”双工作流，同时用本地小模型和规则引擎把重复、繁琐的混音操作自动化。

当前版本：**2.9.0**（Windows 10/11 x64）

---

## 核心特性

### 编曲与音频引擎
- 横版编曲时间线 + 竖版现场混音台双视图
- 原生音频引擎，支持 WASAPI / DirectSound 及自研 ASIO 驱动（`ShengLanAsio`）
- Clip 编辑窗：MIDI 多选编辑、量化 / 人性化 / 移调 / 剪切、音频淡入淡出 / 增益 / 倒放 / 规范化
- WSOLA 保音高 Warp 拉伸与 Warp 标记编辑
- VST3 效果器插件宿主、轨道插件链、独立插件窗口
- USB MIDI 键盘输入与录制、Novation Launchpad 双模式兼容与型号预设

### 工程与互通
- 原生 `.aistudio` 工程格式，支持任意位置保存、新工程分步加载
- 导入 / 导出 Ableton Live 12 `.als` 工程（含轨道、Clip、设备链映射）
- 多轨导出、分段响度与母带处理

### AI 与智能辅助
- **本地 AI 作曲**：按风格、调性、长度生成多轨灵感工程
- **AI 分轨**：基于 HT-Demucs ONNX 模型提取人声 / 鼓组 / 贝斯 / 其他乐器
- **AI 现场混音**：实时特征上报、硬规则保护、本地轻量模型决策与日志
- **AI 智能编曲 / 一键混音**：自动编排、侧链、空灵 Breakdown 重写、本地评估报告

### DJ Remix（2.9.0 重点）
- 小节级结构识别（Intro / Groove / Build-up / Drop / Breakdown / Verse / Outro）与能量曲线
- 节奏感判定：原曲节奏感不足时自动重写合成架子鼓鼓组
- **乐句级切点对齐（默认流程，纯 CPU、约 80ms）**：分析人声分轨能量谷，将段落源切点吸附到成对的安全边界，避免一开口就硬切
- **可选 Whisper 精修切点（默认关闭）**：对人声分轨跑 `whisper.cpp` 识别分段边界，并强制吸附到人声能量谷；结果按人声内容哈希缓存，二次混音免推理
- **Demucs 分轨缓存**：按源音频哈希缓存四轨 WAV，重复混音跳过约 2 分钟推理
- **可选 DirectML GPU 加速**：默认关闭；显存不足或失败时自动清理并回退 CPU 重跑

---

## 下载与安装

1. 前往仓库的 **Releases** 页面，下载最新 `ShengLanStudio-<版本>-Setup.exe`。
2. 运行安装程序，可自定义安装目录；安装包内含用户协议、模型与 ONNX Runtime 运行库。
3. 安装完成后桌面会生成「声澜 Studio」快捷方式。

> 说明：安装包中已包含运行所需全部模型（HT-Demucs、Whisper base 与轻量模型），普通用户无需单独下载任何模型文件。从源码构建的用户可下载 Releases 中的 `ShengLanStudio-2.9.0-Models.zip` 模型包（约 267 MB），解压到项目根目录即可得到 `Models/htdemucs_fp16weights.onnx` 与 `Models/whisper/`。

---

## 从源码构建

### 环境要求
- Windows 10/11 x64
- Visual Studio 2022 Build Tools（MSVC v143，含 Windows SDK）
- CMake ≥ 3.22、Ninja（Visual Studio 自带）
- 可选：Inno Setup 6.7.4+（仅打包安装程序时需要）

### 依赖与模型

仓库只提交源代码与小体积资源，以下内容需要自行放置到项目对应目录（均已加入 `.gitignore`）：

| 路径 | 说明 |
| --- | --- |
| `third_party/juce/JUCE/` | JUCE 8 源码（从 [juce-framework/JUCE](https://github.com/juce-framework/JUCE) 获取） |
| `third_party/onnxruntime/onnxruntime-win-x64-1.24.4-dml/` | ONNX Runtime 1.24.4 DirectML 版，内含 `include/`、`lib/onnxruntime.lib`、`lib/onnxruntime.dll`、`lib/onnxruntime_providers_shared.dll` |
| `Models/htdemucs_fp16weights.onnx` | HT-Demucs 分轨模型（约 158 MB） |
| `Models/whisper/ggml-base.bin` | Whisper base 多语言模型（约 141 MB） |
| `Models/whisper/whisper-cli.exe` | `whisper.cpp` 命令行程序 |
| `Models/mix_v0.json`、`Models/nmp.onnx` | 仓库已包含（轻量混音模型 / 音符模型） |

### 构建命令（PowerShell）

```powershell
# 1. 配置（Ninja 生成器）
cmake -S D:\ShengLanNative -B D:\ShengLanNative\build -G Ninja -DCMAKE_BUILD_TYPE=Release

# 2. 编译
cmake --build D:\ShengLanNative\build

# 3. 运行
& "D:\ShengLanNative\build\ShengLanStudio_artefacts\Release\声澜 Studio.exe"
```

构建后处理会自动把 `Models/`、`Resources/` 与 ONNX Runtime DLL 复制到可执行文件旁。

### 可选：自研 ASIO 驱动
`AsioDriver/` 是独立的 `ShengLanAsio` 驱动工程，复用 JUCE 自带的 ASIO 头文件，构建输出到 `build_asio/ShengLanAsio.dll`。安装程序会将驱动安装到系统公共 ASIO 目录并注册。

### 可选：打包安装程序

```powershell
& "D:\Tools\InnoSetup\ISCC.exe" "D:\ShengLanNative\Installer\installer.iss"
```

生成结果为 `dist/ShengLanStudio-<版本>-Setup.exe`。

---

## 使用提示

- **DJ Remix**：在主界面打开 DJ Remix 对话框，选择预设后开始。默认流程不会调用 Whisper / GPU，普通笔记本也能跑。
- **Whisper 精修切点**：勾选「精修切点：Whisper 识别整句边界」。首次约多花 25 秒，之后命中缓存只需约 2–3 秒。Whisper base 中文输出不带标点，程序只采用能吸附到能量谷的分段边界，因此不会按 30 秒整块硬切。
- **GPU 加速分轨**：仅建议 4GB 以上显存显卡开启。2GB 显存（如 GTX 1050）会在 DirectML 首个融合节点报显存不足，程序会自动回退 CPU，不会中断任务。
- **旧工程不会被覆盖**：DJ Remix 输出为新目录与新工程，原工程仍保留用于 A/B 对比。

---

## 目录结构

```
Source/            C++ 源码（引擎、编曲/现场/混音、AI、DJ Remix、UI）
  UI/              自绘暗色界面与各工作区面板
Resources/         Live .als 导入导出模板
AsioDriver/        声澜自研 ASIO 驱动
Installer/        Inno Setup 安装脚本、用户协议、中文语言文件
Models/           小体积模型（大权重不入库，见「依赖与模型」）
CMakeLists.txt    主工程构建脚本
```

---

## 2.9.0 更新摘要

- 默认流程新增纯 CPU 人声能量谷切点检测与乐句窗口对齐
- 新增可选 Whisper 精修切点、人声哈希缓存与幻觉过滤
- 新增 Demucs 四轨哈希缓存，重复混音跳过神经网络推理
- 新增可选 DirectML GPU 分轨与自动回退 CPU
- 版本号升级至 2.9.0，安装包同步更新

更完整说明见 Releases 中的 `发布说明-2.9.0.md`。

---

## 第三方组件与许可

- **JUCE**：遵循 JUCE 自身的开源/商业许可（AGPLv3 或商业授权），使用本项目源码时请自行确认合规方式。
- **ONNX Runtime**：MIT License。
- **HT-Demucs / Whisper 模型**：遵循各自上游模型许可；本仓库不重新分发大体积权重。
- 本项目自身代码以 **MIT License** 发布，详见 [LICENSE](LICENSE)。

---

## 状态与已知限制

- 项目主要面向 Windows 桌面端；尚未提供 macOS / Linux 构建。
- Whisper base 对中文歌词识别精度有限，精修模式的作用是收窄到“低能量语义候选边界”，不能保证每个边界都是歌词整句句末。
- DirectML 分轨在 2GB 显存显卡上无法容纳完整计算图，会自动回退 CPU。
- 本项目仍在持续迭代，接口与工程格式可能变化。