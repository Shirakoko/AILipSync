#include "AILipSyncBackend.h"

#include "AILipSyncSettings.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"

namespace AILipSync
{
namespace
{
struct FSkinField { const TCHAR* Name; double Maximum; };
constexpr FSkinField SkinFields[] =
{
    {TEXT("upper-face-strength"), 2.0}, {TEXT("lower-face-strength"), 2.0},
    {TEXT("upper-face-smoothing"), double(0.1f)}, {TEXT("lower-face-smoothing"), double(0.1f)},
};

bool IsParameterNumber(double Value, double Maximum)
{
    return FMath::IsFinite(Value) && Value >= 0.0 && Value <= Maximum;
}

bool IsEmotionName(const FString& Name)
{
    if (Name.IsEmpty())
    {
        return false;
    }
    for (TCHAR Ch : Name)
    {
        if (!((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_' || Ch == '-'))
        {
            return false;
        }
    }
    return true;
}
}

void FInferenceParameters::ResetValues()
{
    for (auto* Group : {&Emotions, &Skin})
    {
        for (FInferenceParameter& Parameter : *Group)
        {
            Parameter.Value = Parameter.Default;
        }
    }
}

FString FInferenceParameters::ToJson() const
{
    const auto ToObject = [](const TArray<FInferenceParameter>& Group)
    {
        const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
        for (const FInferenceParameter& Parameter : Group)
        {
            Object->SetNumberField(Parameter.Name, Parameter.Value);
        }
        return Object;
    };
    const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
    Root->SetStringField(TEXT("model"), ModelId);
    Root->SetStringField(TEXT("modelPath"), ModelPath);
    Root->SetObjectField(TEXT("emotions"), ToObject(Emotions));
    Root->SetObjectField(TEXT("skin"), ToObject(Skin));
    FString Json;
    FJsonSerializer::Serialize(Root, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json));
    return Json;
}

bool ParseBackendDescription(const FString& Json, FInferenceParameters& Parameters, FString& Error)
{
    Error = TEXT("Invalid Claire parameter description. Verify the inference executable and model configuration.");
    TSharedPtr<FJsonObject> Root;
    FInferenceParameters Parsed;
    FString Schema;
    const TArray<TSharedPtr<FJsonValue>>* Emotions = nullptr;
    const TSharedPtr<FJsonObject>* Skin = nullptr;
    if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid() ||
        !Root->TryGetStringField(TEXT("schema"), Schema) || Schema != TEXT("ailipsync.claire.parameters.v1") ||
        !Root->TryGetStringField(TEXT("model"), Parsed.ModelId) || Parsed.ModelId.IsEmpty() ||
        !Root->TryGetArrayField(TEXT("emotions"), Emotions) || Emotions->IsEmpty() || Emotions->Num() > 64 ||
        !Root->TryGetObjectField(TEXT("skin"), Skin) || !Skin->IsValid())
    {
        return false;
    }
    TSet<FString> SeenNames;
    for (const TSharedPtr<FJsonValue>& Entry : *Emotions)
    {
        const TSharedPtr<FJsonObject>* Object = nullptr;
        FString Name;
        double Default = 0;
        if (!Entry->TryGetObject(Object) || !Object->IsValid() ||
            !(*Object)->TryGetStringField(TEXT("name"), Name) || !IsEmotionName(Name) || SeenNames.Contains(Name) ||
            !(*Object)->TryGetNumberField(TEXT("default"), Default) || !IsParameterNumber(Default, 1.0))
        {
            return false;
        }
        SeenNames.Add(Name);
        Parsed.Emotions.Add({MoveTemp(Name), float(Default), float(Default)});
    }
    for (const FSkinField& Field : SkinFields)
    {
        double Default = 0;
        if (!(*Skin)->TryGetNumberField(Field.Name, Default) || !IsParameterNumber(Default, Field.Maximum))
        {
            return false;
        }
        Parsed.Skin.Add({Field.Name, float(Default), float(Default), float(Field.Maximum)});
    }
    Parameters = MoveTemp(Parsed);
    Error.Reset();
    return true;
}

#if PLATFORM_WINDOWS
namespace
{
// CreateProc takes a Windows command line, not an argv array. Encode one complete argument.
FString QuoteArg(const FString& Arg)
{
    FString Result = TEXT("\"");
    int32 Slashes = 0;
    for (const TCHAR Ch : Arg)
    {
        if (Ch == TEXT('\\'))
        {
            ++Slashes;
            continue;
        }
        Result += FString::ChrN(Ch == TEXT('"') ? 2 * Slashes + 1 : Slashes, TEXT('\\'));
        Result.AppendChar(Ch);
        Slashes = 0;
    }
    return Result + FString::ChrN(2 * Slashes, TEXT('\\')) + TEXT("\"");
}

FString AbsoluteUnderProject(const FString& Path)
{
    return FPaths::ConvertRelativePathToFull(FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()), Path);
}

FString PluginRunnerPath()
{
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("AILipSyncPlugin"));
    const FString Base = Plugin.IsValid() ? FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir())
        : AbsoluteUnderProject(TEXT("Plugins/AILipSyncPlugin"));
    return Base / TEXT("ThirdParty/Win64/AILipSyncAudio2Face.exe");
}

