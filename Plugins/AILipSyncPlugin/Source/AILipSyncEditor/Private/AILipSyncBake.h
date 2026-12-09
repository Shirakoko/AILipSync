#pragma once

#include "AILipSyncClip.h"
#include "AILipSyncRigMap.h"

class UAnimSequence;
class UPoseAsset;

namespace AILipSync
{
    struct FBinding
    {
        int32 SourceIndex;
        FAILipSyncCurveBinding Destination;
    };

    bool ResolveRig(USkeletalMesh& Mesh, const UAILipSyncRigMap* Map, TArray<FBinding>& Out, FString& Error);
    bool ValidateRig(USkeletalMesh& Mesh, const UAILipSyncRigMap* Map, FString& Error);
    bool WriteCurves(UAnimSequence& Sequence, const FClip& Clip, const TArray<FBinding>& Bindings, FString& Error);
    bool WriteFacePoseCurves(UAnimSequence& Sequence, UPoseAsset& PoseAsset, const FClip& Clip, FString& Error);
    UAnimSequence* BakeAsset(USkeletalMesh& Mesh, const UAILipSyncRigMap* Map,
        const FClip& Clip, const FString& SourceName, FString& Error,
        const FString& OutputFolder = TEXT("/Game/AILipSync"));
}
