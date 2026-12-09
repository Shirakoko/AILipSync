#include "AILipSyncClip.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace AILipSync
{
const TArray<FString>& Channels()
{
    static const TArray<FString> Names = {
#define AILIPSYNC_CHANNEL(Name) TEXT(Name),
#include "AILipSyncARKitChannels.inl"
#undef AILIPSYNC_CHANNEL
    };
    return Names;
}

bool ParseClip(const FString& Json, FClip& Out, FString& Error)
{
    TSharedPtr<FJsonObject> Root;
    if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid())
    {
        Error = TEXT("Expected a JSON object.");
        return false;
    }

    FString Schema;
    double Fps = 0;
    const TArray<TSharedPtr<FJsonValue>>* Names = nullptr;
    const TArray<TSharedPtr<FJsonValue>>* Frames = nullptr;
    if (!Root->TryGetStringField(TEXT("schema"), Schema) || Schema != TEXT("ailipsync.arkit52.v1") ||
        !Root->TryGetNumberField(TEXT("fps"), Fps) || !FMath::IsFinite(Fps) ||
        Fps < 1 || Fps > 120 || FMath::FloorToDouble(Fps) != Fps ||
        !Root->TryGetArrayField(TEXT("channels"), Names) || Names->Num() != ChannelCount ||
        !Root->TryGetArrayField(TEXT("frames"), Frames) || Frames->Num() < 2 || Frames->Num() > MaxFrames)
    {
        Error = TEXT("Expected ailipsync.arkit52.v1, integer fps 1–120, 52 channels and 2–36000 frames.");
        return false;
    }

    TArray<int32, TInlineAllocator<ChannelCount>> CanonicalIndices;
    TSet<int32> Seen;
    for (const auto& NameValue : *Names)
    {
        FString Name;
        const int32 Canonical = NameValue->Type == EJson::String && NameValue->TryGetString(Name)
            ? Channels().IndexOfByPredicate([&Name](const FString& Known) { return Known.Equals(Name, ESearchCase::CaseSensitive); })
            : INDEX_NONE;
        if (Canonical == INDEX_NONE || Seen.Contains(Canonical))
        {
            Error = FString::Printf(TEXT("Unknown or duplicate ARKit channel: '%s'."), *Name);
            return false;
        }
        Seen.Add(Canonical);
        CanonicalIndices.Add(Canonical);
    }

    FClip Clip;
    Clip.Fps = static_cast<int32>(Fps);
    Clip.Frames.Reserve(Frames->Num());
    for (int32 FrameIndex = 0; FrameIndex < Frames->Num(); ++FrameIndex)
    {
        const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
        if (!(*Frames)[FrameIndex]->TryGetArray(Values) || Values->Num() != ChannelCount)
        {
            Error = FString::Printf(TEXT("Frame %d must contain exactly 52 weights."), FrameIndex);
            return false;
        }
        TArray<float>& Frame = Clip.Frames.AddDefaulted_GetRef();
        Frame.SetNumUninitialized(ChannelCount);
        for (int32 Column = 0; Column < ChannelCount; ++Column)
        {
            double Weight;
            if ((*Values)[Column]->Type != EJson::Number || !(*Values)[Column]->TryGetNumber(Weight) ||
                !FMath::IsFinite(Weight) || Weight < 0.0 || Weight > 1.0)
            {
                Error = FString::Printf(TEXT("Frame %d, channel '%s': expected a number in [0, 1]."),
                    FrameIndex, *Channels()[CanonicalIndices[Column]]);
                return false;
            }
            Frame[CanonicalIndices[Column]] = static_cast<float>(Weight);
        }
    }

    Out = MoveTemp(Clip);
    Error.Reset();
    return true;
}

bool LoadClip(const FString& File, FClip& Out, FString& Error)
{
    constexpr int64 MaxFileBytes = 64ll * 1024 * 1024;
    const int64 Size = IFileManager::Get().FileSize(*File);
    FString Json;
    if (Size <= 0 || Size > MaxFileBytes || !FFileHelper::LoadFileToString(Json, *File))
    {
        Error = FString::Printf(TEXT("Cannot read JSON (missing, empty or larger than 64 MiB): %s"), *File);
        return false;
    }
    return ParseClip(Json, Out, Error);
}
}
