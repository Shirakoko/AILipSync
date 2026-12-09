#pragma once

#include "CoreMinimal.h"

class USoundWave;

namespace AILipSync
{
    bool MakeInferenceWav(TArrayView<const int16> PCM, int32 SampleRate, int32 Channels, TArray<uint8>& Wav, FString& Error);
    bool WriteInferenceWav(const USoundWave& Sound, FString& Path, FString& Error);
}
