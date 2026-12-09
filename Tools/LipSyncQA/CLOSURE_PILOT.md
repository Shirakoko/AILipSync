# Taro 普通话闭唇修正试跑

本流程只在 **Taro QA** 中运行。它用授权内部配音或 Google FLEURS 普通话生成 Claire 原版、人工修正版和模型修正版。人工修正曲线由脚本按人工设定的规则生成，标签来源为 `synthetic`。留出集误差衡量模型对规则目标的拟合程度。默认生成按钮、Claire 参数和现有动画保持不变。

修正针对下颌接近零却仍露齿的情况：在 MFA 对齐的 `b/p/m` 起音附近，把正向下颌开度压到 0、四条唇靠拢曲线提高到至少 0.90，同时将抵消闭唇的 18 条原生控制（如开唇、拉伸唇缘和下颌偏移）向中性衰减 95%。过渡最多各两帧，收尾不越过音素结束；窗外逐值保留原版。

## 准备输入

准备 30–50 条授权 WAV 和一个 UTF-8 JSON 数组。把录音文件放在本机目录，`wav` 写 WAV 目录下的相对路径。ID 仅用 ASCII 字母、数字与下划线，最多 64 个字符。

```json
[
  {"id":"line_001","wav":"scene1/take01.wav","text":"妈妈怕爸爸吗？","speaker":"actor_a","tokens":"妈 妈 怕 爸 爸 吗"},
  {"id":"line_002","wav":"scene2/take03.wav","text":"把门关上。","speaker":"actor_b"}
]
```

`speaker` 和 `tokens` 可省略。尽量填写说话人；具有重复台词或相同归一化音频的样本不会跨训练和留出集。MFA 分词遇到多音字或词典外字词时可通过 `tokens` 指定。