FString FirstExistingFile(const TArray<FString, TInlineAllocator<3>>& Candidates)
{
    for (const FString& Candidate : Candidates)
    {
        if (!Candidate.IsEmpty() && FPaths::FileExists(Candidate))
        {
            return FPaths::ConvertRelativePathToFull(Candidate);
        }
    }
    return FString();
}

FString ExistingRuntimeDir(const FString& Configured, const TCHAR* DefaultRelativeRoot, const TCHAR* Child)
{
    const FString Root = FPaths::ConvertRelativePathToFull(Configured.IsEmpty()
        ? AbsoluteUnderProject(DefaultRelativeRoot) : AbsoluteUnderProject(Configured));
    const FString Nested = Root / Child;
    if (FPaths::DirectoryExists(Nested))
    {
        return Nested;
    }
    return FPaths::DirectoryExists(Root) ? Root : FString();
}

FString RuntimePathPrefix()
{
    const UAILipSyncSettings* Settings = GetDefault<UAILipSyncSettings>();
    FString Prefix;
    const FString Dirs[] = {
        ExistingRuntimeDir(Settings->CudaDirectory.Path, TEXT("ThirdParty/CUDA-12.9"), TEXT("bin")),
        ExistingRuntimeDir(Settings->TensorRtDirectory.Path, TEXT("ThirdParty/TensorRT-10.13.3.9"), TEXT("lib")),
    };
    for (const FString& Dir : Dirs)
    {
        if (!Dir.IsEmpty())
        {
            Prefix += Dir + TEXT(";");
        }
    }
    return Prefix;
}

struct FScopedRuntimePath
{
    FString Previous;
    bool bActive = false;

    FScopedRuntimePath()
    {
        const FString Prefix = RuntimePathPrefix();
        if (Prefix.IsEmpty())
        {
            return;
        }
        Previous = FPlatformMisc::GetEnvironmentVariable(TEXT("PATH"));
        FPlatformMisc::SetEnvironmentVar(TEXT("PATH"), *(Prefix + Previous));
        bActive = true;
    }

    ~FScopedRuntimePath()
    {
        if (bActive)
        {
            FPlatformMisc::SetEnvironmentVar(TEXT("PATH"), *Previous);
        }
    }

    FScopedRuntimePath(const FScopedRuntimePath&) = delete;
    FScopedRuntimePath& operator=(const FScopedRuntimePath&) = delete;
};

