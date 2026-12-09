#pragma once

#include "CoreMinimal.h"

class UAnimSequence;
class UPoseAsset;

namespace AILipSync
{
    struct FQaBundle;

    bool IsClosureControl(FName Name);
    bool ExportClosureSnapshot(const UAnimSequence& Sequence, const UPoseAsset& Pose, const FQaBundle& Bundle,
        const FString& Path, FString& Error);
    bool ApplyClosureSnapshot(UAnimSequence& Sequence, const UPoseAsset& Pose, const FQaBundle& Bundle,
        const FString& Path, FString& Error);
}
