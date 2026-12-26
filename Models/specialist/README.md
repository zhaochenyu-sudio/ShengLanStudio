# 声澜专项模型（shenglan-specialist-1.5b）

## 是什么
- 基础模型：Qwen2.5-1.5B-Instruct（Apache-2.0）
- 训练方式：LoRA 指令微调（r=16, alpha=32, 1 epoch，1656 条训练样本）
- 任务：`remix_arrangement`（DJ Remix 编排分段）与 `live_mix`（竖版现场混音 / 傻瓜舞台）
- 交付格式：`shenglan-specialist-1.5b-q5_k_m.gguf`（Q5_K_M，约 1.05 GiB，纯 CPU 可运行）

## 文件清单
- `shenglan-specialist-1.5b-q5_k_m.gguf`：量化权重（内置 llama-server 加载）
- `system_prompt.txt`：推理 system prompt（训练时一致）
- `llama/`：llama-server 精简 Windows CPU 运行时

## 验证结果（16 条未见评估集：10 条 remix + 6 条 live）
- 合法 JSON 输出：16/16（100%）
- remix_arrangement：role_match 1.0，transition_match 1.0，boundary_mae_sec 0.0，emotion_match 1.0
- live_mix：lead_exact_match 1.0，push_to_top_compliance 1.0，mic_acoustic_compliance 1.0，energy_target_mae 0.0
- 注：评估参考标签为确定性银标（由同一套编排规则生成），指标反映模型对训练规范的拟合与结构稳定性，不等于真人听感评分。

## 关键工程记录
- 转换 GGUF 时必须写入 `qwen2.rope.freq_base = 1000000.0`，否则 llama.cpp 回退到 10000，输出退化。
- Q4_K_M 在该 1.5B 模型上出现退化输出（重复 `}%}`），Q5_K_M / Q6_K / Q8_0 输出正常；选用 Q5_K_M 平衡体积与质量。
- 运行时：`llama-server.exe -m <gguf> --host 127.0.0.1 --port 18431 -c 8192 -np 1 -t 4`，由应用按需拉起。

## 已知边界
- 当前版本已集成到「傻瓜舞台模式」：节目导入后台异步分析，界面输入演出场景、气氛、节目形式与主唱标注后，AI 读取真实音频特征并返回节目推子目标与主唱建议。
- 硬件实时采集与多路话筒独立通道路由仍以音频设置中选定设备为准；模型只负责基于特征给出推子与编舞建议，不直接接管声卡驱动。