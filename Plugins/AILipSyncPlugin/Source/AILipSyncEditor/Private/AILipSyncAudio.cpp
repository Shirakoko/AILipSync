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
        Error = TEXT("请使用带有已导入 PCM 的单声道或立体声 Sound Wave。");
        return false;
    }
    const int32 Frames = PCM.Num() / Channels;
    if (int64(Frames) * 1000 < int64(SampleRate) * 34 || Frames > int64(SampleRate) * 600)
    {
        Error = TEXT("音频时长需要在 34 毫秒到 10 分钟之间。");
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
            Error = TEXT("无法把音频重采样到 16 kHz。");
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
        Error = TEXT("只支持单声道或立体声，不支持环绕声。");
        return false;
    }
    TArray<uint8> PCM;
    uint32 Rate = 0;
    uint16 Channels = 0;
    if (!Sound.GetImportedSoundWaveData(PCM, Rate, Channels) || PCM.Num() % sizeof(int16) != 0)
    {
        Error = TEXT("这个 Sound Wave 没有可读的导入音频。请重新导入，或改用「浏览 WAV」。");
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
        Error = TEXT("无法把推理用的 WAV 写到 Intermediate/AILipSync。");
        return false;
    }
    Path = Filename;
    return true;
}

namespace
{
void ReadLe16(const uint8* Data, uint16& Out)
{
    Out = uint16(Data[0]) | (uint16(Data[1]) << 8);
}

void ReadLe32(const uint8* Data, uint32& Out)
{
    Out = uint32(Data[0]) | (uint32(Data[1]) << 8) | (uint32(Data[2]) << 16) | (uint32(Data[3]) << 24);
}

bool IsCliReadyWav(const TArray<uint8>& Bytes, int64& OutFrames)
{
    OutFrames = 0;
    if (Bytes.Num() < 44 || FMemory::Memcmp(Bytes.GetData(), "RIFF", 4) != 0 ||
        FMemory::Memcmp(Bytes.GetData() + 8, "WAVE", 4) != 0)
    {
        return false;
    }
    bool bFmt = false;
    uint16 Format = 0;
    uint16 Channels = 0;
    uint16 Align = 0;
    uint16 Bits = 0;
    uint32 Rate = 0;
    uint32 ByteRate = 0;
    int64 Pos = 12;
    const uint8* Data = Bytes.GetData();
    const int64 Size = Bytes.Num();
    while (Pos + 8 <= Size)
    {
        uint32 ChunkSize = 0;
        ReadLe32(Data + Pos + 4, ChunkSize);
        const int64 Next = Pos + 8 + int64(ChunkSize) + (ChunkSize & 1u);
        if (Next > Size)
        {
            return false;
        }
        if (FMemory::Memcmp(Data + Pos, "fmt ", 4) == 0 && ChunkSize >= 16)
        {
            ReadLe16(Data + Pos + 8, Format);
            ReadLe16(Data + Pos + 10, Channels);
            ReadLe32(Data + Pos + 12, Rate);
            ReadLe32(Data + Pos + 16, ByteRate);
            ReadLe16(Data + Pos + 20, Align);
            ReadLe16(Data + Pos + 22, Bits);
            bFmt = true;
        }
        else if (FMemory::Memcmp(Data + Pos, "data", 4) == 0)
        {
            if (!bFmt || Format != 1 || Channels != 1 || Rate != 16000 || Bits != 16 ||
                Align != 2 || ByteRate != 32000 || (ChunkSize % 2) != 0)
            {
                return false;
            }
            OutFrames = int64(ChunkSize) / 2;
            return OutFrames > 0;
        }
        Pos = Next;
    }
    return false;
}

float ReadNormalizedSample(const uint8* Sample, int32 Bits, bool bFloat)
{
    if (bFloat)
    {
        float Value = 0.f;
        FMemory::Memcpy(&Value, Sample, sizeof(float));
        return FMath::IsFinite(Value) ? Value : 0.f;
    }
    if (Bits == 8)
    {
        return (float(Sample[0]) - 128.f) / 128.f;
    }
    if (Bits == 16)
    {
        int16 Value = 0;
        FMemory::Memcpy(&Value, Sample, sizeof(int16));
        return float(Value) / 32768.f;
    }
    if (Bits == 24)
    {
        int32 Value = int32(Sample[0]) | (int32(Sample[1]) << 8) | (int32(Sample[2]) << 16);
        if (Value & 0x800000)
        {
            Value |= ~0xFFFFFF;
        }
        return float(Value) / 8388608.f;
    }
    int32 Value = 0;
    FMemory::Memcpy(&Value, Sample, sizeof(int32));
    return float(Value) / 2147483648.f;
}

bool SaveConvertedWav(const TArray<uint8>& Wav, const FString& SourcePath, FString& Path, FString& Error)
{
    const FString Folder = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / TEXT("AILipSync"));
    IFileManager::Get().MakeDirectory(*Folder, true);
    FString Safe = FPaths::MakeValidFileName(FPaths::GetBaseFilename(SourcePath));
    if (Safe.IsEmpty())
    {
        Safe = TEXT("Audio");
    }
    Path = Folder / (Safe + TEXT(".wav"));
    if (Path.Equals(FPaths::ConvertRelativePathToFull(SourcePath), ESearchCase::IgnoreCase))
    {
        Path = Folder / (Safe + TEXT("_Inference.wav"));
    }
    if (!FFileHelper::SaveArrayToFile(Wav, *Path))
    {
        IFileManager::Get().Delete(*Path, false, false, true);
        Error = TEXT("无法把转换后的 WAV 写到 Intermediate/AILipSync。");
        return false;
    }
    return true;
}
}

