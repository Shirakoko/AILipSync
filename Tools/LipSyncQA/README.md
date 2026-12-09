# 中文口型质检 V1

Claire v2.3.1 还是原有的音频到表情模型。这里新增的是台词与配音的音素对齐、闭唇曲线筛查、可追溯报告，以及在 Taro 的 Sequencer 上复核；不改 Claire，也不自动覆盖动画。

## 快速预览

1. 在 UE 5.5 打开 Taro Demo，点 **Generate & Preview → 打开质检预览…**。
2. 选择一个 `Saved/AILipSync/QA/bundles/<sample_id>/review.qa.json`。保留同目录的 `input.wav` 和 `curves.json`；编辑器会核对两者的 MD5。若还没有这些文件，按下一节生成。
3. 在 Sequencer 上拖到时间轴标记，试听前后并暂停逐帧看唇部。标记只表示在预期闭唇窗覆盖的曲线帧中，下颌持续张开、闭唇系数偏低，不保证角色画面一定漏闭唇。无标记、未对齐和人工验收通过是不同状态。
4. 要做前后对照，在内容浏览器的 `/Game/AILipSync/Demo/Generated/QA` 复制原 `AnimSequence` 和 `LevelSequence`，给两份副本加上 `_Reviewed` 后缀。只在动画副本的 Animation Curves 上调整闭唇相关的 `CTRL_expressions_*` 曲线，在预览序列副本的 Face 动画区段换成新动画。保留原相机、音轨、起始帧和检查标记，切回原序列比较同一个时间窗。原版资产保持不变。

## 生成报告（Windows）

先按项目 README 配好现有的 Claire CLI / CUDA / TensorRT。质检工具默认使用本项目 `ThirdParty` 下的这些路径；外置安装可用 `run --runner`、`--model` 和重复的 `--runtime-dir` 覆盖。以下命令在项目根目录运行。

1. 建立一个 conda-forge 环境，不改 UE 的 Python。激活后验证 `mfa version`。

   ```powershell
   micromamba create -n lipsync-qa -c conda-forge montreal-forced-aligner=3.4.5 "kaldi=5.5.1172=cpu*" pysoundfile scipy
   micromamba activate lipsync-qa
   ```

   也可用 Miniforge 创建和激活同样的环境。将 [Mandarin MFA acoustic v3.0.0](https://github.com/MontrealCorpusTools/mfa-models/releases/tag/acoustic-mandarin_mfa-v3.0.0) 的 `mandarin_mfa.zip` 和 [Mandarin (China) MFA dictionary v3.0.0](https://github.com/MontrealCorpusTools/mfa-models/releases/tag/dictionary-mandarin_china_mfa-v3.0.0) 的 `mandarin_china_mfa.dict` 放入 `ThirdParty/LipSyncQA`；也可通过参数指定。模型和词典是独立的上游资源，使用时保留各自的署名及许可。

2. 准备并运行固定语料集：

   ```powershell
   python Tools/LipSyncQA/lipsync_qa.py prepare
   python Tools/LipSyncQA/lipsync_qa.py run
   python Tools/LipSyncQA/lipsync_qa.py summary
   ```

   `prepare` 下载 [Google FLEURS](https://huggingface.co/datasets/google/fleurs)（Conneau 等，2022）普通话 `cmn_hans_cn/dev` 的固定版本，核对约 217 MB 的压缩包 SHA-256，按录音 ID 确定性抽样、避开重复台词并转换为 16 kHz 单声道 PCM16。原数据为 [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)，数据变更仅包括抽样和音频格式转换。校准/留出是本项目内部划分，不代表说话人互斥。原始语料和派生媒体都写在本机的忽略目录里。

3. 用自己的授权配音，入口不变：

   ```powershell
   python Tools/LipSyncQA/lipsync_qa.py add --work Saved/AILipSync/QA/MyLine --wav .\voice.wav --text "妈妈怕爸爸吗？" --tokens "妈 妈 怕 爸 爸 吗"
   python Tools/LipSyncQA/lipsync_qa.py run --work Saved/AILipSync/QA/MyLine
   ```

   有标点、多音字或词组时，给 `--tokens` 提供按 MFA 词典分隔的词。无法对齐的录音仍可预览曲线，报告记为「无法判定」并保留原因；查看 `alignment.log` 和样本级 `claire.log` 排查失败。后端失败时不会留下旧报告冒充新产出。

## 校准与留出评测

检测窗从音素开始前 40 ms 到音素中点，至少覆盖约 45 ms 对应的采样帧。MFA 的 IPA `p/pʰ/m` 分别对应拼音 `b/p/m`。同一窗内出现闭唇证据即不告警；低下颌开度不算漏闭唇。当前只筛查漏闭唇，不评判完整表演、语言或音画自然度。

- `manifest.json` 记录 8 条校准、16 条留出及其来源；`checklist.json` 只列时间窗口，不含曲线分数或告警。把清单另存为 `labels.json` 后对照角色画面标注：`ok` 有可见闭合、`miss` 窗口内始终有清晰唇缝、`uncertain` 是视角/时间证据不足。不要用告警本身当标签。
- 先标校准集，再运行 `calibrate --labels <labels.json> --output <settings.json>`，按校准集 F0.5 选规则，若缺少任一标签类别则保留默认规则。冻结参数后用 `score --settings <settings.json>` 重算报告，不重跑模型。最后复核留出集，用 `summary --labels <labels.json>` 统计 TP、FP、FN、TN、无法判定、待标注和不确定；无有效分母时指标为 `null`。
- `ue_capture_review.py` 可按盲审清单导出 Taro 静帧，用来和音画预览复核。先用 `AILipSync.Integration.QaPreview` 加 `-AILipSyncTestQaDir=<bundles>` 烘焙测试序列，然后用 UE 的 `-EnablePlugins=SequencerScripting -RenderOffscreen -ExecutePythonScript=<该脚本绝对路径>` 打开 Taro 关卡。脚本只按对齐窗口取帧，将结果写入 `Saved/AILipSync/QA/review_frames`。也可以直接在 UE 按清单逐条复核。

Python 快速回归：`python -m unittest discover -s Tools/LipSyncQA -v`。UE 核心回归：`Automation RunTests AILipSync.Core`。另可使用 `-AILipSyncTestQa=<一份报告路径>` 验证实际资产、音轨和标记。

无模型验收：`python Tools/LipSyncQA/lipsync_qa.py fixture --work Saved/AILipSync/QA/Smoke` 可生成一对静音手工夹具，分别是疑点和人为修改后的曲线。它们验证标记、导入和前后对照流程，不代表中文语音或模型质量。