bool ResolveBackend(FString& Exe, FString& Model, FString& Error)
{
    const UAILipSyncSettings* Settings = GetDefault<UAILipSyncSettings>();
    const FString ConfiguredExe = Settings->BackendExecutable.FilePath.IsEmpty()
        ? FString() : AbsoluteUnderProject(Settings->BackendExecutable.FilePath);
    Exe = FirstExistingFile({ConfiguredExe, PluginRunnerPath(),
        AbsoluteUnderProject(TEXT("ThirdParty/RunnerBuild/Release/AILipSyncAudio2Face.exe"))});
    if (Exe.IsEmpty() || !FPaths::GetExtension(Exe).Equals(TEXT("exe"), ESearchCase::IgnoreCase))
    {
        Error = TEXT("找不到推理程序。请编译 Audio2Face CLI，输出位于插件的 ThirdParty/Win64/AILipSyncAudio2Face.exe。也可在项目设置 → 插件 → AI Lip Sync 中指定后端程序。");
        return false;
    }
    if (!Settings->Model.IsEmpty())
    {
        const FString LocalModel = AbsoluteUnderProject(Settings->Model);
        Model = FPaths::FileExists(LocalModel) ? LocalModel : Settings->Model;
    }
    else
    {
        const FString DefaultModel = AbsoluteUnderProject(TEXT("ThirdParty/Models/Claire/model.json"));
        if (FPaths::FileExists(DefaultModel))
        {
            Model = DefaultModel;
        }
    }
    return true;
}

bool MakeOutputPath(FString& Output, FString& Error)
{
    const FString TempDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("AILipSync"));
    if (!IFileManager::Get().DirectoryExists(*TempDir) && !IFileManager::Get().MakeDirectory(*TempDir, true))
    {
        Error = FString::Printf(TEXT("Cannot create backend output directory: %s"), *TempDir);
        return false;
    }
    Output = TempDir / (FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".json"));
    return true;
}

bool LaunchBackend(const FString& Exe, const FString& Args, bool bInference, FString& Error, bool* bWasCancelled)
{
    void* ReadPipe = nullptr;
    void* WritePipe = nullptr;
    if (!FPlatformProcess::CreatePipe(ReadPipe, WritePipe))
    {
        Error = TEXT("Cannot create a pipe for local inference diagnostics.");
        return false;
    }
    const FString WorkingDir = FPaths::GetPath(Exe);
    FProcHandle Process;
    {
        // CreateProcess copies PATH at spawn. Restore the editor environment immediately afterwards.
        const FScopedRuntimePath RuntimePath;
        Process = FPlatformProcess::CreateProc(*Exe, *Args, false, true, true, nullptr, 0,
            *WorkingDir, WritePipe, nullptr, WritePipe);
    }
    if (!Process.IsValid())
    {
        FPlatformProcess::ClosePipe(ReadPipe, WritePipe);
        Error = FString::Printf(TEXT("Could not launch the local inference executable: %s"), *Exe);
        return false;
    }

    FScopedSlowTask Progress(0.0f, NSLOCTEXT("AILipSync", "InferenceProgress", "Generating lip sync locally…"));
    if (bInference && !FApp::IsUnattended())
    {
        Progress.MakeDialog(true);
    }
    const double Deadline = FPlatformTime::Seconds() +
        (bInference ? FMath::Clamp(GetDefault<UAILipSyncSettings>()->TimeoutSeconds, 1, 3600) : 15);
    FString LogTail;
    auto Drain = [&]()
    {
        LogTail += FPlatformProcess::ReadPipe(ReadPipe);
        LogTail.RightInline(4000, EAllowShrinking::No);
    };
    while (FPlatformProcess::IsProcRunning(Process))
    {
        Drain();
        if (bInference)
        {
            Progress.EnterProgressFrame(0.0f);
        }
        const bool bCancelled = bInference && Progress.ShouldCancel();
        if (bCancelled || FPlatformTime::Seconds() >= Deadline)
        {
            Error = bCancelled ? TEXT("Local inference cancelled.") :
                (bInference ? TEXT("Local inference timed out.") : TEXT("Reading the local model parameters timed out."));
            if (bWasCancelled)
            {
                *bWasCancelled = bCancelled;
            }
            FPlatformProcess::TerminateProc(Process, true);
            FPlatformProcess::WaitForProc(Process);
            break;
        }
        FPlatformProcess::Sleep(0.04f);
    }
    Drain();
    int32 ExitCode = -1;
    const bool bHasExitCode = FPlatformProcess::GetProcReturnCode(Process, &ExitCode);
    FPlatformProcess::CloseProc(Process);
    FPlatformProcess::ClosePipe(ReadPipe, WritePipe);

    if (Error.IsEmpty() && (!bHasExitCode || ExitCode != 0))
    {
        if (ExitCode == static_cast<int32>(0xC0000135u) || ExitCode == static_cast<int32>(0xC000007Bu))
        {
            Error = TEXT("找不到 CUDA 或 TensorRT 运行库。请将 CUDA 12.9 放到 ThirdParty/CUDA-12.9，将 TensorRT 10.13 放到 ThirdParty/TensorRT-10.13.3.9，或在项目设置 → 插件 → AI Lip Sync 中填写这两个目录。");
        }
        else
        {
            Error = FString::Printf(TEXT("Local %s failed (exit code %d).\n%s"),
                bInference ? TEXT("inference") : TEXT("model description"), ExitCode, *LogTail);
        }
    }
    return Error.IsEmpty();
}