bool PrepareInferenceWavFile(const FString& SourcePath, FString& PreparedPath, bool& bTemporaryFile, FString& Error)
{
    PreparedPath.Reset();
    bTemporaryFile = false;
    Error.Reset();
    const FString Full = FPaths::ConvertRelativePathToFull(SourcePath);
    const int64 FileSize = IFileManager::Get().FileSize(*Full);
    if (FileSize < 44)
    {
        Error = TEXT("找不到可用的 WAV 文件。");
        return false;
    }
    if (FileSize > 1024LL * 1024 * 1024)
    {
        Error = TEXT("这个 WAV 超过 1 GB，无法转换。");
        return false;
    }
    TArray<uint8> Bytes;
    if (!FFileHelper::LoadFileToArray(Bytes, *Full))
    {
        Error = TEXT("无法读取这个 WAV 文件。");
        return false;
    }
    int64 ReadyFrames = 0;
    if (IsCliReadyWav(Bytes, ReadyFrames))
    {
        if (ReadyFrames * 1000 < int64(16000) * 34 || ReadyFrames > int64(16000) * 600)
        {
            Error = TEXT("音频时长需要在 34 毫秒到 10 分钟之间。");
            return false;
        }
        PreparedPath = Full;
        return true;
    }

    FWaveModInfo Info;
    FString ParseError;
    if (!Info.ReadWaveInfo(Bytes.GetData(), Bytes.Num(), &ParseError) || !Info.pFormatTag || !Info.pChannels ||
        !Info.pBitsPerSample || !Info.pSamplesPerSec || !Info.pBlockAlign || !Info.SampleDataStart)
    {
        Error = ParseError.IsEmpty() ? TEXT("无法解析这个 WAV。请导出为 PCM 或 32 位浮点 WAV。")
            : FString::Printf(TEXT("无法解析这个 WAV：%s"), *ParseError);
        return false;
    }
    if (!Info.IsFormatUncompressed())
    {
        Error = TEXT("只支持未压缩的 PCM 或 32 位浮点 WAV，不能直接使用 ADPCM 等压缩格式。");
        return false;
    }
    const int32 Channels = *Info.pChannels;
    const int32 Bits = *Info.pBitsPerSample;
    const int32 SampleRate = int32(*Info.pSamplesPerSec);
    const bool bFloat = *Info.pFormatTag == FWaveModInfo::WAVE_INFO_FORMAT_IEEE_FLOAT;
    const bool bPcm = *Info.pFormatTag == FWaveModInfo::WAVE_INFO_FORMAT_PCM;
    const int32 SampleBytes = Bits / 8;
    const int32 BlockAlign = *Info.pBlockAlign;
    if (Channels < 1 || Channels > 8 || SampleRate < 1000 || SampleRate > 384000 ||
        (!bFloat && !bPcm) || (bFloat && Bits != 32) ||
        (bPcm && Bits != 8 && Bits != 16 && Bits != 24 && Bits != 32) ||
        SampleBytes <= 0 || BlockAlign != SampleBytes * Channels || Info.SampleDataSize < uint32(BlockAlign))
    {
        Error = TEXT("只支持 1–384 kHz、1–8 声道的 PCM（8/16/24/32 位）或 32 位浮点 WAV。");
        return false;
    }
    const int64 Frames = int64(Info.SampleDataSize) / BlockAlign;
    if (Frames <= 0 || Frames > MAX_int32 || Frames * 1000 < int64(SampleRate) * 34 || Frames > int64(SampleRate) * 600)
    {
        Error = TEXT("音频时长需要在 34 毫秒到 10 分钟之间。");
        return false;
    }
    TArray<int16> Mono;
    Mono.SetNumUninitialized(int32(Frames));
    const uint8* Data = Info.SampleDataStart;
    for (int32 Frame = 0; Frame < Frames; ++Frame)
    {
        const uint8* FrameData = Data + int64(Frame) * BlockAlign;
        float Sum = 0.f;
        for (int32 Channel = 0; Channel < Channels; ++Channel)
        {
            Sum += ReadNormalizedSample(FrameData + Channel * SampleBytes, Bits, bFloat);
        }
        Mono[Frame] = static_cast<int16>(FMath::Clamp(FMath::RoundToInt((Sum / Channels) * 32768.f), -32768, 32767));
    }
    TArray<uint8> Wav;
    if (!MakeInferenceWav(Mono, SampleRate, 1, Wav, Error))
    {
        return false;
    }
    if (!SaveConvertedWav(Wav, Full, PreparedPath, Error))
    {
        return false;
    }
    bTemporaryFile = true;
    return true;
}
}
