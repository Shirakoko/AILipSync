# AI Lip Sync · Unreal Engine 5.5

**[网页版：观看五组 Taro 闭唇对照视频](https://shirakoko.github.io/AILipSync/)** · 每段独立播放，仅保留 0.5 倍速。

将录制的配音烘焙为 UE 角色面部动画，适用于剧情对白、NPC 语音和过场动画。推理仅在编辑器中本地执行；游戏直接播放烘焙后的动画资产，无需加载模型。

## 快速开始

1. **播放样例（无需模型）。** 在已安装 UE 5.5 的 Windows 上运行 `OpenDemo.cmd`，打开 `L_LipSyncDemo`。UE 安装在非默认位置时，先设置 `UE55_ROOT`；首次启动若提示编译项目或插件模块，需安装 Visual Studio 2022 的 C++ 游戏开发工具链（可导入 [`.vsconfig`](.vsconfig)）。在内容浏览器的 `AILipSync/Demo/Sample` 中打开 `LS_Starter`，并在 Sequencer 中播放。
2. **生成口型动画。** 完成下方[本地推理配置](#本地推理配置)后，在样例关卡的工具栏中选择 **AI Lip Sync**。角色使用 **面部映射资产** → `DA_MetaHumanFaceMap`，音频资产使用 `SW_Starter`，保留默认参数并选择 **生成并预览**。
3. **检查音画同步。** 在 [Sequencer](Docs/images/sequencer-tracks.png) 中对照音轨检查开口、闭唇和停顿。生成的资产位于 `/Game/AILipSync/Generated`，再次生成不会覆盖已有资产。没有匹配的角色或摄像机时，仅生成动画资产，需手动保存。

![UE 工具栏中的 AI Lip Sync 入口](Docs/images/toolbar-entry.png)

### 本地推理配置

1. 安装 [CUDA](https://developer.nvidia.com/cuda-downloads) 和 [TensorRT](https://developer.nvidia.com/tensorrt)，按 [NVIDIA 构建说明](https://github.com/NVIDIA/Audio2Face-3D-SDK#building-audio2x-sdk) 编译 Audio2X SDK。本项目默认从 `ThirdParty/CUDA-12.9` 和 `ThirdParty/TensorRT-10.13.3.9` 加载运行库。以下命令从项目根目录运行；将 `AUDIO2X_SDK_DIR` 指向已构建、包含 `include/`、`lib/`、`bin/` 的 `audio2x-sdk` 目录。

   ```powershell
   cmake -S Tools/Audio2FaceCli -B ThirdParty/RunnerBuild -G "Visual Studio 17 2022" -A x64 "-DAUDIO2X_SDK_DIR=D:/NVIDIA/audio2x-sdk"
   cmake --build ThirdParty/RunnerBuild --config Release
   ```

2. 下载 [Claire v2.3.1](https://huggingface.co/nvidia/Audio2Face-3D-v2.3.1-Claire)，按 SDK 的模型准备步骤（`gen_testdata.bat`）生成 TensorRT 引擎。把 Claire 的 `model.json`、`network.trt` 和配置指向的配套文件放入 `ThirdParty/Models/Claire`，保留相对路径。Claire 模型和 NVIDIA 运行库不随仓库分发。
3. 用 `OpenDemo.cmd --check` 检查默认目录，再从 `OpenDemo.cmd` 启动以载入本地运行库。自定义 CUDA 或 TensorRT 目录时，用 [`Tools/OpenEditor.ps1`](Tools/OpenEditor.ps1) 的 `-Cuda`、`-TensorRt` 参数启动；适配器或模型不在默认位置时，在 **项目设置 → 插件 → AI Lip Sync** 中修改 **后端程序** 和 **模型路径或标识**。

## 口型推理与动画烘焙

Claire 根据配音预测的是 **NVIDIA 参考脸的变形**，不是 Taro 的动画。SDK 先把参考脸的顶点位移拆成下颌张开、闭唇等动作的权重；CLI 把这些权重整理为 ARKit 52 JSON；UE 再按目标角色的面部绑定，把权重变成该角色能播放的动画曲线。Claire 推理不使用台词文本、UE 目标角色或摄像机。

![从配音到动画资产：SDK 将参考脸顶点位移求解为动作权重，CLI 输出 ARKit 52 JSON，UE 结合目标角色的面部绑定生成 AnimSequence。](Docs/images/workflow.svg)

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

#### 3. 什么是 BlendShape？SDK 怎么求权重？

**BlendShape（混合形状）** 是同一张网格从中性姿势变到某个预设动作时，各顶点的位移。比如制作一个 `jawOpen`：让同一张脸从放松变成张嘴，记录下唇、下巴等顶点各移动了多少，不增加顶点，也不改变连接关系。UE 里给骨骼网格保存这类形状的资产数据叫 **Morph Target**。

**形状决定怎么动，权重决定动多少。** `jawOpen = 0.5` 表示应用该形状一半的顶点位移，不是张嘴 0.5 度，也不保证换一张脸会张得一样大。同一帧可叠加多个形状：`当前顶点位置 = 中性位置 + Σ(动作权重 × 该动作的顶点位移)`。

SDK 的求解方向正好相反：**已知上一步重建的参考脸，以及参考脸上的预设动作，反求各动作在这一帧的权重**，让加权合成的脸尽量接近重建结果。这一步仍在 NVIDIA 的参考网格上完成。

![上排以同一组顶点展示 jawOpen 在 0、0.5 和 1 的变形；下排展示 SDK 如何在参考脸上反求多个动作的权重。](Docs/images/blendshape-fitting.svg)

原理参考：[NVIDIA SDK：回归模型](https://github.com/NVIDIA/Audio2Face-3D-SDK/blob/1ca0f02535ed774f5dbcd724a31cd486368dc783/docs/README.md#regression-based-animation) · [NVIDIA SDK：BlendShape 求解器](https://github.com/NVIDIA/Audio2Face-3D-SDK/blob/1ca0f02535ed774f5dbcd724a31cd486368dc783/docs/README.md#blendshape-executors)。

### 第一次转换：SDK 动作权重 → ARKit 52 JSON

[项目的 CLI](Tools/Audio2FaceCli/main.cpp#L310) 按动作名将 SDK 求解器的权重对齐到 ARKit 52，并限制在 0–1。缺失的可选通道以 0 填充；若缺少 `jawOpen`、`mouthClose`、`mouthFunnel` 或 `mouthPucker`，则中止生成并报告错误。

输出是 **60 fps 的曲线 JSON**（`ailipsync.arkit52.v1`）。`channels` 列出 52 个动作通道；`frames` 每行按同一顺序保存 52 个权重。第 `i` 帧从 0 编号，对应 `i / 60` 秒。这里传的是**动作名和强度随时间的变化**，不传参考脸顶点、Morph Target 形状或骨骼变换。下表是四秒样例中三个通道的节选。

| 时间 | `jawOpen` 下颌张开 | `mouthClose` 闭唇 | `mouthPucker` 双唇收拢 |
| --- | ---: | ---: | ---: |
| 1.50 秒 | 0.37 | 0.00 | 0.00 |
| 1.75 秒 | 0.00 | 0.13 | 0.28 |
| 2.50 秒 | 0.26 | 0.03 | 0.04 |

### 第二次转换：ARKit 52 权重 → 角色曲线 → UE 动画资产

[UE 插件](Plugins/AILipSyncPlugin/Source/AILipSyncEditor/Private/AILipSyncBake.cpp#L230) 读取 JSON 后逐帧映射。普通角色可把权重写入同名 Morph Target 或显式指定的动画曲线；样例里的 `DA_MetaHumanFaceMap` 则指定 Taro 的面部网格和 `mh_arkit_mapping_pose`。插件用这个 Pose Asset 把一帧的 ARKit 权重组合成 MetaHuman 原生的 `CTRL_expressions_*` 曲线，一个输入动作可以驱动多条控制曲线。

插件把映射后的值写成浮点关键帧，烘焙为绑定目标面部 `Skeleton` 的 `AnimSequence`。播放 Taro 动画时，RigLogic 用这些控制值驱动 Taro 自己的脸。关卡有匹配的角色和摄像机时，插件还会生成包含该动画、原始音轨和镜头的 `Level Sequence`。

**为什么同一份口型数据能用在不同角色上？** ARKit 权重描述的是「做什么、做多强」，目标角色自己的形状或绑定决定「顶点实际怎么动」。两张脸不必有相同的顶点数或拓扑。换成另一套面部绑定时，可复用 JSON 再烘焙，不必重新推理；没有对应面部动作的角色则不能只靠这份 JSON 生成变形。

## 目标角色接入

将 [AILipSyncPlugin](Plugins/AILipSyncPlugin/) 复制到目标 UE 5.5 项目的 `Plugins/`，启用并编译。

- **52 个 Morph Target 与 ARKit 通道逐一同名**：选择 **骨骼网格体**。
- **名称不一致或仅需部分通道**：创建 **面部映射资产**（`AILipSyncRigMap`），设置 **Target Mesh** 和 **Channels**。
- **MetaHuman**：在面部映射资产中指定面部网格，将 **Face Pose Asset** 设为使用同一 Skeleton 的 `mh_arkit_mapping_pose`，无需配置 **Channels**。

如已有 ARKit 52 JSON，可在内容浏览器中右键单击网格体或映射资产，选择 **AI Lip Sync → Import ARKit 52 Curves…**，直接烘焙动画而无需推理。普通话对白的验证流程见[中文口型质检手册](Tools/LipSyncQA/README.md)。

## Taro 普通话闭唇修正

这是 Claire 生成原始口型、UE 映射到 Taro 控制曲线之后的独立 QA 后处理。它不参与默认的 **生成并预览**，也不覆盖已有动画。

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

#### 为什么用岭回归

- **要预测的是局部改变量，不是整句口型。** MFA 已定位 `b/p/m` 的起音，Claire 和 Taro 绑定已给出动作基线。脚本目标主要是按比例衰减现有控制值，或把唇部靠拢值推向阈值；输入里已有当前控制值和窗口信息，适合先用低复杂度的线性模型拟合。
- **录音少，特征又相关。** 训练只有 34 条录音；同一条里的相邻帧并不是独立样本。下颌、抬唇和唇缘曲线也可能一起变化，普通最小二乘容易在相关特征上给出大而互相抵消的系数。[实现](Tools/LipSyncQA/closure_pilot.py#L575) 对系数加 L2 惩罚（`λ = 0.001`），让求解更稳定，同时保留这些协同动作的信息。
- **便于复现和复核。** 系数直接求解并以 JSON 保存，应用时只需在 CPU 做矩阵乘法。过渡、改动方向和幅度限制来自窗口与后处理约束，不是岭回归自动学到的；窗口外不写入改动。

本次对照验证的是模型能否复现脚本目标。未与无正则回归或神经网络做同条件比较，也未证明模型优于直接运行规则或能替代动画师验收。

### 同帧对照与留出评估

下图从左到右为五条未参与训练的样本：「把」「巴」「派」「片」「美」，覆盖 `b/p/m`。上半部分为闭唇帧，下半部分为修正窗口外的开口对照帧。每个时间点按 Claire 原版、人工修正、模型修正从上到下排列，使用同一音轨和镜头。

![五列双唇音的 UE 同帧对照：上半部分为闭唇帧，下半部分为窗外对照帧。](Docs/images/taro-closure-comparison.png)

#### 五组独立对照视频

每段 2.8 秒，仅以 0.5 倍速播放。每段的三栏共用同一音轨；音轨取自前述 FLEURS 数据集（CC BY 4.0），片段经过截取与变速。若预览器不显示播放器，可直接打开对应的 MP4。

**01 · 把 /b/** · [打开 MP4](Docs/videos/taro-closure-01.mp4)

<video controls playsinline preload="none" width="768" src="./Docs/videos/taro-closure-01.mp4"></video>

**02 · 巴 /b/** · [打开 MP4](Docs/videos/taro-closure-02.mp4)

<video controls playsinline preload="none" width="768" src="./Docs/videos/taro-closure-02.mp4"></video>

**03 · 派 /p/** · [打开 MP4](Docs/videos/taro-closure-03.mp4)

<video controls playsinline preload="none" width="768" src="./Docs/videos/taro-closure-03.mp4"></video>

**04 · 片 /p/** · [打开 MP4](Docs/videos/taro-closure-04.mp4)

<video controls playsinline preload="none" width="768" src="./Docs/videos/taro-closure-04.mp4"></video>

**05 · 美 /m/** · [打开 MP4](Docs/videos/taro-closure-05.mp4)

<video controls playsinline preload="none" width="768" src="./Docs/videos/taro-closure-05.mp4"></video>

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
