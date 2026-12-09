#include "AILipSyncPreview.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "AILipSyncClosureQa.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Dom/JsonObject.h"
#include "LevelSequence.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "MovieScene.h"
#include "MovieSceneBinding.h"
#include "Sections/MovieSceneSkeletalAnimationSection.h"
#include "Serialization/JsonSerializer.h"
#include "Tracks/MovieSceneSkeletalAnimationTrack.h"

using namespace AILipSync;

namespace
{
constexpr int32 MaxPreviewSamples = 5;

const IAnimationDataModel* FaceAnimationModel(const ULevelSequence& Preview)
{
    const UMovieScene* Scene = Preview.GetMovieScene();
    for (const FMovieSceneBinding& Binding : Scene->GetBindings())
    {
        if (const auto* Track = Scene->FindTrack<UMovieSceneSkeletalAnimationTrack>(Binding.GetObjectGuid()))
        {
            if (Track->GetAllSections().Num() == 1)
            {
                const auto* Section = Cast<UMovieSceneSkeletalAnimationSection>(Track->GetAllSections()[0]);
                if (const UAnimSequence* Sequence = Section ? Cast<UAnimSequence>(Section->Params.Animation) : nullptr)
                {
                    return Sequence->GetDataModel();
                }
            }
        }
    }
    return nullptr;
}

bool SameNonTargetCurves(const IAnimationDataModel& Original, const IAnimationDataModel& Preview)
{
    if (Original.GetFrameRate() != Preview.GetFrameRate() || Original.GetNumberOfKeys() != Preview.GetNumberOfKeys() ||
        Original.GetFloatCurves().Num() != Preview.GetFloatCurves().Num())
    {
        return false;
    }
    for (const FFloatCurve& Curve : Original.GetFloatCurves())
    {
        if (!IsClosureControl(Curve.GetName()))
        {
            const auto* Other = Preview.FindFloatCurve(FAnimationCurveIdentifier(Curve.GetName(), ERawCurveTrackTypes::RCT_Float));
            if (!Other || Curve.FloatCurve.GetConstRefOfKeys() != Other->FloatCurve.GetConstRefOfKeys())
            {
                return false;
            }
        }
    }
    return true;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncClosureQaIntegration, "AILipSync.Integration.ClosurePilot",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncClosureQaIntegration::RunTest(const FString& Parameters)
{
    FString JobFile;
    if (!FParse::Value(FCommandLine::Get(), TEXT("AILipSyncClosureJobs="), JobFile))
    {
        AddInfo(TEXT("Pass -AILipSyncClosureJobs=<closure_export.json or closure_preview.json> in the Taro level."));
        return true;
    }
    JobFile = FPaths::ConvertRelativePathToFull(JobFile);
    FPaths::CollapseRelativeDirectories(JobFile);
    const FString Work = FPaths::GetPath(JobFile);
    const FString PrivateRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("AILipSync/ClosurePilot"));
    if (!FPaths::IsUnderDirectory(Work, PrivateRoot))
    {
        AddError(TEXT("Closure pilot work must be under Saved/AILipSync/ClosurePilot."));
        return false;
    }
    FString Json, Schema, Mode;
    TSharedPtr<FJsonObject> Root;
    const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
    if (!FFileHelper::LoadFileToString(Json, *JobFile) ||
        !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid() ||
        !Root->TryGetStringField(TEXT("schema"), Schema) || Schema != TEXT("ailipsync.taro_closure.jobs") ||
        !Root->TryGetStringField(TEXT("mode"), Mode) || (Mode != TEXT("export") && Mode != TEXT("preview")) ||
        FPaths::GetCleanFilename(JobFile) != TEXT("closure_") + Mode + TEXT(".json") ||
        !Root->TryGetArrayField(TEXT("sample_ids"), Values) || Values->Num() > (Mode == TEXT("export") ? 50 : MaxPreviewSamples))
    {
        AddError(TEXT("Invalid closure pilot job list."));
        return false;
    }

    TArray<FString> SampleIds;
    TSet<FString> Seen;
    for (const auto& Value : *Values)
    {
        FString Id;
        if (!Value->TryGetString(Id) || Id.IsEmpty() || Id.Len() > 64 || Seen.Contains(Id.ToLower()))
        {
            AddError(TEXT("Missing or duplicate closure pilot sample ID."));
            return false;
        }
        for (const TCHAR Character : Id)
        {
            if (!((Character >= '0' && Character <= '9') || (Character >= 'A' && Character <= 'Z') ||
                (Character >= 'a' && Character <= 'z') || Character == '_'))
            {
                AddError(TEXT("Invalid closure pilot sample ID."));
                return false;
            }
        }
        Seen.Add(Id.ToLower());
        SampleIds.Add(MoveTemp(Id));
    }

    auto Results = MakeShared<FJsonObject>();
    bool bSuccess = true;
    for (const FString& Id : SampleIds)
    {
        const FString Report = Work / TEXT("bundles") / Id / TEXT("review.qa.json");
        FString Error;
        auto Result = MakeShared<FJsonObject>();
        if (Mode == TEXT("export"))
        {
            if (!ExportOpenLevelClosureQa(Report, Error))
            {
                AddWarning(Id + TEXT(": ") + Error);
                Result->SetStringField(TEXT("error"), Error);
            }
        }
        else
        {
            const IAnimationDataModel* Original = nullptr;
            for (const TCHAR* Variant : {TEXT("original"), TEXT("script"), TEXT("model")})
            {
                ULevelSequence* Preview = BuildOpenLevelClosureQaPreview(Report, Variant, Error);
                if (!Preview || !FPackageName::DoesPackageExist(Preview->GetOutermost()->GetName()))
                {
                    bSuccess = false;
                    AddError(Id + TEXT(" / ") + Variant + TEXT(": ") + Error);
                    Result->SetStringField(TEXT("error"), Error.IsEmpty() ? TEXT("Preview was not saved.") : Error);
                    break;
                }
                const IAnimationDataModel* Current = FaceAnimationModel(*Preview);
                if (!Current || (Original && !SameNonTargetCurves(*Original, *Current)))
                {
                    bSuccess = false;
                    Error = TEXT("Preview changed non-target UE curves or frame timing.");
                    AddError(Id + TEXT(" / ") + Variant + TEXT(": ") + Error);
                    Result->SetStringField(TEXT("error"), Error);
                    break;
                }
                if (!Original)
                {
                    Original = Current;
                }
                Result->SetStringField(Variant, Preview->GetPathName());
            }
            if (!Result->HasField(TEXT("error")))
            {
                Result->SetBoolField(TEXT("non_target_curves_unchanged"), true);
            }
        }
        Results->SetObjectField(Id, Result);
    }

    auto Output = MakeShared<FJsonObject>();
    Output->SetStringField(TEXT("schema"), Schema);
    Output->SetStringField(TEXT("mode"), Mode);
    Output->SetObjectField(TEXT("samples"), Results);
    Json.Reset();
    const FString OutputPath = Work / (TEXT("closure_") + Mode + TEXT("_result.json"));
    if (!FJsonSerializer::Serialize(Output, TJsonWriterFactory<>::Create(&Json)) ||
        !FFileHelper::SaveStringToFile(Json, *OutputPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    {
        AddError(TEXT("Could not save the closure pilot job result."));
        return false;
    }
    return bSuccess;
}
#endif
