#pragma once

#include "CoreMinimal.h"

class ACameraActor;
class UAILipSyncRigMap;
class UAnimSequence;
class ULevelSequence;
class USkeletalMesh;
class USkeletalMeshComponent;
class USoundWave;

namespace AILipSync
{
    constexpr const TCHAR* GeneratedFolder = TEXT("/Game/AILipSync/Generated");

    /** Resolves the Animation Sequence folder from project settings. Empty uses GeneratedFolder. */
    bool ResolveAnimationOutputFolder(FString& OutFolder, FString& Error);

    struct FInferenceParameters;
    struct FQaBundle;

    struct FLevelStage
    {
        USkeletalMeshComponent* Face = nullptr;
        ACameraActor* Camera = nullptr;
    };

    enum class ELevelStageResult : uint8
    {
        Ready,
        Absent,
        Ambiguous
    };

    ELevelStageResult FindLevelStage(const USkeletalMesh& Mesh, FLevelStage& Out, FString& Error);
    bool ConfigurePreviewSequence(ULevelSequence& Preview, USkeletalMeshComponent& Face,
        ACameraActor& Camera, UAnimSequence& Animation, USoundWave& Audio, FString& Error);
    bool GenerateAndOpenLevelPreview(const FString& Wav, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh,
        FString& Error, const FInferenceParameters* Parameters, USoundWave* SourceAudio = nullptr);
    bool OpenQaPreview(const FString& ReportPath, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh,
        FQaBundle& Bundle, FString& Error);
    ULevelSequence* BuildOpenLevelQaPreview(const FString& ReportPath, FQaBundle& Bundle, FString& Error);
    bool ExportOpenLevelClosureQa(const FString& ReportPath, FString& Error);
    ULevelSequence* BuildOpenLevelClosureQaPreview(const FString& ReportPath, const FString& Variant, FString& Error);
    void RefreshPreviewFace();
}
