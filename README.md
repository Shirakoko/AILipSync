# AI Lip Sync：基于 NVIDIA Audio2Face-3D Claire 的 MetaHuman 口型生成

**[网页版 README](https://ailipsync-shirakoko.vercel.app/)**

在 UE 5.5 中将配音烘焙为 MetaHuman 或自定义角色的面部动画，适用于剧情对白、NPC 语音和过场动画。模型推理在编辑器内本地运行，游戏端直接播放烘焙后的动画资产。

## 实际项目效果

同一句原声、同一个 Rex 正脸镜头，在纯黑背景上从左到右对比中性、愤怒（100%）、喜悦（100%）和喘息（100%）。四版均由 Sequencer 临时生成，Rex 的自定义映射同时驱动眉眼和嘴部，可看到压眉、抬眉和嘴角变化。[打开情绪对比视频（MP4，4.2 秒）](Docs/videos/project-lipsync-demo.mp4)

<video controls playsinline preload="none" width="768" height="224" src="./Docs/videos/project-lipsync-demo.mp4"></video>

## 快速开始

1. **播放预烘焙样例。** 在装有 UE 5.5 的 Windows 上运行 `OpenDemo.cmd`，打开 `L_LipSyncDemo`。自定义 UE 安装路径可通过 `UE55_ROOT` 指定。首次启动若提示编译模块，安装 Visual Studio 2022 的 C++ 游戏开发工具链（可导入 [`.vsconfig`](.vsconfig)）。在内容浏览器的 `AILipSync/Demo/Sample` 中打开 `LS_Starter`，在 Sequencer 中播放。
2. **生成口型动画。** 完成下方[本地推理配置](#本地推理配置)后，打开任意编辑器关卡（也可以是空关卡），在工具栏点击 **AI Lip Sync**，打开 **AI 口型** 面板。

   ![UE 工具栏中的 AI Lip Sync 入口](Docs/images/toolbar-entry.png)

   在 **角色** 中选择 **面部映射资产**，从资产下拉列表选择 `DA_MetaHumanFaceMap`。

   ![在角色资产列表中选择 DA_MetaHumanFaceMap](Docs/images/generation-pick-face-map.png)

   展开 **音频资产**，搜索并选择 `SW_Starter`。保留默认参数，点击面板底部的 **生成并预览**。

   ![在音频资产列表中搜索并选择 SW_Starter](Docs/images/generation-pick-audio.png)

3. **检查音画同步。** 在 **Sequencer** 中沿时间轴播放或拖动播放头，对照音轨检查开口、闭唇和停顿。每次在动画序列目录下创建独立命名的资产，默认是 `/Game/AILipSync/Generated`（`Content/AILipSync/Generated`）。可在 **AI 口型** 面板的 **动画序列目录**，或 **项目设置 → 插件 → AI Lip Sync** 中修改。Sequencer 临时生成所选的骨骼网格体、相机和灯光，不需要在关卡里摆放 Actor，也不会永久添加它们。若选择的是面部网格，预览仅显示该网格，不会自动拼装角色的身体、头发或服装。

   ![Sequencer 时间轴中的镜头画面、音频波形和 Face 轨道](Docs/images/sequencer-tracks.png)

### 本地推理配置

1. 安装 [CUDA](https://developer.nvidia.com/cuda-downloads) 和 [TensorRT](https://developer.nvidia.com/tensorrt)，按 [NVIDIA 构建说明](https://github.com/NVIDIA/Audio2Face-3D-SDK#building-audio2x-sdk) 编译 Audio2X SDK。把 CUDA 放到 `ThirdParty/CUDA-12.9`，TensorRT 放到 `ThirdParty/TensorRT-10.13.3.9`。插件启动推理程序时会把这两个目录加进该进程的搜索路径，因此从 Visual Studio 启动编辑器时不必再改 PATH。自定义位置可在 **项目设置 → 插件 → AI Lip Sync** 中填写 **CUDA 目录** 和 **TensorRT 目录**（可以是安装根目录，也可以直接指向 `bin` 或 `lib`）。以下命令从项目根目录运行；将 `AUDIO2X_SDK_DIR` 指向已构建、包含 `include/`、`lib/`、`bin/` 的 `audio2x-sdk` 目录。编译结果写入插件目录 `Plugins/AILipSyncPlugin/ThirdParty/Win64/`。

   ```powershell
   cmake -S Tools/Audio2FaceCli -B ThirdParty/RunnerBuild -G "Visual Studio 17 2022" -A x64 "-DAUDIO2X_SDK_DIR=D:/NVIDIA/audio2x-sdk"
   cmake --build ThirdParty/RunnerBuild --config Release
   ```

2. 在 **AI 口型** 面板点击 **准备模型…**，选择一个目录（默认 `ThirdParty/Models/Claire`）。插件会从 [Claire v2.3.1](https://huggingface.co/nvidia/Audio2Face-3D-v2.3.1-Claire) 下载 `model.json`、`network.onnx` 和配套数据，并写好 **后端程序** 与 **模型路径或标识**。已有的完整文件会跳过。`network.trt` 仍需按 SDK 的模型准备步骤（`gen_testdata.bat`）在本机生成，并放在同一目录；没有该文件时面板会说明还差这一步。
3. 用 `OpenDemo.cmd --check` 检查 CUDA、TensorRT、推理程序和 `network.trt`。`OpenDemo.cmd` 与 [`Tools/OpenEditor.ps1`](Tools/OpenEditor.ps1) 仍会把默认运行库放进编辑器进程的 PATH；推理本身不依赖这次启动方式。`-Cuda` 和 `-TensorRt` 可指定自定义运行库目录。

## 口型推理与动画烘焙

Claire 直接从配音波形和表演参数预测 NVIDIA 参考网格的面部形变。SDK 求解逐帧 BlendShape 权重，CLI 将权重映射为 ARKit 52 并写入 JSON，UE 按目标角色的面部绑定烘焙动画。

![口型生成流程：PCA 系数预测、参考网格重建、BlendShape 权重求解、ARKit 52 通道映射与 UE 动画烘焙。](Docs/images/workflow.svg)

### 输入

- **配音**：Audio2Face 需要 **16 kHz、单声道、16 位 PCM**。浏览本地 WAV，或选择单声道、立体声 **Sound Wave** 时，插件会自动转换后再推理，源文件保持不变。
- **模型配置**：`model.json` 指定 Claire 的 TensorRT 引擎、参考网格和求解数据。推理在本机 NVIDIA GPU 上运行。
- **表演参数（可选）**：可为整段配音混合多种情绪（各权重为 0–1），并分别调节上、下半脸的动作幅度和平滑强度。

### 推理流程

#### 1. 逐帧提取音频上下文

程序将 PCM 样本转换为浮点波形。Claire 以输出帧的时刻为中心读取 **8,320 个采样点（0.52 秒）**。输出为 60 fps，相邻帧的音频窗口中心相隔约 16.7 毫秒。

![相邻两帧各读取 0.52 秒的声音，窗口中心相隔约 16.7 毫秒](Docs/images/claire-audio-window.svg)

#### 2. PCA 系数预测与参考网格重建

Claire 采用基于 Wav2Vec 2.0（CNN / Transformer）的回归模型，从波形提取声学特征，结合输入情绪预测当前帧皮肤与舌头形变的 **PCA 系数**。

> **PCA（主成分分析）**以一组变形基表示面部形变；PCA 系数是组合这些变形基的权重。

SDK 根据 `model_data.npz` 中的变形基和预测系数重建参考网格相对中性形状的顶点位移，并应用皮肤形变的幅度和平滑参数。

![Claire 根据音频和情绪预测 PCA 系数；SDK 对变形基加权求和，重建当前帧的参考网格。](Docs/images/claire-face-reconstruction.svg)

#### 3. BlendShape 权重求解

**BlendShape（混合形状）**记录同一拓扑下从中性形状到预设形状的逐顶点位移，UE 将这类形变存为 **Morph Target**。例如 `jawOpen = 0.5` 表示应用该形状 50% 的顶点位移。

同一帧可叠加多个形状：`顶点位置 = 中性位置 + Σ(权重 × 对应顶点位移)`。

SDK 在 NVIDIA 参考网格上求解逐帧权重，使预设 BlendShape 的加权结果接近重建的顶点位移。

![上排展示 jawOpen 在不同权重下的顶点位移；下排展示 SDK 在参考网格上拟合多个 BlendShape 的权重。](Docs/images/blendshape-fitting.svg)

原理参考：[NVIDIA SDK：回归模型](https://github.com/NVIDIA/Audio2Face-3D-SDK/blob/1ca0f02535ed774f5dbcd724a31cd486368dc783/docs/README.md#regression-based-animation) · [NVIDIA SDK：BlendShape 求解器](https://github.com/NVIDIA/Audio2Face-3D-SDK/blob/1ca0f02535ed774f5dbcd724a31cd486368dc783/docs/README.md#blendshape-executors)。

### ARKit 52 通道映射与序列化

[CLI](Tools/Audio2FaceCli/main.cpp#L310) 按动作名将 SDK 输出映射到 ARKit 52 通道，并将权重限制在 `[0, 1]`。缺失的可选通道以 0 填充；若缺少 `jawOpen`、`mouthClose`、`mouthFunnel` 或 `mouthPucker`，则中止生成并报告错误。

CLI 输出 **60 fps 曲线 JSON**（`ailipsync.arkit52.v1`）。`channels` 定义 52 个通道的顺序，`frames` 按此顺序记录逐帧权重。帧号从 0 开始，第 `i` 帧对应 `i / 60` 秒。下表列出四秒样例的三个通道。

| 时间 | `jawOpen` 下颌张开 | `mouthClose` 闭唇 | `mouthPucker` 双唇收拢 |
| --- | ---: | ---: | ---: |
| 1.50 秒 | 0.37 | 0.00 | 0.00 |
| 1.75 秒 | 0.00 | 0.13 | 0.28 |
| 2.50 秒 | 0.26 | 0.03 | 0.04 |

### 角色曲线映射与动画烘焙

[UE 插件](Plugins/AILipSyncPlugin/Source/AILipSyncEditor/Private/AILipSyncBake.cpp#L230) 将 ARKit 权重逐帧映射为目标曲线。直接映射模式支持同名 Morph Target 或显式配置的目标曲线。Taro 使用 `DA_MetaHumanFaceMap` 指定面部网格与 `mh_arkit_mapping_pose`，由 Pose Asset 将 ARKit 权重转换为 MetaHuman 原生 `CTRL_expressions_*` 控制值。一个 ARKit 通道可驱动多条控制曲线。

插件将映射结果写为浮点关键帧，生成绑定目标面部 `Skeleton` 的 `AnimSequence`。播放时，MetaHuman RigLogic 根据原生控制曲线驱动面部变形。插件同时生成包含动画、音轨和镜头的 `Level Sequence`，角色网格、相机和灯光由序列在预览时临时生成。

**跨角色复用。** ARKit 52 JSON 提供动作权重，面部绑定和形变由目标角色提供。更换角色或绑定时，可用同一份 JSON 重新映射并烘焙。下面是 [Taro 与 Ada 的同帧对照](#跨角色重映射案例taro--ada)。

## 目标角色接入

将 [AILipSyncPlugin](Plugins/AILipSyncPlugin/) 复制到目标 UE 5.5 项目的 `Plugins/`，启用并编译。推理程序位于插件的 `ThirdParty/Win64/`。在目标项目的 **AI 口型** 面板中下载 Claire 模型，并准备本机的 CUDA、TensorRT 与 `network.trt`。

- **52 个 Morph Target 与 ARKit 通道逐一同名**：选择 **骨骼网格体**。
- **自定义通道名称或仅映射部分通道**：创建 **面部映射资产**（`AILipSyncRigMap`），设置 **Target Mesh** 和 **Channels**。不需要补齐 52 个 Morph Target，见[非 MetaHuman 接入示例](#非-metahuman-接入示例morphismo)。
- **MetaHuman**：在面部映射资产中指定面部网格，将 **Face Pose Asset** 设为与网格使用同一 Skeleton 的 `mh_arkit_mapping_pose`，**Channels** 可留空。

![ARKit 52 的三种角色映射路径及 UE 中的面部映射资产配置示例](Docs/images/arkit52-mapping.svg)

已有 ARKit 52 JSON 时，在内容浏览器中右键单击网格体或映射资产，选择 **AI Lip Sync → Import ARKit 52 Curves…** 直接烘焙。普通话对白的质检流程见[中文口型质检手册](Tools/LipSyncQA/README.md)。

### 非 MetaHuman 接入示例：Morphismo

**不用补齐 52 个 Morph Target，也不用为每个角色写代码。**

Morphismo 有 **65 个自定义 Morph Target**，与 ARKit 52 无同名目标。复用 Taro/Ada 的同一份 JSON，手工映射以下三条，即可在 UE 播放时驱动形变。演示只验证部分映射，不代表完整口型。

| ARKit 通道 | Morphismo 形变 |
| --- | --- |
| `jawOpen` | `Jaw_Rotate_D` |
| `mouthFunnel` | `Mouth_Pucker_Open`（近似） |
| `mouthPucker` | `Mouth_Pucker` |

[打开 Morphismo 三通道驱动演示 MP4](Docs/videos/morphismo-partial-remap.mp4)

<video controls playsinline preload="none" width="768" src="./Docs/videos/morphismo-partial-remap.mp4"></video>

角色：Pixol3d 的 [Morphismo Free Character](https://www.fab.com/listings/9cf1f58f-e0ad-4010-978f-afa53fdc1ae9)（[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)），转为 FBX 后在 UE 中以灰模拍摄。音轨同下方 Taro/Ada 案例。

## 跨角色重映射案例：Taro & Ada

用 **同一段配音、同一份 60 fps ARKit 52 JSON** 分别为 Taro 和 Ada 烘焙动画。两个 MetaHuman 共享面部 Skeleton 和 `mh_arkit_mapping_pose`，但使用各自的面部网格和 RigLogic DNA。两份 AnimSequence 各生成 **274 条原生控制曲线**，不用为第二个角色重新推理。这个案例验证的是共享面部绑定的 MetaHuman，不涵盖异构骨架。

两个角色使用相同的镜头、光照和时间轴，并按静止头部位置对齐。视频共用一条音轨；横图从左到右是下颌开度、圆唇与噘唇、拉伸与抿唇三组对比，每组的左右角色为同一时刻。

[打开双角色高清对比 MP4](Docs/videos/taro-ada-retarget-stable.mp4)

<video controls playsinline preload="none" width="768" src="./Docs/videos/taro-ada-retarget-stable.mp4"></video>

[![Taro 和 Ada 的六个同帧口型横向对比](Docs/images/taro-ada-retarget-wide-stable.png)](Docs/images/taro-ada-retarget-wide-stable.png)

音轨：[Google FLEURS 普通话](https://huggingface.co/datasets/google/fleurs/tree/d7c758a6dceecd54a98cac43404d3d576e721f07)（Conneau 等，2022，[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)），样本 `23635824633470203`，转码并与双画面合成。Ada 的蓝图与原始 `Hair_S_Coil` Groom 来自 UE 5.5 MetaHumans 示例工程。[复现步骤](Tools/LipSyncQA/README.md#taro--ada-跨角色对照)。

## Taro 普通话闭唇修正

闭唇修正是 Taro 的后处理，在 Claire 推理和 UE 曲线映射之后执行。修正版另存为对照资产，保留原动画和默认的 **生成并预览** 流程。

### 应用场景与角色适配

在 Taro 的对白特写中，下颌接近闭合时，抬唇和唇缘拉伸仍可能留下可见唇缝，修正需在目标角色的面部绑定上校准。在游戏开发流程中，对于声线稳定的自机重要角色，可用历史配音和动画师验收过的曲线训练角色专用模型，将局部修正复用于新对白。

### 1. 数据集构建

1. **选取录音。** 从公开的 [Google FLEURS 普通话 `cmn_hans_cn/dev`](https://huggingface.co/datasets/google/fleurs/tree/d7c758a6dceecd54a98cac43404d3d576e721f07) 抽取 50 条录音（Conneau 等，2022，[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)），排除已有质检样本及重复台词。
2. **构建监督样本。** Claire v2.3.1 生成 60 fps ARKit 曲线，UE 将其映射到 Taro 原生控制曲线，[MFA 强制对齐](#mfa-强制对齐原理)定位 `b/p/m` 起音。脚本按人工设定的规则生成修正曲线：限制下颌开度、增强唇部靠拢、衰减抬唇和唇缘拉伸。监督标签为**逐帧修正值减去原始值**，来源记为 `synthetic`。
3. **划分训练与测试。** 保留 42 条包含有效闭唇窗口的录音，按音频指纹和台词分组。**训练集：34 条录音、487 帧**，用于拟合模型。**留出测试集：8 条录音**，在脚本实际改动的 **154 帧**上计算误差。

#### 修正窗口

修正覆盖 `b/p/m` 起音附近的连续帧。以 MFA 给出的起音为基准，[核心窗口](Tools/LipSyncQA/closure_pilot.py#L283)向前取最多 25 ms，向后取 35 ms 与音素时长的 35% 中较小者。前后各加最多 2 帧过渡，修正权重最晚在音素结束时归零；窗外保留原曲线。

以 60 fps 计，本轮 92 个有效闭唇事件的核心窗口为 **2～4 帧**，含过渡覆盖 **4～8 帧**，以 **7 帧**最常见。下方对照中的「把」覆盖第 272～278 帧，核心为第 274～276 帧。

### 2. 训练方法

闭唇修正采用独立训练的**多输出岭回归**，系数直接从监督样本求解。**NVIDIA Audio2Face-3D Claire v2.3.1** 与 MFA 保持预训练参数，分别负责生成原始口型和对齐音素。

对修正范围内的每帧提取 29 维特征，以 23 条口部和下颌原生曲线的改变量作为标签。对低频音素加权后，用 NumPy 求解带 L2 正则的最小二乘问题，得到 `29 × 23` 的系数矩阵。推理时根据当前帧的控制值和窗口信息计算改变量，经约束后叠加到原曲线上。

![闭唇修正训练：用原生曲线和对齐信息构造输入特征，拟合脚本修正版相对原版的改变量，导出岭回归系数矩阵。](Docs/images/closure-training-workflow.svg)

#### 岭回归选型依据

- **局部残差预测。** 脚本主要按比例衰减控制值、按阈值增强唇部靠拢，适合用线性模型拟合。
- **样本规模与特征相关性。** 训练录音较少，相邻帧存在相关性，下颌与抬唇等控制值也可能联动。[实现](Tools/LipSyncQA/closure_pilot.py#L575) 采用 L2 正则化（`λ = 0.001`）约束回归系数，提高求解稳定性。
- **推理可复现。** 系数保存为 JSON，推理可在 CPU 上执行。窗口规则限定修正范围，后处理规则约束改动方向和幅度。

本实验衡量模型对脚本目标的拟合程度。模型相对直接应用规则、无正则回归或神经网络的效果，需在相同条件下另行比较；实际表演质量需由动画师验收。

### 同帧对照与留出评估

下图从左到右为「把」「巴」「派」「片」「美」，覆盖 `b/p/m`。「派」和「美」取自留出测试集，其余三条取自[原口型筛查基准](Tools/LipSyncQA/BENCHMARK.md)。这五条用于定性展示，误差按留出测试集统计。

图的上半部分为闭唇帧，下半部分为窗外开口帧。各组从上到下为 Claire 原版、脚本修正版（图中「人工修正」）和模型修正版，使用同一音轨和镜头。

![五列双唇音的 UE 同帧对照：上半部分为闭唇帧，下半部分为窗外对照帧。](Docs/images/taro-closure-comparison.png)

#### 五组独立对照视频

每段时长 2.8 秒，以 0.5 倍速播放。三栏共用同一段经截取和变速的 FLEURS 音轨（CC BY 4.0）。各段均提供 MP4 链接。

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

**结果：** 五组对照中，模型版接近脚本修正版，并保留窗外开口动作。留出测试集以脚本修正版为参照，在 **154 个改动帧**（每帧 23 条曲线）上，原版与模型版的平均绝对误差（MAE）分别为 `0.132475` 和 `0.000097`。整句表演自然度与固定声线训练的收益需另行评估。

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

已有对齐数据可按[试跑手册](Tools/LipSyncQA/CLOSURE_PILOT.md)复用，对照序列的资产路径见 `closure_preview_result.json`。加载权重时，Taro 面部网格、Pose Asset 和帧率须与模型配置匹配。

### MFA 强制对齐原理

MFA（Montreal Forced Aligner，蒙特利尔强制对齐工具）将录音与台词对齐，输出词和音素的起止时间，用于定位闭唇窗口。

![MFA 强制对齐示意：录音生成声学特征，台词经发音词典生成约束路径，解码将两者对齐为词与音素区间。](Docs/images/mfa-forced-alignment.svg)

MFA 分帧提取 MFCC 等声学特征，并用发音词典将台词展开为符合词序的候选发音和停顿路径。解码器依据 GMM-HMM 声学评分选择最匹配的状态路径，将边界导出为 TextGrid 或 JSON 中的时间区间。台词出入、发音偏差和录音质量问题均可能降低对齐精度。

本项目使用 **MFA 3.4.5**、[普通话声学模型 v3.0.0](https://github.com/MontrealCorpusTools/mfa-models/releases/tag/acoustic-mandarin_mfa-v3.0.0) 和[普通话（中国）词典 v3.0.0](https://github.com/MontrealCorpusTools/mfa-models/releases/tag/dictionary-mandarin_china_mfa-v3.0.0)。[调用入口](Tools/LipSyncQA/lipsync_qa.py#L312) 配对 WAV 和分词后的 `.lab` 文本，调用 `mfa align` 导出 JSON。[`read_mfa`](Tools/LipSyncQA/lipsync_qa.py#L218) 从 `words` 和 `phones` 层读取区间，将音素 `p / pʰ / m` 对应到拼音声母 `b / p / m`；[`detect`](Tools/LipSyncQA/lipsync_qa.py#L245) 据此确定闭唇评估窗口。

| 处理阶段 | MFA 3.4.5 上游实现 |
| --- | --- |
| 命令入口和流程调度 | [`align_corpus_cli`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/command_line/align.py#L112-L152) 创建预训练对齐器、运行并导出 |
| 音频特征 | [`generate_features`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/corpus/acoustic_corpus.py#L353-L375) 提取并处理 MFCC 等特征 |
| 台词约束和声学搜索 | [`CompileTrainGraphsFunction`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/alignment/multiprocessing.py#L383) 编译约束图，[`AlignFunction`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/alignment/multiprocessing.py#L576) 调用 Kalpy 的 GMM 对齐器 |
| 对齐主流程和导出 | [`CorpusAligner.align`](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/alignment/base.py#L244-L290) 收集区间，[JSON 分支](https://github.com/MontrealCorpusTools/Montreal-Forced-Aligner/blob/247aef6778419cb21b52e90793d53ae21c22034c/montreal_forced_aligner/textgrid.py#L611-L628) 写出 `[start, end, label]` |
