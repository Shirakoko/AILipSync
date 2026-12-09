#pragma once

#include "CoreMinimal.h"

namespace AILipSync
{
    inline constexpr int32 ChannelCount = 52;
    inline constexpr int32 MaxFrames = 36000;

    struct FClip
    {
        int32 Fps = 0;
        TArray<TArray<float>> Frames;
    };

    const TArray<FString>& Channels();
    bool ParseClip(const FString& Json, FClip& Out, FString& Error);
    bool LoadClip(const FString& File, FClip& Out, FString& Error);
}
