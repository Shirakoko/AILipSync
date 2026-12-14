#pragma once

#include "CoreMinimal.h"

class UAILipSyncRigMap;
class UAnimSequence;
class ULevelSequence;
class USkeletalMesh;
class USoundWave;

namespace AILipSync
{
    constexpr const TCHAR* GeneratedFolder = TEXT("/Game/AILipSync/Generated");

    /** Resolves the Animation Sequence folder from project settings. Empty uses GeneratedFolder. */
    bool ResolveAnimationOutputFolder(FString& OutFolder, FString& Error);

    struct FInferenceParameters;
    struct FQaBundle;

    /** Builds a self-contained Sequencer stage from the target mesh without placing actors in a level. */
    bool ConfigurePreviewSequence(ULevelSequence& Preview, USkeletalMesh& Mesh,
        UAnimSequence& Animation, USoundWave& Audio, FString& Error);
    bool GenerateAndOpenLevelPreview(const FString& Wav, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh,
        FString& Error, const FInferenceParameters* Parameters, USoundWave* SourceAudio = nullptr);
    bool OpenQaPreview(const FString& ReportPath, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh,
        FQaBundle& Bundle, FString& Error);
    ULevelSequence* BuildOpenLevelQaPreview(const FString& ReportPath, FQaBundle& Bundle, FString& Error);
    bool ExportOpenLevelClosureQa(const FString& ReportPath, FString& Error);
    ULevelSequence* BuildOpenLevelClosureQaPreview(const FString& ReportPath, const FString& Variant, FString& Error);
    void RefreshPreviewFace();
}
