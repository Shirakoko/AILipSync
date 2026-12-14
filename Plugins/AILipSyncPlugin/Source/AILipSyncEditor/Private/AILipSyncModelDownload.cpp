#include "AILipSyncBackendPrivate.h"

#include "AILipSyncSettings.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"

#if PLATFORM_WINDOWS
namespace AILipSync
{
namespace
{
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
