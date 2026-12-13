#include "AILipSyncRigMap.h"

#include "AILipSyncClip.h"
#include "Algo/Unique.h"
#include "Animation/MorphTarget.h"
#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"

TArray<FString> UAILipSyncRigMap::GetChannelOptions() const
{
    TArray<FString> Options = AILipSync::Channels();
    for (const TPair<FName, FAILipSyncCurveBinding>& Pair : Channels)
    {
        if (!Pair.Key.IsNone() && !Options.Contains(Pair.Key.ToString()))
        {
            Options.Add(Pair.Key.ToString());
        }
    }
    return Options;
}

void AILipSync::CollectRigTargetNames(const USkeletalMesh* Mesh, EAILipSyncCurveKind Kind, TArray<FName>& OutNames)
{
    OutNames.Reset();
    if (!Mesh)
    {
        return;
    }
    if (Kind == EAILipSyncCurveKind::MorphTarget)
    {
        for (const TObjectPtr<UMorphTarget>& Morph : Mesh->GetMorphTargets())
        {
            if (Morph && !Morph->GetFName().IsNone())
            {
                OutNames.Add(Morph->GetFName());
            }
        }
    }
    else if (const USkeleton* Skeleton = Mesh->GetSkeleton())
    {
        Skeleton->GetCurveMetaDataNames(OutNames);
        OutNames.Remove(NAME_None);
    }
    OutNames.Sort([](const FName& Left, const FName& Right) { return Left.LexicalLess(Right); });
    OutNames.SetNum(Algo::Unique(OutNames));
}
