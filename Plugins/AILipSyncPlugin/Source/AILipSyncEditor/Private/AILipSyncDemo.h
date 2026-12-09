#pragma once

#include "CoreMinimal.h"

class ACameraActor;
class UAnimSequence;
class UBlueprint;
class ULevelSequence;
class USkeletalMeshComponent;
class USoundWave;

namespace AILipSync
{
    struct FInferenceParameters;
    struct FQaBundle;
    bool IsDemoLevelOpen();
    bool FocusDemoCamera();
    void RefreshDemoFaceForSequencer();
    bool CanPlayDemoSample();
    void PlayDemoSample();
    void GenerateDemoPreviewFromWav(const FString& Wav);
    bool GenerateAndOpenDemoPreview(const FString& Wav, const FInferenceParameters* Parameters, FString& Error,
        USoundWave* SourceAudio = nullptr);
    ULevelSequence* BuildDemoPreview(const FString& Wav, const FInferenceParameters* Parameters, FString& Error,
        USoundWave* SourceAudio = nullptr);
    ULevelSequence* BuildQaDemoPreview(const FString& ReportPath, FQaBundle& Bundle, FString& Error);
    bool OpenQaDemoPreview(const FString& ReportPath, FQaBundle& Bundle, FString& Error);
    void CreateDemoFromBlueprint(UBlueprint& Blueprint);
    bool ConfigurePreviewSequence(ULevelSequence& Preview, USkeletalMeshComponent& Face,
        ACameraActor& Camera, UAnimSequence& Animation, USoundWave& Audio, FString& Error);
}
