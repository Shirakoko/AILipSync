# AILipSyncPlugin · UE 5.5

面向 3D 游戏角色的离线口型工具。作者在 UE 编辑器中把音频对应的面部曲线烘焙成普通的 `UAnimSequence`，游戏项目可在 Sequencer 或动画蓝图里播放生成的资产，不需要在运行时加载推理模型。插件可以单独复制到其他 UE 5.5 项目的 `Plugins/` 下。

```text
WAV → 本地 Audio2Face 推理进程 → ARKit 52 JSON → 角色映射 → UE Animation Sequence
                                 已有 JSON ──┘
```

## 直接运行 Taro Demo

双击工程根目录的 `OpenDemo.cmd`。本机的默认启动关卡是 `/Game/AILipSync/Demo/L_LipSyncDemo`，已经放置了 Epic 官方 UE 5.5 MetaHuman **Taro**。

- 点顶部工具栏 **Play Lip Sync Sample**，播放已保存的四秒样例；不需要运行 AI 推理。
- 点 **Generate & Preview** 打开生成面板（默认勾选 **使用当前 MetaHuman 演示角色**）。从 **Window → AI Lip Sync** 进入时可手动勾选；此时不用选 `Taro_FaceMesh` 或面部映射资产。
- 在 **音频资产** 搜索并选择自带的 `SW_Starter`（`/Game/AILipSync/Demo/Sample`），或用 **浏览 WAV…** 选 16 kHz、单声道 PCM16 WAV。第一次可保留默认参数；想对比表情时，再把 **喜悦** 设为 0.5、其余情绪保持默认。
- 在面板里点 **生成并预览** 启动本机 GPU 推理。成功后自动打开并播放 Sequencer；面板可继续调参重跑。新结果保存在 `/Game/AILipSync/Demo/Generated`，不会覆盖样例或上一版。生成的动画资产记录输入 WAV 的 MD5、模型标识和参数快照。编辑器工具栏较窄时，入口按钮可能在右侧的 **»** 中。
- 首次打开如果显示 **Preparing Shaders**，等编译完成后再检查头发和皮肤材质。

