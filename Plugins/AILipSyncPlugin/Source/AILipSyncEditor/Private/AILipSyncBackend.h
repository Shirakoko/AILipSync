#pragma once

#include "AILipSyncClip.h"

namespace AILipSync
{
    struct FInferenceParameter
    {
        FString Name;
        float Default = 0.f;
        float Value = 0.f;
        float Maximum = 1.f;
    };

    struct FInferenceParameters
    {
        FString ModelId;
        FString ModelPath;
        TArray<FInferenceParameter> Emotions;
        TArray<FInferenceParameter> Skin;
        void ResetValues();
        FString ToJson() const;
    };

    bool DescribeBackend(FInferenceParameters& Parameters, FString& Error);
    bool ParseBackendDescription(const FString& Json, FInferenceParameters& Parameters, FString& Error);
    bool RunBackend(const FString& AudioPath, FClip& Clip, FString& Error,
        const FInferenceParameters* Parameters = nullptr, bool* bWasCancelled = nullptr);
}
