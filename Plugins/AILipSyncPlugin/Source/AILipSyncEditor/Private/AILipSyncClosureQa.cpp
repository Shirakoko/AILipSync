#include "AILipSyncClosureQa.h"

#include "AILipSyncQa.h"
#include "Algo/Find.h"
#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "Dom/JsonObject.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Serialization/JsonSerializer.h"

namespace AILipSync
{
namespace
{
constexpr const TCHAR* ClosureNativeSchema = TEXT("ailipsync.taro_closure.native");
constexpr int32 OpposingControlsStart = 5;
const FName TaroClosureControlNames[] = {
    TEXT("CTRL_expressions_jawOpen"),
    TEXT("CTRL_expressions_mouthLipsTogetherUL"),
    TEXT("CTRL_expressions_mouthLipsTogetherUR"),
    TEXT("CTRL_expressions_mouthLipsTogetherDL"),
    TEXT("CTRL_expressions_mouthLipsTogetherDR"),
    // Controls that can oppose lip contact even with a nearly closed jaw.
    TEXT("CTRL_expressions_jawFwd"),
    TEXT("CTRL_expressions_jawLeft"),
    TEXT("CTRL_expressions_jawRight"),
    TEXT("CTRL_expressions_mouthUpperLipRaiseL"),
    TEXT("CTRL_expressions_mouthUpperLipRaiseR"),
    TEXT("CTRL_expressions_mouthLowerLipDepressL"),
    TEXT("CTRL_expressions_mouthLowerLipDepressR"),
    TEXT("CTRL_expressions_mouthStretchL"),
    TEXT("CTRL_expressions_mouthStretchR"),
    TEXT("CTRL_expressions_mouthCornerPullL"),
    TEXT("CTRL_expressions_mouthCornerPullR"),
    TEXT("CTRL_expressions_mouthCornerUpL"),
    TEXT("CTRL_expressions_mouthCornerUpR"),
    TEXT("CTRL_expressions_mouthDimpleL"),
    TEXT("CTRL_expressions_mouthDimpleR"),
    TEXT("CTRL_expressions_jawChinRaiseUL"),
    TEXT("CTRL_expressions_jawChinRaiseUR"),
    TEXT("CTRL_expressions_mouthUp")
};

bool Fail(FString& Error, const TCHAR* Reason)
{
    Error = Reason;
    return false;
}

FAnimationCurveIdentifier ControlId(int32 Index)
{
    return FAnimationCurveIdentifier(TaroClosureControlNames[Index], ERawCurveTrackTypes::RCT_Float);
}

FMD5Hash AlignmentReportHash(const FQaBundle& Bundle)
{
    return FMD5Hash::HashFile(*(FPaths::GetPath(Bundle.Wav) / TEXT("review.qa.json")));
}

using FTracks = TArray<TArray<FRichCurveKey>>;

bool ReadTracks(const UAnimSequence& Sequence, const FQaBundle& Bundle, FTracks& Tracks, FString& Error)
{
    const IAnimationDataModel* Model = Sequence.GetDataModel();
    const int32 Count = Bundle.Clip.Frames.Num();
    if (!Bundle.bAligned || Count < 2 || !Model || Model->GetNumberOfKeys() != Count ||
        Model->GetFrameRate() != FFrameRate(Bundle.Clip.Fps, 1))
    {
        return Fail(Error, TEXT("Closure QA needs matching frame timing and an aligned report."));
    }

    Tracks.SetNum(UE_ARRAY_COUNT(TaroClosureControlNames));
    for (int32 Channel = 0; Channel < Tracks.Num(); ++Channel)
    {
        const FFloatCurve* Curve = Model->FindFloatCurve(ControlId(Channel));
        if (!Curve || Curve->FloatCurve.GetNumKeys() != Count)
        {
            Error = FString::Printf(TEXT("Missing or incomplete Taro control: %s"), *TaroClosureControlNames[Channel].ToString());
            return false;
        }
        Tracks[Channel] = Curve->FloatCurve.GetConstRefOfKeys();
        for (int32 Frame = 0; Frame < Count; ++Frame)
        {
            const FRichCurveKey& Key = Tracks[Channel][Frame];
            if (!FMath::IsNearlyEqual(Key.Time, float(Frame) / Bundle.Clip.Fps, 1.e-5f) ||
                !FMath::IsFinite(Key.Value))
            {
                Error = FString::Printf(TEXT("Invalid %s key %d: time %.9g, value %.9g."),
                    *TaroClosureControlNames[Channel].ToString(), Frame, Key.Time, Key.Value);
                return false;
            }
        }
    }
    return true;
}

bool ReadSnapshot(const FString& Path, const FQaBundle& Bundle, const UPoseAsset& Pose, const USkeletalMesh& Mesh,
    const TCHAR* Variant, FTracks& InOut, FString& Error, bool bCompare)
{
    const int64 Size = IFileManager::Get().FileSize(*Path);
    FString Json;
    TSharedPtr<FJsonObject> Root;
    if (Size <= 0 || Size > 16 * 1024 * 1024 || !FFileHelper::LoadFileToString(Json, *Path) ||
        !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid())
    {
        return Fail(Error, TEXT("Could not read the native closure snapshot."));
    }
    auto Matches = [&](const TCHAR* Key, const FString& Expected)
    {
        FString Value;
        return Root->TryGetStringField(Key, Value) && Value == Expected;
    };
    const TArray<TSharedPtr<FJsonValue>>* Names = nullptr;
    const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
    const FMD5Hash ReportHash = AlignmentReportHash(Bundle);
    double Fps;
    const int32 Count = InOut.Num();
    if (!Matches(TEXT("schema"), ClosureNativeSchema))
    {
        return Fail(Error, TEXT("Expected a Taro native closure snapshot. Re-export the clip in UE."));
    }
    if (!Matches(TEXT("variant"), Variant) ||
        !Matches(TEXT("sample_id"), Bundle.SampleId) || !Matches(TEXT("audio_md5"), Bundle.AudioMD5) ||
        !Matches(TEXT("curve_md5"), Bundle.CurveMD5) || !Matches(TEXT("pose"), Pose.GetPathName()) ||
        !Matches(TEXT("mesh"), Mesh.GetPathName()) ||
        !ReportHash.IsValid() || !Matches(TEXT("report_md5"), LexToString(ReportHash).ToLower()) ||
        !Root->TryGetNumberField(TEXT("fps"), Fps) || Fps != Bundle.Clip.Fps ||
        !Root->TryGetArrayField(TEXT("channels"), Names) || Names->Num() != Count ||
        !Root->TryGetArrayField(TEXT("frames"), Rows) || Rows->Num() != Bundle.Clip.Frames.Num())
    {
        return Fail(Error, TEXT("The native closure snapshot does not match this audio, rig, or curve clip."));
    }
    if (!bCompare)
    {
        const FString Baseline = FPaths::GetPath(Path) / TEXT("native_original.json");
        const FMD5Hash Hash = FMD5Hash::HashFile(*Baseline);
        if (!Hash.IsValid() || !Matches(TEXT("label_source"), TEXT("synthetic")) ||
            !Matches(TEXT("reference_md5"), LexToString(Hash).ToLower()))
        {
            return Fail(Error, TEXT("The simulated variant does not match its native baseline."));
        }
    }
    for (int32 Channel = 0; Channel < Count; ++Channel)
    {
        FString Name;
        if (!(*Names)[Channel]->TryGetString(Name) || Name != TaroClosureControlNames[Channel].ToString())
        {
            return Fail(Error, TEXT("Unexpected native closure channel order."));
        }
    }
    for (int32 Frame = 0; Frame < Rows->Num(); ++Frame)
    {
        const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
        if (!(*Rows)[Frame]->TryGetArray(Values) || Values->Num() != Count)
        {
            return Fail(Error, TEXT("Invalid native closure frame width."));
        }
        for (int32 Channel = 0; Channel < Count; ++Channel)
        {
            double Value;
            if (!(*Values)[Channel]->TryGetNumber(Value) || !FMath::IsFinite(Value) ||
                !FMath::IsFinite(static_cast<float>(Value)))
            {
                return Fail(Error, TEXT("Invalid native closure weight."));
            }
            float& Key = InOut[Channel][Frame].Value;
            if (bCompare && Key != static_cast<float>(Value))
            {
                return Fail(Error, TEXT("The rig's freshly baked values do not match the recorded baseline."));
            }
            // Native Pose Asset blends can be signed. Do not clip the original pose:
            // an edit may move toward the script target but must not extend its range.
            if (!bCompare)
            {
                const float Updated = static_cast<float>(Value);
                const float Lower = Channel == 0 ? FMath::Min(Key, 0.f)
                    : Channel < OpposingControlsStart ? Key : FMath::Min(Key, 0.f);
                const float Upper = Channel == 0 ? Key
                    : Channel < OpposingControlsStart ? FMath::Max(Key, 1.f) : FMath::Max(Key, 0.f);
                if (Updated < Lower || Updated > Upper)
                {
                    return Fail(Error, TEXT("A closure edit exceeds the permitted native control range."));
                }
            }
            Key = static_cast<float>(Value);
        }
    }
    return true;
}
}

bool IsClosureControl(FName Name)
{
    return Algo::Find(TaroClosureControlNames, Name) != nullptr;
}

bool ExportClosureSnapshot(const UAnimSequence& Sequence, const UPoseAsset& Pose, const FQaBundle& Bundle,
    const FString& Path, FString& Error)
{
    FTracks Tracks;
    if (!ReadTracks(Sequence, Bundle, Tracks, Error))
    {
        return false;
    }

    const FMD5Hash ReportHash = AlignmentReportHash(Bundle);
    const USkeletalMesh* Mesh = Sequence.GetPreviewMesh();
    if (!ReportHash.IsValid() || !Mesh)
    {
        return Fail(Error, TEXT("Could not identify the mesh or fingerprint the alignment report."));
    }
    auto Root = MakeShared<FJsonObject>();
    Root->SetStringField(TEXT("schema"), ClosureNativeSchema);
    Root->SetStringField(TEXT("variant"), TEXT("original"));
    Root->SetStringField(TEXT("sample_id"), Bundle.SampleId);
    Root->SetStringField(TEXT("audio_md5"), Bundle.AudioMD5);
    Root->SetStringField(TEXT("curve_md5"), Bundle.CurveMD5);
    Root->SetStringField(TEXT("report_md5"), LexToString(ReportHash).ToLower());
    Root->SetStringField(TEXT("pose"), Pose.GetPathName());
    Root->SetStringField(TEXT("mesh"), Mesh->GetPathName());
    Root->SetNumberField(TEXT("fps"), Bundle.Clip.Fps);
    TArray<TSharedPtr<FJsonValue>> Names, Rows;
    for (FName Name : TaroClosureControlNames)
    {
        Names.Add(MakeShared<FJsonValueString>(Name.ToString()));
    }
    for (int32 Frame = 0; Frame < Bundle.Clip.Frames.Num(); ++Frame)
    {
        TArray<TSharedPtr<FJsonValue>> Values;
        for (const auto& Track : Tracks)
        {
            Values.Add(MakeShared<FJsonValueNumber>(double(Track[Frame].Value)));
        }
        Rows.Add(MakeShared<FJsonValueArray>(MoveTemp(Values)));
    }
    Root->SetArrayField(TEXT("channels"), MoveTemp(Names));
    Root->SetArrayField(TEXT("frames"), MoveTemp(Rows));
    FString Json;
    const FString Temp = Path + TEXT(".tmp");
    if (!FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Json)) ||
        !FFileHelper::SaveStringToFile(Json, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) ||
        !IFileManager::Get().Move(*Path, *Temp, true))
    {
        return Fail(Error, TEXT("Could not save the native closure snapshot."));
    }
    return true;
}

