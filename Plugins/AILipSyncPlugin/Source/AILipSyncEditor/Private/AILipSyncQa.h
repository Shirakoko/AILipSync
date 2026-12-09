#pragma once

#include "AILipSyncClip.h"

class UMovieScene;

namespace AILipSync
{
    struct FQaIssue
    {
        double Time = 0;
        FString Phone;
        FString Word;
    };

    struct FQaBundle
    {
        FClip Clip;
        FString Wav;
        FString AudioMD5;
        FString CurveMD5;
        FString SampleId;
        FString Transcript;
        TArray<FQaIssue> Issues;
        int32 Unassessed = 0;
        bool bAligned = false;
    };

    bool LoadQaBundle(const FString& ReportPath, FQaBundle& Out, FString& Error);
    void AddQaMarkers(UMovieScene& Scene, const FQaBundle& Bundle);
}
