#pragma once

#include "CoreMinimal.h"

struct FAssetData;

namespace AILipSync
{
    void RegisterInferencePanel();
    void UnregisterInferencePanel();
    void OpenInferencePanel(const FAssetData* InitialTarget = nullptr);
}
