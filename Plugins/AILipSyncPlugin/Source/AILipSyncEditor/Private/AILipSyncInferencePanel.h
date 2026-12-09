#pragma once

#include "CoreMinimal.h"

struct FAssetData;

namespace AILipSync
{
    void OpenInferencePanel(const FAssetData* InitialTarget = nullptr, bool bUseDemo = false);
    void CloseInferencePanel();
}
