#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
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

    UPROPERTY(Config, EditAnywhere, Category = "离线推理", meta = (DisplayName = "超时时间（秒）", ClampMin = "1", ClampMax = "3600"))
    int32 TimeoutSeconds = 300;
};