角色来源：[Epic 官方 Fab MetaHumans](https://www.fab.com/listings/0281d63e-71f7-4e07-a344-5fa721ac4d35) 的 UE 5.5 样例。使用 UE 资产迁移功能保留了依赖和原始路径，没有改写下载的样例工程。

## 用 Visual Studio 2022 编译和启动

打开 `AILipSync.sln`，选择 **Development Editor | Win64**。如果未默认选中启动项目，在解决方案资源管理器中右键 **Games → AILipSync**，选 **设为启动项目**。先关闭已运行的 AILipSync 编辑器，再按 **Ctrl+Shift+B** 编译，按 **F5** 调试启动或 **Ctrl+F5** 无调试启动。

本机生成的 `Intermediate/ProjectFiles/AILipSync.vcxproj.user` 已配置编辑器启动参数及 CUDA/TensorRT 路径。若清理了 `Intermediate`，先用 UE 5.5 的 Build.bat 编译工程以重建临时目标，再用 UnrealBuildTool 的 `-ProjectFiles -Game -2022 -CurrentPlatform -IncludeTempTargets -NoPrograms` 重新生成解决方案；之后在项目属性的 **调试 → 环境** 中恢复：

```text
PATH=$(SolutionDir)ThirdParty\CUDA-12.9\bin;$(SolutionDir)ThirdParty\TensorRT-10.13.3.9\lib;$(PATH)
```

## 给自己的角色生成口型

1. 双击 `OpenDemo.cmd` 启动 UE 5.5。打开 **Window → AI Lip Sync**；也可在内容浏览器右键角色 **Skeletal Mesh** 或 `AILipSyncRigMap` → **AI Lip Sync → Open AI Lip Sync…**，自动带入选中的目标。
2. 如果角色有全套 ARKit 同名 Morph Target，直接选 **骨骼网格体**。否则选 **面部映射资产**：在该 Data Asset 中设置 **Target Mesh**，并填写 **Channels**，或给兼容的 MetaHuman 脸部设置 **Face Pose Asset**。
3. 在 **音频资产** 选择已导入的 Sound Wave（单声道或立体声），工具会用临时 WAV 自动转换为 16 kHz 单声道 PCM16，不改原资产。不导入音频也可以点 **浏览 WAV…**，直接选已符合格式的本地 WAV。两种方式任选一种。
4. 调整 Claire 的情绪通道（0–1，可混合，整段音频使用同一组权重）；展开 **高级面部参数** 可调上脸／下脸的幅度与平滑。**重置参数** 恢复模型默认值，保留已选角色和音频。
5. 点 **生成并预览**。普通角色的动画生成在 `/Game/AILipSync`，自动打开 Animation Sequence 编辑器预览，重复生成不会覆盖旧资产。检查后保存新动画及任何被修改的 Skeleton。普通角色预览只播动画；如需音画同步，将原音频和生成动画从同一时间点放入 Sequencer。

后端参数在面板的 **后端设置…**，也可通过 **Edit → Project Settings → Plugins → AI Lip Sync** 打开，其中可设置本地 EXE、模型路径和超时时间。改动后关闭再重开生成面板。内容浏览器右键的 **Import ARKit 52 Curves…** 可跳过模型导入已有 JSON；**Quick Generate from WAV (Defaults)…** 保留了不调参的快捷生成入口，也适用于没有实现参数描述的旧后端。

直接模式要求整套 52 个 Morph Target；命名加前缀、通道不全或通过 AnimGraph 消费曲线时，使用显式映射。映射允许有意省略通道；无效或重复目标会报错。普通 Morph Target 目标必须存在于 Mesh，`AnimationCurve` 目标必须已登记在 Skeleton 且有下游脸部逻辑消费，否则曲线不会自己驱动模型。

## 一次性建立 MetaHuman Demo

如果要在一个尚未接入角色的 UE 项目中复现，先通过 Epic 账号获取免费的 **UE 5.5** 版。不能将 5.6 版或以上保存的资产降级复制进 5.5。

1. 在 UE 5.5 中打开下载的样例。找到要用的完整角色蓝图（例如 MetaHumans 目录中的 `BP_...`），通过 **Asset Actions → Migrate** 迁移到本工程的 `Content`，保留资产依赖和相对路径。如果依赖列表没有匹配脸部 Skeleton 的 `mh_arkit_mapping_pose`，也迁移该 Pose Asset 及其依赖。若 Unreal 提示关闭的官方角色插件依赖，按样例工程启用它们并重启。
2. 双击本工程的 `OpenDemo.cmd`。在内容浏览器右键迁入的角色蓝图，选 **AI Lip Sync → Create MetaHuman Lip Sync Demo…**。工具会校验角色、Pose Asset 和本地推理，创建并保存近景关卡、角色、灯光，以及带音频的四秒样例。全部保存成功后才会设为默认启动关卡。
3. 在 Demo 关卡的顶部工具栏，点 **Play Lip Sync Sample** 播放已烘焙样例；点 **Generate & Preview** 选择音频，等待生成后自动从头播放。每次生成在 `/Game/AILipSync/Demo/Generated` 另存动画和 Level Sequence；使用 **音频资产** 时直接引用原资产，使用磁盘 WAV 时才会导入一份音频。

Demo 用同一脸部 Skeleton 的 ARKit Pose Asset 转换到原生 `CTRL_expressions_*` 曲线；Sequencer 驱动 Face 组件，保留 RigLogic 后处理。若官方 Pose Asset 没有单独的 `MouthClose` pose，烘焙时把闭唇系数写入四个 `mouthLipsTogether` 控制，避免与 Face AnimBP 的 Live Link / MouthClose 叠加路径重复处理。该角色路线和现有 Morph Target 路线独立。

## 本地 Audio2Face 后端

第一阶段采用 [NVIDIA Audio2Face-3D SDK](https://github.com/NVIDIA/Audio2Face-3D-SDK) 的 Windows 本地推理接口及 [Claire v2.3.1](https://huggingface.co/nvidia/Audio2Face-3D-v2.3.1-Claire) 预训练模型。使用 SDK 的回归模型及 BlendShape Solver，按名称转换为 ARKit 52。不是从顶点输出直接猜权重。[Training Framework](https://github.com/NVIDIA/Audio2Face-3D-training-framework) 留给后续自训或微调。

1. 按 SDK 说明构建 Win64 Release 版本。适配器针对 SDK 提交 `1ca0f02535ed774f5dbcd724a31cd486368dc783`。上游要求 CUDA `>=12.8,<13`（推荐 12.9）及 TensorRT `>=10.13,<11`。生成目录要包含 `include/`、`lib/audio2x.lib` 和 `bin/audio2x.dll`。
2. 下载 Claire 模型及配套的 Solver 数据和模型卡。用 SDK 的 ONNX→TensorRT 转换流程生成模型卡声明的 `network.trt`。Claire v2.3.1 的默认输入形状也可直接按模型卡的 `trt_info.json` 用 `trtexec` 转换。TensorRT 引擎应与本机 GPU、平台和推理环境匹配。
3. 构建、测试本仓库的适配器（从工作区根目录执行，替换示例绝对路径）：

```powershell
cmake -S Tools/Audio2FaceCli -B ThirdParty/RunnerBuild -G "Visual Studio 17 2022" -A x64 -DAUDIO2X_SDK_DIR="C:/path/to/sdk/_build/release/audio2x-sdk"
cmake --build ThirdParty/RunnerBuild --config Release
ffmpeg -i dialogue.wav -ac 1 -ar 16000 -c:a pcm_s16le dialogue_16k.wav
& .\ThirdParty\RunnerBuild\Release\AILipSyncAudio2Face.exe --input dialogue_16k.wav --output clip.json --model "C:/path/to/Claire/model.json"
```

需要把 CUDA 的 `bin` 及 TensorRT 的 DLL 目录加入启动 CLI/UE 进程的 `PATH`，或按各自许可将所需运行库部署到后端路径。CLI 接受单声道、16 kHz、PCM16 WAV，按 60 fps 输出；情绪由作者输入，不做自动识别。用 `AILipSyncAudio2Face.exe --describe-model --model <model.json>` 查看模型通道及默认值。生成时可重复传入 `--emotion <name>=<0–1>`，例如 `--emotion joy=0.6 --emotion cheekiness=0.4`。可选的 `--upper-face-strength` / `--lower-face-strength` 范围为 0–2，`--upper-face-smoothing` / `--lower-face-smoothing` 为 0–0.1 秒。不传新参数时保持原流程。

无同名的可选模型通道置零；额外舌头曲线不冒充 ARKit 通道。**ARKit 52 是交换格式，不承诺每个模型都会合成 52 个非零通道**。接新角色时优先肉眼验证 `jawOpen`、`mouthClose`、圆唇和微笑，尤其是闭唇时下巴仍打开的情况。

更换模型或推理框架时，只需提供遵循 `--input <wav> --output <json> [--model <id-or-path>]` 的本地可执行文件。在成功写完结果后退出 0，错误退出非零（详细日志可写 stdout/stderr）。游戏打包不需要分发后端；如要分发作者工具，分别审核 SDK、模型、CUDA/TensorRT 和角色资产的许可，不要把模型或第三方依赖直接提交到 UE 项目。

## 角色选择

- **Fab 普通 Morph Target 角色**：适合最快做第一次烘焙验收。[Dzib3D Female Base Body 1](https://www.fab.com/listings/7378b98e-f831-4a4b-a4c2-583374fa7227) 商品页声明包含 ARKit 52、UE 5.1.1 工程和 FBX，发行商声称支持更新的 UE 5 版本。是付费候选，未购买、未实测；在 UE 5.5 用工程副本迁移，或通过 FBX 的 **Import Morph Targets** 导入。检查实际通道名、Morph Target 面板和目标 LOD。
- **MetaHuman**：推荐上面的免费 Epic 样例及 Demo 初始化流程。也可导入已授权的 UE 5.5 MetaHuman，给 `AILipSyncRigMap` 选择 Face Skeletal Mesh 及其 ARKit `Face Pose Asset`。可参考 [NVIDIA MetaHuman 面部接入说明](https://docs.nvidia.com/ace/ace-unreal-plugin/latest/ace-unreal-plugin-animation.html) 理解 MouthClose 差异。本地推理、Pose Asset 曲线烘焙和 Sequencer 轨道测试不等于真实角色画面验收。

## 中文口型质检

Taro 演示关卡的 **Generate & Preview → 打开质检预览…** 可直接加载离线报告 `review.qa.json`，不重新推理。报告把中文台词、原始配音和 Claire 的曲线关联起来，按普通话 `b/p/m` 音素给出疑似漏闭唇的 Sequencer 标记。标记是人工复核线索，不自动改动画；没有标记也不等于已经验收。语料准备、离线命令、评测与前后对照见 [中文质检操作手册](Tools/LipSyncQA/README.md)。

## ARKit 52 JSON v1

`schema` 固定为 `ailipsync.arkit52.v1`。整数 `fps` 为 1–120，`channels` 包含每个标准通道恰好一次，名称使用 [共享通道表](Plugins/AILipSyncPlugin/Source/AILipSyncEditor/Public/AILipSyncARKitChannels.inl) 的拼写。列顺序可变，`frames` 中每一行必须与 `channels` 对齐并包含 52 个 0–1 数值。帧数 2–36000，第一帧时间为零，动画长度为 `(帧数 - 1) / fps`；帧间线性插值。

可以用 `python Tools/make_curve_fixture.py Saved/AILipSync/demo.json` 生成一个手工张嘴、闭嘴和噘嘴的测试文件。它不使用音频，也不代表模型效果。

日常回归在 UE 控制台运行 `Automation RunTests AILipSync.Core`。核心测试覆盖 JSON 到动画、MetaHuman 闭唇映射、Sequencer 音画对齐，以及模型参数描述与恢复默认值，不需要 GPU 或模型。

需要测试真实推理时，配置本地 Claire 后端，在启动编辑器时传入 `-AILipSyncTestWav=<语音 WAV 路径>`，再运行 `Automation RunTests AILipSync.Integration`。生成面板需要支持 `--describe-model` 的 CLI；旧后端仍可通过内容浏览器的普通生成入口使用。

在一次性 Taro 工程副本中，可额外传入 `-AILipSyncTestDemoAssets`。这会实际生成并保存两组预览资产，验证二者不互相覆盖、参数元数据正确，并确认情绪差异保留到了 Taro 的 RigLogic 曲线。

本机 CLI 基线：UE 5.5.4；RTX 4070、CUDA 12.9、TensorRT 10.13.3。NVIDIA SDK 的 4 秒 WAV 样例经 Claire 本地推理生成 [240 帧真实曲线](Saved/AILipSync/claire-sample.json)，60 fps，`jawOpen` 峰值约 0.5073。以上曲线是 Taro Demo 样例使用的同一段语音。