struct FClaireFile
{
    const TCHAR* Name;
    int64 MinimumBytes;
};

bool RunCurlToFile(const FString& Curl, const FString& Url, const FString& Partial, const FString& WorkDir,
    FScopedSlowTask& Progress, const FText& Status, FString& Error)
{
    void* ReadPipe = nullptr;
    void* WritePipe = nullptr;
    if (!FPlatformProcess::CreatePipe(ReadPipe, WritePipe))
    {
        Error = TEXT("无法创建下载进程的输出管道。");
        return false;
    }
    const FString Args = TEXT("--silent --show-error --location --fail --retry 3 --retry-delay 2 --output ")
        + QuoteArg(Partial) + TEXT(" ") + QuoteArg(Url);
    FProcHandle Process = FPlatformProcess::CreateProc(*Curl, *Args, false, true, true, nullptr, 0,
        *WorkDir, WritePipe, nullptr, WritePipe);
    if (!Process.IsValid())
    {
        FPlatformProcess::ClosePipe(ReadPipe, WritePipe);
        Error = TEXT("无法启动 curl.exe。");
        return false;
    }

    FString LogTail;
    const double Deadline = FPlatformTime::Seconds() + 1800.0;
    while (FPlatformProcess::IsProcRunning(Process))
    {
        LogTail += FPlatformProcess::ReadPipe(ReadPipe);
        LogTail.RightInline(2000, EAllowShrinking::No);
        Progress.EnterProgressFrame(0.f, Status);
        if (Progress.ShouldCancel() || FPlatformTime::Seconds() >= Deadline)
        {
            Error = Progress.ShouldCancel() ? TEXT("已取消模型下载。") : TEXT("模型下载超时。");
            FPlatformProcess::TerminateProc(Process, true);
            FPlatformProcess::WaitForProc(Process);
            break;
        }
        FPlatformProcess::Sleep(0.05f);
    }
    LogTail += FPlatformProcess::ReadPipe(ReadPipe);
    int32 ExitCode = -1;
    const bool bHasExitCode = FPlatformProcess::GetProcReturnCode(Process, &ExitCode);
    FPlatformProcess::CloseProc(Process);
    FPlatformProcess::ClosePipe(ReadPipe, WritePipe);
    if (!Error.IsEmpty())
    {
        IFileManager::Get().Delete(*Partial, false, false, true);
        return false;
    }
    if (!bHasExitCode || ExitCode != 0)
    {
        IFileManager::Get().Delete(*Partial, false, false, true);
        Error = FString::Printf(TEXT("下载失败（curl 退出码 %d）。\n%s"), ExitCode, *LogTail.Right(600));
        return false;
    }
    return true;
}

