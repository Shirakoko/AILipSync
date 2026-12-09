#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "AILipSyncRigMap.generated.h"

class USkeletalMesh;
class UPoseAsset;

UENUM()
enum class EAILipSyncCurveKind : uint8
{
    MorphTarget,
    AnimationCurve
};

USTRUCT()
struct FAILipSyncCurveBinding
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, Category = "Mapping")
    FName TargetCurve;

    UPROPERTY(EditAnywhere, Category = "Mapping")
    EAILipSyncCurveKind Kind = EAILipSyncCurveKind::MorphTarget;

    UPROPERTY(EditAnywhere, Category = "Mapping", meta = (ClampMin = "0.0"))
    float Gain = 1.0f;
};

/** Explicit, reusable mapping for a mesh whose curve names or coverage differ from ARKit. */
UCLASS(BlueprintType)
class AILIPSYNCEDITOR_API UAILipSyncRigMap : public UDataAsset
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, Category = "Mapping")
    TSoftObjectPtr<USkeletalMesh> TargetMesh;

    /** Optional MetaHuman ARKit Pose Asset on the face Skeleton. Bakes native RigLogic controls instead of Channels. */
    UPROPERTY(EditAnywhere, Category = "Mapping")
    TSoftObjectPtr<UPoseAsset> FacePoseAsset;

    /** Direct mode only: keys are ARKit channel names. Unlisted channels are deliberately omitted. */
    UPROPERTY(EditAnywhere, Category = "Mapping", meta = (EditCondition = "FacePoseAsset == nullptr"))
    TMap<FName, FAILipSyncCurveBinding> Channels;
};
