#include "AILipSyncQa.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "MovieScene.h"
#include "MovieSceneMarkedFrame.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace AILipSync
{
namespace
{
bool IsFileWithinLimit(const FString& Path, int64 Limit)
{
    const int64 Size = IFileManager::Get().FileSize(*Path);
    return Size > 0 && Size <= Limit;
}

bool MatchesMD5(const FString& Path, const FString& Expected)
{
    if (Expected.Len() != 32)
    {
        return false;
    }
    const FMD5Hash Hash = FMD5Hash::HashFile(*Path);
    return Hash.IsValid() && Expected.Equals(LexToString(Hash), ESearchCase::IgnoreCase);
}
}

bool LoadQaBundle(const FString& ReportPath, FQaBundle& Out, FString& Error)
{
    Out = {};
    FQaBundle Bundle;
    FString Json;
    TSharedPtr<FJsonObject> Root;
    FString Schema;
    FString Alignment;
    const TArray<TSharedPtr<FJsonValue>>* Events = nullptr;
    if (!IsFileWithinLimit(ReportPath, 2 * 1024 * 1024) ||
        !FFileHelper::LoadFileToString(Json, *ReportPath) ||
        !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid() ||
        !Root->TryGetStringField(TEXT("schema"), Schema) || Schema != TEXT("ailipsync.qa.v1") ||
        !Root->TryGetStringField(TEXT("sample_id"), Bundle.SampleId) || Bundle.SampleId.IsEmpty() || Bundle.SampleId.Len() > 120 ||
        !Root->TryGetStringField(TEXT("transcript"), Bundle.Transcript) || Bundle.Transcript.IsEmpty() || Bundle.Transcript.Len() > 4096 ||
        !Root->TryGetStringField(TEXT("audio_md5"), Bundle.AudioMD5) ||
        !Root->TryGetStringField(TEXT("curve_md5"), Bundle.CurveMD5) ||
        !Root->TryGetStringField(TEXT("alignment_status"), Alignment) ||
        (Alignment != TEXT("aligned") && Alignment != TEXT("unassessed")) ||
        !Root->TryGetArrayField(TEXT("events"), Events) || Events->Num() > 4096 ||
        (Alignment == TEXT("unassessed") && !Events->IsEmpty()))
    {
        Error = TEXT("无法读取质检报告，或报告格式不受支持（需要 ailipsync.qa.v1）。");
        return false;
    }
    Bundle.bAligned = Alignment == TEXT("aligned");
    const FString Dir = FPaths::GetPath(FPaths::ConvertRelativePathToFull(ReportPath));
    Bundle.Wav = Dir / TEXT("input.wav");
    const FString Curves = Dir / TEXT("curves.json");
    if (!IsFileWithinLimit(Bundle.Wav, 20 * 1024 * 1024) || !MatchesMD5(Bundle.Wav, Bundle.AudioMD5))
    {
        Error = TEXT("报告旁的 input.wav 缺失或指纹不符，未创建资产。");
        return false;
    }
    if (!IsFileWithinLimit(Curves, 64 * 1024 * 1024) || !MatchesMD5(Curves, Bundle.CurveMD5))
    {
        Error = TEXT("报告旁的 curves.json 缺失或指纹不符，未创建资产。");
        return false;
    }
    if (!LoadClip(Curves, Bundle.Clip, Error))
    {
        return false;
    }
    const double LastFrame = double(Bundle.Clip.Frames.Num() - 1) / Bundle.Clip.Fps;
    for (const auto& Event : *Events)
    {
        const TSharedPtr<FJsonObject>* Item = nullptr;
        FString Status;
        FQaIssue Issue;
        if (!Event.IsValid() || !Event->TryGetObject(Item) || !Item || !Item->IsValid() ||
            !(*Item)->TryGetStringField(TEXT("status"), Status) ||
            !(*Item)->TryGetStringField(TEXT("phone"), Issue.Phone) ||
            (Issue.Phone != TEXT("b") && Issue.Phone != TEXT("p") && Issue.Phone != TEXT("m")) ||
            (Status != TEXT("suspect") && Status != TEXT("clear") && Status != TEXT("unassessed")))
        {
            Error = TEXT("质检报告含无效的闭唇事件，未创建资产。");
            return false;
        }
        if (Status == TEXT("unassessed"))
        {
            ++Bundle.Unassessed;
        }
        else if (Status == TEXT("suspect"))
        {
            if (!(*Item)->TryGetNumberField(TEXT("anchor_s"), Issue.Time) || !FMath::IsFinite(Issue.Time) ||
                Issue.Time < 0 || Issue.Time > LastFrame + 1.e-6 ||
                !(*Item)->TryGetStringField(TEXT("word"), Issue.Word) || Issue.Word.Len() > 256)
            {
                Error = TEXT("质检报告含越界或不完整的标记，未创建资产。");
                return false;
            }
            Bundle.Issues.Add(MoveTemp(Issue));
        }
    }
    Out = MoveTemp(Bundle);
    Error.Reset();
    return true;
}

void AddQaMarkers(UMovieScene& Scene, const FQaBundle& Bundle)
{
    const int32 FirstTick = Scene.GetPlaybackRange().GetLowerBoundValue().Value;
    for (const FQaIssue& Issue : Bundle.Issues)
    {
        const int32 Tick = Scene.GetTickResolution().AsFrameTime(Issue.Time).RoundToFrame().Value;
        FMovieSceneMarkedFrame Marker{FFrameNumber(FirstTick + Tick)};
        Marker.Label = TEXT("疑似漏闭唇 / ") + Issue.Phone;
        Marker.Comment = FString::Printf(TEXT("「%s」 · %.3f s · 曲线疑点，请检查角色画面"), *Issue.Word, Issue.Time);
        Scene.AddMarkedFrame(Marker);
    }
    Scene.SortMarkedFrames();
}
}