bool DownloadClaireFiles(const FString& Directory, FString& Message, bool& bEngineReady)
{
    bEngineReady = false;
    const FString Target = FPaths::ConvertRelativePathToFull(Directory);
    if (Target.IsEmpty() || !IFileManager::Get().MakeDirectory(*Target, true))
    {
        Message = TEXT("无法创建模型目录。");
        return false;
    }
    const FString Curl = FPlatformMisc::GetEnvironmentVariable(TEXT("SystemRoot")) / TEXT("System32/curl.exe");
    if (!FPaths::FileExists(Curl))
    {
        Message = TEXT("找不到 Windows 自带的 curl.exe，无法下载 Claire 模型。");
        return false;
    }

    const FClaireFile ClaireFiles[] = {
        {TEXT("model.json"), 32},
        {TEXT("network_info.json"), 32},
        {TEXT("model_config.json"), 32},
        {TEXT("trt_info.json"), 32},
        {TEXT("bs_skin_config.json"), 32},
        {TEXT("bs_tongue_config.json"), 32},
        {TEXT("implicit_emo_db.npz"), 1024},
        {TEXT("bs_tongue.npz"), 1024},
        {TEXT("bs_skin.npz"), 1024 * 1024},
        {TEXT("model_data.npz"), 50ll * 1024 * 1024},
        {TEXT("network.onnx"), 50ll * 1024 * 1024},
    };
    FScopedSlowTask Progress(UE_ARRAY_COUNT(ClaireFiles),
        NSLOCTEXT("AILipSync", "DownloadClaire", "正在下载 Claire v2.3.1…"));
    Progress.MakeDialog(true);
    for (const FClaireFile& File : ClaireFiles)
    {
        if (Progress.ShouldCancel())
        {
            Message = TEXT("已取消模型下载。");
            return false;
        }
        const FString Destination = Target / File.Name;
        const FText Status = FText::Format(
            NSLOCTEXT("AILipSync", "DownloadClaireFile", "正在下载 {0}"), FText::FromString(File.Name));
        Progress.EnterProgressFrame(1.f, Status);
        if (IFileManager::Get().FileSize(*Destination) >= File.MinimumBytes)
        {
            continue;
        }
        const FString Partial = Destination + TEXT(".download");
        const FString Url = FString::Printf(
            TEXT("https://huggingface.co/nvidia/Audio2Face-3D-v2.3.1-Claire/resolve/main/%s?download=true"), File.Name);
        if (!RunCurlToFile(Curl, Url, Partial, Target, Progress, Status, Message))
        {
            return false;
        }
        const int64 Size = IFileManager::Get().FileSize(*Partial);
        if (Size < File.MinimumBytes)
        {
            IFileManager::Get().Delete(*Partial, false, false, true);
            Message = FString::Printf(TEXT("下载的 %s 不完整（%s 字节）。"), File.Name, *LexToString(Size));
            return false;
        }
        if (!IFileManager::Get().Move(*Destination, *Partial, true, true))
        {
            Message = FString::Printf(TEXT("无法保存 %s。"), File.Name);
            return false;
        }
    }

    FString ModelJson;
    const FString ModelPath = Target / TEXT("model.json");
    if (!FFileHelper::LoadFileToString(ModelJson, *ModelPath) || !ModelJson.Contains(TEXT("\"networkPath\"")))
    {
        Message = TEXT("下载结果里的 model.json 不是 Claire 回归模型配置。");
        return false;
    }

    UAILipSyncSettings* Settings = GetMutableDefault<UAILipSyncSettings>();
    Settings->Model = ModelPath;
    const FString Runner = PluginRunnerPath();
    if (FPaths::FileExists(Runner))
    {
        Settings->BackendExecutable.FilePath = Runner;
    }
    Settings->SaveConfig();
    bEngineReady = FPaths::FileExists(Target / TEXT("network.trt"));
    if (bEngineReady)
    {
        Message.Reset();
    }
    else if (FPaths::FileExists(Runner))
    {
        Message = FString::Printf(TEXT("模型文件已下载到 %s，并已写入后端设置。还需要用 TensorRT 在该目录生成 network.trt，放在 model.json 旁边后才能推理。"), *Target);
    }
    else
    {
        Message = FString::Printf(TEXT("模型文件已下载到 %s，并已写入模型路径。推理程序尚未编译到插件的 ThirdParty/Win64。另外需要用 TensorRT 在该目录生成 network.trt 后才能推理。"), *Target);
    }
    return true;
}
}
#endif

