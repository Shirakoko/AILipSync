#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "Engine/EngineTypes.h"
#include "AILipSyncSettings.generated.h"

UCLASS(Config = EditorPerProjectUserSettings, meta = (DisplayName = "AI Lip Sync"))
class UAILipSyncSettings : public UDeveloperSettings
{
    GENERATED_BODY()

public:
    virtual FName GetContainerName() const override { return TEXT("Project"); }
    virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

    /** Local executable that accepts --input, --output, and optionally --model. */
    UPROPERTY(Config, EditAnywhere, Category = "离线推理", meta = (DisplayName = "后端程序", FilePathFilter = "exe"))
    FFilePath BackendExecutable;

    /** Optional backend-specific model ID or absolute model path. */
    UPROPERTY(Config, EditAnywhere, Category = "离线推理", meta = (DisplayName = "模型路径或标识"))
    FString Model;

    /** CUDA root, or its bin directory. Empty uses ThirdParty/CUDA-12.9. */
    UPROPERTY(Config, EditAnywhere, Category = "离线推理", meta = (DisplayName = "CUDA 目录"))
    FDirectoryPath CudaDirectory;

    /** TensorRT root, or its lib directory. Empty uses ThirdParty/TensorRT-10.13.3.9. */
    UPROPERTY(Config, EditAnywhere, Category = "离线推理", meta = (DisplayName = "TensorRT 目录"))
    FDirectoryPath TensorRtDirectory;

    UPROPERTY(Config, EditAnywhere, Category = "离线推理", meta = (DisplayName = "超时时间（秒）", ClampMin = "1", ClampMax = "3600"))
    int32 TimeoutSeconds = 300;

    /** Content folder for generated Animation Sequences. Empty uses /Game/AILipSync/Generated. */
    UPROPERTY(Config, EditAnywhere, Category = "生成", meta = (DisplayName = "动画序列目录", ContentDir, ToolTip = "生成的 Animation Sequence 写入此 Content 目录。留空则使用 /Game/AILipSync/Generated（即 Content/AILipSync/Generated）。"))
    FDirectoryPath AnimationSequenceDirectory;

    virtual void PostInitProperties() override
    {
        Super::PostInitProperties();
        if (AnimationSequenceDirectory.Path.IsEmpty())
        {
            AnimationSequenceDirectory.Path = TEXT("/Game/AILipSync/Generated");
        }
    }
};
