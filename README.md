# AI Lip Sync · Unreal Engine 5.5

将录制的配音烘焙为 UE 角色面部动画，适用于剧情对白、NPC 语音和过场动画。推理仅在编辑器中本地执行；游戏直接播放烘焙后的动画资产，无需加载模型。

## 快速开始

1. **播放样例（无需模型）。** 在已安装 UE 5.5 的 Windows 上运行 `OpenDemo.cmd`，打开 `L_LipSyncDemo`。在内容浏览器的 `AILipSync/Demo/Sample` 中打开 `LS_Starter`，并在 Sequencer 中播放。
2. **生成口型动画。** 配置本地推理依赖后，在样例关卡的工具栏中选择 **AI Lip Sync**。角色使用 **面部映射资产** → `DA_MetaHumanFaceMap`，音频资产使用 `SW_Starter`，保留默认参数并选择 **生成并预览**。
3. **检查音画同步。** 在 [Sequencer](Docs/images/sequencer-tracks.png) 中对照音轨检查开口、闭唇和停顿。生成的资产位于 `/Game/AILipSync/Generated`，再次生成不会覆盖已有资产。没有匹配的角色或摄像机时，仅生成动画资产，需手动保存。

**本地推理依赖**：[Audio2Face-3D SDK 源码](https://github.com/NVIDIA/Audio2Face-3D-SDK)（配合[本项目的命令行适配器](Tools/Audio2FaceCli/)）、[Claire v2.3.1 模型](https://huggingface.co/nvidia/Audio2Face-3D-v2.3.1-Claire)、[CUDA](https://developer.nvidia.com/cuda-downloads) 和 [TensorRT](https://developer.nvidia.com/tensorrt)。模型和运行库不随仓库分发；仅播放样例无需安装。

![UE 工具栏中的 AI Lip Sync 入口](Docs/images/toolbar-entry.png)

## 口型推理与动画烘焙

Claire 根据配音预测参考人脸的几何变形，并由求解器将变形转换为下颌张开、闭唇等动作的权重。Claire 推理不使用台词文本、UE 目标角色或摄像机。

![总览：配音、模型配置和可选表演参数进入本地 Audio2Face，输出逐帧 ARKit 52 JSON；UE 再按目标角色映射并烘焙动画](Docs/images/workflow.svg)

### 输入

- **配音**：本地 WAV 必须为 **16 kHz、单声道、16 位 PCM**。使用 UE 的单声道或立体声 **Sound Wave** 时，插件生成符合规格的临时 WAV，不修改原资产。
- **模型配置**：`model.json` 指向 Claire 的 TensorRT 引擎、参考脸数据和求解数据。模型计算在本机 NVIDIA GPU 上运行。
- **表演参数（可选）**：情绪权重范围为 0–1，可混合，由作者为整段配音指定。上半脸与下半脸的动作幅度和平滑强度可分别调节。

### 推理流程

#### 1. 逐帧提取音频上下文

程序将 PCM 样本转换为浮点波形。对每个动画时刻 `t`，Claire 读取以该时刻为中心的 **8,320 个采样点（0.52 秒）**。相邻输出帧相隔约 16.7 毫秒，因此音频窗口大幅重叠。0.52 秒表示单帧推理的音频上下文长度，60 fps 表示动画输出帧率。

![相邻两帧各读取 0.52 秒的声音，窗口中心相隔约 16.7 毫秒](Docs/images/claire-audio-window.svg)

#### 2. 预测并重建参考人脸

Claire 采用基于 Wav2Vec 2.0（CNN / Transformer）的回归模型，从波形提取声学特征，并结合预设情绪预测窗口中心时刻的参考人脸形状。该过程不需要转录文本。皮肤和舌头的变形以 **PCA 系数** 表示。

> **PCA（主成分分析）**用一组基础变形表示复杂的面部变化。每个系数表示对应变形的方向和幅度，不直接对应开口、闭唇等动作。

SDK 根据 `model_data.npz` 中的基础变形与预测系数，重建参考人脸顶点相对中性形状的位移，并应用皮肤动作的幅度和平滑参数。此阶段不涉及 UE 目标角色。

![Claire 由音频和情绪预测 PCA 系数；SDK 用系数叠加基础变形，把中性参考脸还原成当前帧的形状](Docs/images/claire-face-reconstruction.svg)

#### 3. 求解 BlendShape 权重

**BlendShape** 定义一组预设动作对应的网格顶点位移。求解器为下颌张开、闭唇等动作分配权重，使加权组合尽可能接近重建的参考人脸。同一帧可以同时应用多个动作通道。

![BlendShape Solver 将多项预设动作加权叠加，与预测脸型比较，得出该帧的动作权重；图中数字为示意](Docs/images/blendshape-fitting.svg)

本项目按动作名将权重映射至 ARKit 52 通道，并限制在 0–1。缺失的可选通道以 0 填充；若缺少 `jawOpen`、`mouthClose`、`mouthFunnel` 或 `mouthPucker`，则中止生成并报告错误。

原理参考：[NVIDIA SDK：回归模型](https://github.com/NVIDIA/Audio2Face-3D-SDK/blob/1ca0f02535ed774f5dbcd724a31cd486368dc783/docs/README.md#regression-based-animation) · [NVIDIA SDK：BlendShape 求解器](https://github.com/NVIDIA/Audio2Face-3D-SDK/blob/1ca0f02535ed774f5dbcd724a31cd486368dc783/docs/README.md#blendshape-executors)。

### 推理输出与 UE 资产

推理程序输出 **60 fps 的曲线 JSON**（`ailipsync.arkit52.v1`）。`channels` 列出动作通道，`frames` 每行按通道顺序记录 52 个动作强度权重。第 `i` 帧从 0 编号，对应 `i / 60` 秒。下表为四秒样例的三个通道，数值保留两位小数。

| 时间 | `jawOpen` 下颌张开 | `mouthClose` 闭唇 | `mouthPucker` 双唇收拢 |
| --- | ---: | ---: | ---: |
| 1.50 秒 | 0.37 | 0.00 | 0.00 |
| 1.75 秒 | 0.00 | 0.13 | 0.28 |
| 2.50 秒 | 0.26 | 0.03 | 0.04 |

JSON 是中间格式。插件将权重映射到目标角色的 Morph Target 或 MetaHuman 面部控制曲线，并烘焙为 `AnimSequence`。当关卡包含匹配的角色和摄像机时，插件同时生成含面部动画、原始音轨和镜头的 `Level Sequence`。

## 目标角色接入

将 [AILipSyncPlugin](Plugins/AILipSyncPlugin/) 复制到目标 UE 5.5 项目的 `Plugins/`，启用并编译。

- **52 个 Morph Target 与 ARKit 通道逐一同名**：选择 **骨骼网格体**。
- **名称不一致或仅需部分通道**：创建 **面部映射资产**（`AILipSyncRigMap`），设置 **Target Mesh** 和 **Channels**。
- **MetaHuman**：在面部映射资产中指定面部网格，将 **Face Pose Asset** 设为使用同一 Skeleton 的 `mh_arkit_mapping_pose`，无需配置 **Channels**。

如已有 ARKit 52 JSON，可在内容浏览器中右键单击网格体或映射资产，选择 **AI Lip Sync → Import ARKit 52 Curves…**，直接烘焙动画而无需推理。普通话对白的验证流程见[中文口型质检手册](Tools/LipSyncQA/README.md)。

## Taro 普通话闭唇修正

### 应用场景与角色适配

关键剧情的对白特写更容易暴露双唇音的闭合偏差。以 Taro 为例，下颌开度接近零时，抬唇和唇缘拉伸仍可能留下唇缝，因此需要在目标角色的面部绑定上校准。对配音声线稳定的角色，可将历史配音与动画师验收过的曲线配对训练，将局部修正经验复用于新对白，目标是减少重复返修并保留原有表演。

### 1. 数据集构建

1. **选取录音。** 从 [Google FLEURS 普通话 `cmn_hans_cn/dev`](https://huggingface.co/datasets/google/fleurs/tree/d7c758a6dceecd54a98cac43404d3d576e721f07) 抽取 50 条录音（Conneau 等，2022，[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)），排除已有质检样本及重复台词。本轮使用公开语料，未使用角色专属配音。
2. **构建监督样本。** 使用 Claire v2.3.1 从配音生成 60 fps ARKit 曲线，UE 将其映射为 Taro 原生控制；[MFA 强制对齐](#mfa-强制对齐原理)提供 `b/p/m` 的起始时间。人工修正曲线由脚本按人工设定的规则生成，标签来源记为 `synthetic`。规则在闭唇窗口内限制下颌开度、增强唇部靠拢，并衰减抬唇和唇缘拉伸等动作；两侧最多各设两帧过渡，修正范围外沿用原曲线。每帧的监督目标为**人工修正曲线减去原始曲线**。
3. **划分训练与评估。** 保留 42 条包含有效闭唇窗口的录音，按音频指纹和台词分组，划分为 34 条训练样本和 8 条留出样本。

### 2. 训练方法

闭唇修正采用**监督学习：独立训练多输出岭回归**，未执行监督微调（SFT）。预训练的 **NVIDIA Audio2Face-3D Claire v2.3.1** 仅负责生成原始口型，MFA 负责音素对齐，两者的参数均保持固定。修正模型的系数直接从训练样本求解，无需加载预训练修正权重。

对闭唇窗口及过渡范围内的每帧构造 29 维输入特征，以 23 条原生曲线的改变量作为标签。对低频音素加权，用 NumPy 求解带 L2 正则的最小二乘问题，得到 `29 × 23` 的系数矩阵。应用时用同一特征计算改变量，经约束后叠加至原始曲线。

![闭唇修正训练：将原生曲线和对齐信息构成输入特征，拟合人工修正相对原版的改变量，导出岭回归系数矩阵。](Docs/images/closure-training-workflow.svg)

### 同帧对照与留出评估

下图从左到右为五条未参与训练的样本：「把」「巴」「派」「片」「美」，覆盖 `b/p/m`。上半部分为闭唇帧，下半部分为修正窗口外的开口对照帧。每个时间点按 Claire 原版、人工修正、模型修正从上到下排列，使用同一音轨和镜头。

![五列双唇音的 UE 同帧对照：上半部分为闭唇帧，下半部分为窗外对照帧。](Docs/images/taro-closure-comparison.png)

[播放五组 UE 对照视频（MP4，21 秒）](Docs/videos/taro-closure-comparison.mp4)。视频按与上图相同的顺序播放「把」「巴」「派」「片」「美」。每组先以原速播放，再以 0.5 倍速回放，三栏共用同一音轨。音轨取自前述 FLEURS 数据集（CC BY 4.0），片段经过截取与变速。

**结论：** 图中五组样本的模型修正与人工修正接近，修正窗口外保留原有开口动作。在人工修正改动的 154 个留出帧上（每帧 23 条曲线），以人工修正曲线为参考，原版的平均绝对误差（MAE）为 0.132475，模型版为 0.000097。该指标衡量对规则目标的拟合程度；整句表演自然度与固定声线训练的收益仍需独立验证。

### 模型文件与复用

仓库随附 [`taro_mandarin_closure.json`](Tools/LipSyncQA/Models/taro_mandarin_closure.json)，保存线性模型系数及其输入、输出约定。

| 字段 | 含义 |
| --- | --- |
| `schema`、`rig` | 格式标识 `ailipsync.taro_closure.ridge`；适用的 Taro 网格、Pose Asset 与帧率（60 fps）。 |
| `feature_order`、`all_features_envelope_weighted` | 常数、当前帧的 23 条控制值、`b/p/m` 三维编码、窗内位置、过渡权重，共 29 维。全部特征乘以当前帧的窗口权重。 |
| `channels`、`coefficients` | 23 条输出控制曲线的顺序，以及 `29 × 23` 系数矩阵。矩阵每一行对应一个输入特征，每一列对应一个曲线改变量。 |
| `teacher`、`label_source`、`ridge`、`phone_fit_weights` | 脚本目标及窗口参数、标签来源（`synthetic`）、岭回归正则系数和音素样本权重。 |
| `source`、`split_assignments` | 语料来源与逐条训练／留出划分。 |

可直接加载权重处理新配音。在已激活 MFA 环境的 PowerShell 中，从项目根目录运行：

```powershell
.\Tools\LipSyncQA\run_closure_pilot.ps1 -WavDir 'D:\StudioAudio\WAV' -Manifest 'D:\StudioAudio\lines.json' -Model '.\Tools\LipSyncQA\Models\taro_mandarin_closure.json'
```

已有对齐数据可按[试跑手册](Tools/LipSyncQA/CLOSURE_PILOT.md)复用；三种对照序列的资产路径见 `closure_preview_result.json`。权重仅适用于匹配的 Taro 面部网格、Pose Asset 和帧率，不改变默认的 Claire 生成流程。

### MFA 强制对齐原理

MFA（Montreal Forced Aligner，蒙特利尔强制对齐工具）将录音与已知台词对齐，输出词与音素的起止时间，供闭唇窗口定位使用。

![MFA 强制对齐示意：录音生成声学特征，台词经发音词典生成约束路径，解码将两者对齐为词与音素区间。](Docs/images/mfa-forced-alignment.svg)

录音经分帧提取 MFCC 等声学特征，台词则由发音词典扩展为受词序约束的候选发音与停顿路径。解码器结合 GMM-HMM 声学模型的评分，选择与录音最匹配的状态路径，并将边界转换为 TextGrid 或 JSON 中的时间区间。录音与台词不符、发音偏离词典或音质较差时，边界精度可能下降。

本项目使用 **MFA 3.4.5**、[普通话声学模型 v3.0.0](https://github.com/MontrealCorpusTools/mfa-models/releases/tag/acoustic-mandarin_mfa-v3.0.0) 和[普通话（中国）词典 v3.0.0](https://github.com/MontrealCorpusTools/mfa-models/releases/tag/dictionary-mandarin_china_mfa-v3.0.0)。[调用入口](Tools/LipSyncQA/lipsync_qa.py#L312) 配对 WAV 和分词后的 `.lab` 文本，调用 `mfa align` 导出 JSON。[`read_mfa`](Tools/LipSyncQA/lipsync_qa.py#L218) 从 `words` 和 `phones` 层读取区间，将音素 `p / pʰ / m` 对应到拼音声母 `b / p / m`；[`detect`](Tools/LipSyncQA/lipsync_qa.py#L245) 据此确定闭唇评估窗口。

| 处理阶段 | MFA 3.4.5 上游实现 |
| --- | --- |
| 命令入口和流程调度 | [`align_corpus_cli`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/command_line/align.py#L112-L152) 创建预训练对齐器、运行并导出 |
| 音频特征 | [`generate_features`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/corpus/acoustic_corpus.py#L353-L375) 提取并处理 MFCC 等特征 |
| 台词约束和声学搜索 | [`CompileTrainGraphsFunction`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/alignment/multiprocessing.py#L383) 编译约束图，[`AlignFunction`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/alignment/multiprocessing.py#L576) 调用 Kalpy 的 GMM 对齐器 |
| 对齐主流程和导出 | [`CorpusAligner.align`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/alignment/base.py#L244-L290) 收集区间，[JSON 分支](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/textgrid.py#L611-L628) 写出 `[start, end, label]` |
