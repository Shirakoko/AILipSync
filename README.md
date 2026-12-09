# AI Lip Sync · Unreal Engine 5.5

把已录制的配音烘焙成 UE 角色的面部动画，适合剧情对白、NPC 语音和过场短片。推理只在编辑器里本地运行；游戏直接播放生成的动画资产，不需要模型。

## 快速上手

1. **播放样例，无需模型。** 在装有 UE 5.5 的 Windows 上双击 `OpenDemo.cmd`，打开 `L_LipSyncDemo`。在内容浏览器的 `AILipSync/Demo/Sample` 双击 `LS_Starter`，再点 Sequencer 播放。
2. **生成一版新动画。** 配好下方的本地推理环境后，保持样例关卡打开，点工具栏 **AI Lip Sync**。角色选 **面部映射资产** → `DA_MetaHumanFaceMap`，音频资产选 `SW_Starter`，保留默认参数，点 **生成并预览**。
3. **检查口型。** 在 [Sequencer](Docs/images/sequencer-tracks.png) 暂停并拖动时间轴，对照音频检查张嘴、闭唇和停顿。产物在 `/Game/AILipSync/Generated`，重跑不会覆盖旧版。关卡里没有匹配角色或摄像机时，只生成动画，需手动保存。

**生成所需的官方资源**：[Audio2Face-3D SDK 源码](https://github.com/NVIDIA/Audio2Face-3D-SDK)（配合[本项目的命令行适配器](Tools/Audio2FaceCli/)）、[Claire v2.3.1 模型](https://huggingface.co/nvidia/Audio2Face-3D-v2.3.1-Claire)、[CUDA](https://developer.nvidia.com/cuda-downloads) 和 [TensorRT](https://developer.nvidia.com/tensorrt)。模型和运行库不随仓库分发；仅播放样例不用安装它们。

![UE 工具栏中的 AI Lip Sync 入口](Docs/images/toolbar-entry.png)

## 推理口型：输入什么，输出什么？

**对模型来说，素材只有配音。** Claire 先预测一张参考脸怎么变形；求解器再把这个形状翻译成「张嘴多少、闭唇多少」等动作。台词文本、UE 角色和摄像机都不是模型的输入。

![总览：配音、模型配置和可选表演参数进入本地 Audio2Face，输出逐帧 ARKit 52 JSON；UE 再按目标角色映射并烘焙动画](Docs/images/workflow.svg)

### 输入

- **配音**：本地 WAV 必须是 **16 kHz、单声道、16 位 PCM**。选 UE 里的单声道或立体声 **Sound Wave** 时，插件会生成符合格式的临时 WAV，不修改原资产。
- **模型配置**：`model.json` 指向 Claire 的 TensorRT 引擎、参考脸数据和求解数据。模型计算在本机 NVIDIA GPU 上运行。
- **表演参数（可选）**：情绪权重为 0–1，可混合，同一组值用于整段配音，由作者指定而非自动识别。上脸、下脸还可分别调节动作幅度和平滑程度。

### 模型怎么从声音算出口型？

#### 1. 给每帧一段声音上下文

程序把 PCM 采样转为浮点波形。对于动画时刻 `t`，Claire 读取以 `t` 为中心的 **8,320 个采样点（0.52 秒）**。相邻两帧只相隔约 16.7 毫秒，音频窗口大部分重叠。**0.52 秒是模型听到的范围，60 fps 是动画的输出频率。**

![相邻两帧各读取 0.52 秒的声音，窗口中心相隔约 16.7 毫秒](Docs/images/claire-audio-window.svg)

#### 2. 预测并还原参考脸

Claire 从波形提取声音特征，并结合给定情绪预测窗口中心的脸型。它是基于 Wav2Vec 2.0（CNN / Transformer）的回归模型，不需要先转成字幕。皮肤和舌头的变形先用一组 **PCA 系数** 表示。

> **注：什么是 PCA 系数？** PCA（主成分分析）把复杂的脸部变形归纳成一组基础变形。系数表示每种变形叠加多少，正负表示方向；它们不是「张嘴」或「闭唇」的动作权重。

SDK 用 `model_data.npz` 中的基础变形和这些系数，还原参考脸各顶点相对于中性表情的位移，并在这个阶段处理皮肤的幅度和平滑。这里变形的是**模型自己的参考脸**，不是 UE 角色。

![Claire 由音频和情绪预测 PCA 系数；SDK 用系数叠加基础变形，把中性参考脸还原成当前帧的形状](Docs/images/claire-face-reconstruction.svg)

#### 3. 把脸型拆成可用的动作

一个 **BlendShape** 是一套预设：某个动作拉满时，各顶点会移动多少。求解器用不同权重叠加下颌张开、闭唇等动作，找出最接近上一步参考脸的组合。同一帧可以同时有张下颌和闭唇的权重，不是每帧只能选一种口型。

![BlendShape Solver 将多项预设动作加权叠加，与预测脸型比较，得出该帧的动作权重；图中数字为示意](Docs/images/blendshape-fitting.svg)

项目再把这些权重按动作名整理成 ARKit 52，并限制在 0–1。缺少的可选动作填 0；如果缺少 `jawOpen`、`mouthClose`、`mouthFunnel`、`mouthPucker` 中任意一个，则报错。

原理参考：[NVIDIA SDK：回归模型](https://github.com/NVIDIA/Audio2Face-3D-SDK/blob/1ca0f02535ed774f5dbcd724a31cd486368dc783/docs/README.md#regression-based-animation) · [NVIDIA SDK：BlendShape 求解器](https://github.com/NVIDIA/Audio2Face-3D-SDK/blob/1ca0f02535ed774f5dbcd724a31cd486368dc783/docs/README.md#blendshape-executors)。

### 输出和 UE 资产的关系

推理程序输出 **60 fps 的 JSON**（`ailipsync.arkit52.v1`）。`channels` 是动作名，`frames` 每行有 52 个按同一顺序排列的权重；第 `i` 行对应 `i / 60` 秒，从 0 开始。这些数是动作强度，不是角度或概率。以下是四秒样例的三个通道（四舍五入）：

| 时间 | `jawOpen` 下颌张开 | `mouthClose` 闭唇 | `mouthPucker` 噘嘴 |
| --- | ---: | ---: | ---: |
| 1.50 秒 | 0.37 | 0.00 | 0.00 |
| 1.75 秒 | 0.00 | 0.13 | 0.28 |
| 2.50 秒 | 0.26 | 0.03 | 0.04 |

**JSON 是中间文件，UE 动画才是成品。** 插件把动作映射到目标角色的 Morph Target 或 MetaHuman 面部控制曲线，烘焙为 `AnimSequence`。当前关卡里有匹配角色和摄像机时，还会生成带口型、原声和镜头的 `Level Sequence`。

## 接入自己的角色

把 [AILipSyncPlugin](Plugins/AILipSyncPlugin/) 复制到目标 UE 5.5 项目的 `Plugins/`，启用并编译。

- **52 个 Morph Target 都与 ARKit 同名**：直接选 **骨骼网格体**。
- **名称不同或只映射部分动作**：创建 **面部映射资产**（`AILipSyncRigMap`），设置 **Target Mesh** 和 **Channels**。
- **MetaHuman**：在映射资产中选脸部网格，**Face Pose Asset** 指向同一 Skeleton 的 `mh_arkit_mapping_pose`，不用填 **Channels**。

已有 ARKit 52 JSON 时，在内容浏览器右键网格体或映射资产 → **AI Lip Sync → Import ARKit 52 Curves…**，可跳过推理直接烘焙。普通话对白可按[中文口型质检手册](Tools/LipSyncQA/README.md)复核。
