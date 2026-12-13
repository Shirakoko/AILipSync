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
    EAILipSyncCurveKind Kind = EAILipSyncCurveKind::MorphTarget;

    /** Morph target on Target Mesh, or an animation curve on its Skeleton, depending on Kind. */
    UPROPERTY(EditAnywhere, Category = "Mapping")
    FName TargetCurve;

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

    /** Direct mode only. Each key is one of Claire's 52 ARKit channels. Unlisted channels are omitted. */
    UPROPERTY(EditAnywhere, Category = "Mapping", meta = (GetKeyOptions = "GetChannelOptions", EditCondition = "FacePoseAsset == nullptr"))
    TMap<FName, FAILipSyncCurveBinding> Channels;

    UFUNCTION()
    TArray<FString> GetChannelOptions() const;
};

namespace AILipSync
{
    /** Morph targets on the mesh, or animation curves on its Skeleton. */
    AILIPSYNCEDITOR_API void CollectRigTargetNames(const USkeletalMesh* Mesh, EAILipSyncCurveKind Kind, TArray<FName>& OutNames);
}