使用公开数据时，先按[质检手册](README.md#生成报告windows)准备 FLEURS 普通话基准及原音频包，再传 `-Fleurs`，不用准备 WAV 和清单。工具验证原包校验和，排除原基准选出的 24 条录音、台词 ID 和重复台词，结果写入独立目录。首轮选 50 条；若合格样本不足，可在新运行传 `-Fleurs -ReserveAfter <上一次运行目录>`，保留合格片段并补本地未用候选。

## 在本机跑完整批次

按[质检手册](README.md#生成报告windows)配置本机 MFA（含声学模型和词典）、Python + NumPy、Claire CLI、CUDA/TensorRT。用 UE 5.5 编译编辑器插件，关闭同一项目的编辑器实例后，在 PowerShell 运行：

```powershell
.\Tools\LipSyncQA\run_closure_pilot.ps1 -WavDir 'D:\StudioAudio\WAV' -Manifest 'D:\StudioAudio\lines.json'
```

UE 自定义安装路径用 `-Engine`；MFA 不在 PATH 时用 `-Mfa` 指定可执行入口（仍需已激活或配置好运行环境）。可用 `-RunId` 指定一个**新的**运行目录名。执行器会自动打开 Taro 演示关卡，先临时烘焙并导出原生控制曲线，然后生成试训和预测，最后保存三组 Sequencer 对照。UE 使用非共享缓存，不关掉音频设备。

想跳过训练直接用已保存的 JSON，给同一个命令加 `-Model <权重路径>`。Taro 面部网格体、Pose Asset、帧率和控制通道须匹配；未对齐或不匹配的片段不修正。结果见 `closure_apply_summary.json`。已有当前格式原生曲线的 QA 批次也可直接用 `closure_pilot.py apply-model --work <批次目录> --model <权重路径>`。

如果已有一批对齐结果，可以直接复用 WAV、Claire 原始曲线和 MFA 报告，不必重跑 Claire 或 MFA。UE 5.5 会重新导出原生曲线，源批次不会被修改。项目的人工漏闭唇标注还可以作为独立画面验收输入：

```powershell
.\Tools\LipSyncQA\run_closure_pilot.ps1 -ReuseAligned 'Saved/AILipSync/ClosurePilot/previous_run' -RunId closure_retry
.\Tools\LipSyncQA\run_closure_pilot.ps1 -ReuseAligned 'Saved/AILipSync/QA' -ReviewLabels 'Saved/AILipSync/QA/labels.json' -Model 'Tools/LipSyncQA/Models/taro_mandarin_closure.json' -RunId closure_visual
```

`-ReviewLabels` 只选有 `miss` 标记的片段用于复核，禁止把复核批次用于训练；模型仍使用原始音素对齐结果。取帧时间点见报告中的 `comparison_frames`（帧号除以 `fps`）。未提供人工标注时，预览按基线下颌和唇部曲线筛选候选，优先覆盖 `b/p/m`。每条对白最多选一个音素，若不足五条，报告会记录缺额。

## 看结果

- `Saved/AILipSync/ClosurePilot/<run>/closure_summary.json`：有效样本、划分、跳过原因、留出集核心帧的控制分组统计，以及发生模拟改动的帧上预测与「完全不改」的 MAE。有效样本不足 30 条或任一集合没有改动帧时，只产出数据和缺口报告。
- 每条有效样本保存 `native_original.json`、`native_script.json`、`native_delta.json`；试训成功时另有 `closure_model.json`、留出集的 `native_model.json`。JSON 导出 23 条允许修正的原生曲线，其他 UE 曲线逐键保留。
- `closure_preview_result.json` 列出至多五条对白的原版、人工修正版和模型版的 Sequencer 路径。打开 Taro 关卡，在 `/Game/AILipSync/Generated/ClosurePilot` 播放三版，使用同一个镜头、音频和时间轴。失败详见 `export.log` / `preview.log` 和每条 QA bundle。

输入、逐帧数据和 UE 对照资产只在本机处理，运行目录和对照资产目录已配置 Git 忽略。公开语料训练的权重可以单独随仓库分发，保留来源和许可信息；模拟标签的试训权重不用于生产。

## 导出对比图和视频

准备含 `comparison_frames` 和 `closure_preview_result.json` 的 60 fps QA 批次。关闭同一项目的编辑器实例，在项目根目录运行以下命令；将 `$work` 改为目标批次。逐帧文件写入该批次新建的 `closure_video_frames`；完成后生成 `manifest.json`。

```powershell
$work = 'Saved/AILipSync/ClosurePilot/closure_visual'
$editor = 'C:/Program Files/Epic Games/UE_5.5/Engine/Binaries/Win64/UnrealEditor-Cmd.exe'
$capture = (Resolve-Path 'Tools/LipSyncQA/ue_capture_review.py').Path
$env:AILIPSYNC_QA_WORK = (Resolve-Path $work).Path
$env:AILIPSYNC_CLOSURE_CAPTURE = 'video'
$env:AILIPSYNC_QA_QUIT = '1'
& $editor (Resolve-Path 'AILipSync.uproject').Path /Game/AILipSync/Demo/L_LipSyncDemo -RenderOffscreen -EnablePlugins=SequencerScripting "-ExecutePythonScript=$capture" -Unattended -NoSplash -NoP4 -NoAnalytics -DDC=AILipSyncClosureLocal -NoZenAutoLaunch
uv run --with pillow --with imageio-ffmpeg python Tools/LipSyncQA/closure_video.py --work $work --output-dir "$work/closure-videos"
```

每组选中的预览样本各导出一个独立的 `taro-closure-01.mp4`、`taro-closure-02.mp4` 等（最多五组），仅以 0.5 倍速播放，三栏共用同一音轨。目标目录不能包含同名文件。发布视频前需确认配音授权；仓库示例仅包含 FLEURS 公开录音片段。

只需对比图时，将上面的 `AILIPSYNC_CLOSURE_CAPTURE` 设为 `1`，运行 UE 截取闭唇帧和窗外对照帧，再用 `uv run --with pillow python Tools/LipSyncQA/closure_comparison.py --work $work --output "$work/closure-comparison.png"` 拼图。