bool ApplyClosureSnapshot(UAnimSequence& Sequence, const UPoseAsset& Pose, const FQaBundle& Bundle,
    const FString& Path, FString& Error)
{
    const FString Variant = FPaths::GetBaseFilename(Path);
    FTracks Tracks;
    const USkeletalMesh* Mesh = Sequence.GetPreviewMesh();
    if (!Mesh)
    {
        return Fail(Error, TEXT("Could not identify the closure QA mesh."));
    }
    if (Variant != TEXT("native_script") && Variant != TEXT("native_model"))
    {
        return Fail(Error, TEXT("Only explicit script and model closure variants can modify the QA bake."));
    }
    if (!ReadTracks(Sequence, Bundle, Tracks, Error) ||
        !ReadSnapshot(FPaths::GetPath(Path) / TEXT("native_original.json"), Bundle, Pose, *Mesh, TEXT("original"),
            Tracks, Error, true) ||
        !ReadSnapshot(Path, Bundle, Pose, *Mesh, *Variant.RightChop(7), Tracks, Error, false))
    {
        return false;
    }

    IAnimationDataController& Controller = Sequence.GetController();
    IAnimationDataController::FScopedBracket Bracket(Controller,
        NSLOCTEXT("AILipSync", "ClosureQa", "Apply simulated lip closure for QA"), false);
    for (int32 Channel = 0; Channel < Tracks.Num(); ++Channel)
    {
        if (!Controller.SetCurveKeys(ControlId(Channel), Tracks[Channel], false))
        {
            return Fail(Error, TEXT("Could not write a closure QA control."));
        }
    }
    return true;
}
}
