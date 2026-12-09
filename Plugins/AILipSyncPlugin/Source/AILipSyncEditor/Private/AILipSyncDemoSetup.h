#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "AILipSyncDemoSetup.generated.h"

class UAILipSyncRigMap;
class ULevelSequence;

UCLASS()
class UAILipSyncDemoSetup : public UDataAsset
{
    GENERATED_BODY()

public:
    UPROPERTY()
    TObjectPtr<UAILipSyncRigMap> RigMap;

    UPROPERTY()
    TObjectPtr<ULevelSequence> Sample;
};