bool PrepareClaireModel(const FString& Directory, FString& Message, bool& bEngineReady)
{
    bEngineReady = false;
#if PLATFORM_WINDOWS
    return DownloadClaireFiles(Directory, Message, bEngineReady);
#else
    (void)Directory;
    Message = TEXT("下载 Claire 模型目前仅支持 Win64。");
    return false;
#endif
}

bool DescribeBackend(FInferenceParameters& Parameters, FString& Error)
{
    Error.Reset();
#if PLATFORM_WINDOWS
    FString Exe, Model, Output, Json;
    if (!ResolveBackend(Exe, Model, Error))
    {
        return false;
    }
    if (!FPaths::FileExists(Model))
    {
        Error = TEXT("找不到 Claire 的 model.json。请在 AI 口型面板点击「准备模型…」，或在项目设置中填写模型路径。");
        return false;
    }
    if (!MakeOutputPath(Output, Error))
    {
        return false;
    }
    bool bOk = LaunchBackend(Exe, TEXT("--describe-model --model ") + QuoteArg(Model) +
        TEXT(" --output ") + QuoteArg(Output), false, Error, nullptr);
    if (bOk)
    {
        if (!FFileHelper::LoadFileToString(Json, *Output))
        {
            Error = TEXT("The local executable did not return a model description. Rebuild the Audio2Face CLI.");
            bOk = false;
        }
        else
        {
            bOk = ParseBackendDescription(Json, Parameters, Error);
            if (bOk)
            {
                Parameters.ModelPath = MoveTemp(Model);
            }
        }
    }
    IFileManager::Get().Delete(*Output, false, false, true);
    return bOk;
#else
    Error = TEXT("Local Claire parameters are currently supported on Win64.");
    return false;
#endif
}

bool RunBackend(const FString& AudioPath, FClip& Clip, FString& Error, const FInferenceParameters* Parameters, bool* bWasCancelled)
{
    Error.Reset();
    if (bWasCancelled)
    {
        *bWasCancelled = false;
    }
#if PLATFORM_WINDOWS
    if (!FPaths::GetExtension(AudioPath).Equals(TEXT("wav"), ESearchCase::IgnoreCase) || !FPaths::FileExists(AudioPath))
    {
        Error = TEXT("Select an existing WAV file.");
        return false;
    }
    FString Exe, Model, Output;
    if (!ResolveBackend(Exe, Model, Error) || !MakeOutputPath(Output, Error))
    {
        return false;
    }
    if (Parameters && Parameters->ModelPath != Model)
    {
        Error = TEXT("后端设置已变更，面板正在重新读取模型参数。请稍后再生成。");
        return false;
    }
    FString Args = TEXT("--input ") + QuoteArg(FPaths::ConvertRelativePathToFull(AudioPath)) +
        TEXT(" --output ") + QuoteArg(Output);
    if (!Model.IsEmpty())
    {
        Args += TEXT(" --model ") + QuoteArg(Model);
    }
    const auto Format = [](float Value) { return FString::Printf(TEXT("%.9g"), double(Value)); };
    if (Parameters)
    {
        const bool bUseEmotion = Parameters->Emotions.ContainsByPredicate(
            [](const FInferenceParameter& Item) { return Item.Value != 0.f || Item.Default != 0.f; });
        for (const FInferenceParameter& Emotion : Parameters->Emotions)
        {
            if (bUseEmotion)
            {
                Args += TEXT(" --emotion ") + QuoteArg(Emotion.Name + TEXT("=") + Format(Emotion.Value));
            }
        }
        for (const FInferenceParameter& Item : Parameters->Skin)
        {
            if (Item.Value != Item.Default)
            {
                Args += TEXT(" --") + Item.Name + TEXT(" ") + Format(Item.Value);
            }
        }
    }
    const bool bOk = LaunchBackend(Exe, Args, true, Error, bWasCancelled) && LoadClip(Output, Clip, Error);
    IFileManager::Get().Delete(*Output, false, false, true);
    return bOk;
#else
    Error = TEXT("Launching the local inference backend is currently supported on Win64. JSON import is still available.");
    return false;
#endif
}
}
