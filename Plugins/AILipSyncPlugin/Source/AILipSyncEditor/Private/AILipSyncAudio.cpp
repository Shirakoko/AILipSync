#include "AILipSyncAudio.h"

#include "Audio.h"
#include "AudioResampler.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Sound/SoundWave.h"

namespace AILipSync
{
bool MakeInferenceWav(TArrayView<const int16> PCM, int32 SampleRate, int32 Channels, TArray<uint8>& Wav, FString& Error)
{
    constexpr int32 TargetRate = 16000;
    Wav.Reset();
    Error.Reset();
    if (SampleRate <= 0 || (Channels != 1 && Channels != 2) || PCM.Num() % Channels != 0)
    {
        Error = TEXT("Select a mono or stereo Sound Wave with imported PCM audio.");
        return false;
    }
    const int32 Frames = PCM.Num() / Channels;
    if (int64(Frames) * 1000 < int64(SampleRate) * 34 || Frames > int64(SampleRate) * 600)
    {
        Error = TEXT("Sound Wave audio must be between 34 ms and 10 minutes long.");
        return false;
    }
    if (SampleRate == TargetRate && Channels == 1)
    {
        SerializeWaveFile(Wav, reinterpret_cast<const uint8*>(PCM.GetData()), PCM.Num() * sizeof(int16), 1, TargetRate);
        return true;
    }
    Audio::VectorOps::FAlignedFloatBuffer Mono;
    Mono.SetNumUninitialized(Frames);
    for (int32 Frame = 0; Frame < Frames; ++Frame)
    {
        const int32 Index = Frame * Channels;
        const int32 Sum = int32(PCM[Index]) + (Channels == 2 ? int32(PCM[Index + 1]) : 0);
        Mono[Frame] = float(Sum) / (32768.0f * Channels);
    }
    Audio::VectorOps::FAlignedFloatBuffer Resampled;
    if (SampleRate != TargetRate)
    {
        Audio::FResamplingParameters Params{Audio::EResamplingMethod::BestSinc, 1, float(SampleRate), float(TargetRate), Mono};
        Resampled.SetNumUninitialized(Audio::GetOutputBufferSize(Params));
        Audio::FResamplerResults Result;
        Result.OutBuffer = &Resampled;
        if (!Audio::Resample(Params, Result) || Result.OutputFramesGenerated < 544 ||
            Result.OutputFramesGenerated > Resampled.Num())
        {
            Error = TEXT("Could not resample this Sound Wave to 16 kHz.");
            return false;
        }
        Resampled.SetNum(Result.OutputFramesGenerated, EAllowShrinking::No);
    }
    const auto& Samples = SampleRate == TargetRate ? Mono : Resampled;
    TArray<int16> Output;
    Output.SetNumUninitialized(Samples.Num());
    for (int32 Index = 0; Index < Samples.Num(); ++Index)
    {
        Output[Index] = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(Samples[Index] * 32768.f), -32768, 32767));
    }
    SerializeWaveFile(Wav, reinterpret_cast<const uint8*>(Output.GetData()), Output.Num() * sizeof(int16), 1, TargetRate);
    return true;
}

bool WriteInferenceWav(const USoundWave& Sound, FString& Path, FString& Error)
{
    Path.Reset();
    if (Sound.NumChannels > 2)
    {
        Error = TEXT("Select a mono or stereo Sound Wave; surround audio is not supported.");
        return false;
    }
    TArray<uint8> PCM;
    uint32 Rate = 0;
    uint16 Channels = 0;
    if (!Sound.GetImportedSoundWaveData(PCM, Rate, Channels) || PCM.Num() % sizeof(int16) != 0)
    {
        Error = TEXT("The Sound Wave has no readable imported audio. Reimport it or use Browse WAV.");
        return false;
    }
    TArray<uint8> Wav;
    if (!MakeInferenceWav(MakeArrayView(reinterpret_cast<const int16*>(PCM.GetData()), PCM.Num() / int32(sizeof(int16))),
        Rate, Channels, Wav, Error))
    {
        return false;
    }
    const FString Folder = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / TEXT("AILipSync"));
    IFileManager::Get().MakeDirectory(*Folder, true);
    const FString Filename = FPaths::CreateTempFilename(*Folder, TEXT("Audio_"), TEXT(".wav"));
    if (!FFileHelper::SaveArrayToFile(Wav, *Filename))
    {
        IFileManager::Get().Delete(*Filename, false, false, true);
        Error = TEXT("Could not write the local inference WAV in Intermediate/AILipSync.");
        return false;
    }
    Path = Filename;
    return true;
}
}
