#include "AILipSyncBake.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "UObject/MetaData.h"
#include "UObject/SavePackage.h"

using namespace AILipSync;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncCrossCharacterTest, "AILipSync.Integration.CrossCharacter",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncCrossCharacterTest::RunTest(const FString& Parameters)
{
    FString Work;
    if (!FParse::Value(FCommandLine::Get(), TEXT("AILipSyncCrossCharacterWork="), Work))
    {
        AddInfo(TEXT("Skipped asset-writing test. Supply a work directory with curves.json via -AILipSyncCrossCharacterWork."));
        return true;
    }
    const FString CurvesPath = Work / TEXT("curves.json");
    const FString ReceiptPath = Work / TEXT("bakes.txt");
    if (FPaths::FileExists(ReceiptPath))
    {
        AddError(TEXT("Use a new cross-character work directory to avoid reusing stale capture inputs."));
        return false;
    }

    FClip Clip;
    FString Error;
    if (!TestTrue(TEXT("Read a single ARKit clip"), LoadClip(CurvesPath, Clip, Error)))
    {
        AddError(Error);
        return false;
    }

    auto* Pose = LoadObject<UPoseAsset>(nullptr,
        TEXT("/Game/MetaHumans/Common/Common/Mocap/mh_arkit_mapping_pose.mh_arkit_mapping_pose"));
    auto* Taro = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/MetaHumans/Taro/Face/Taro_FaceMesh.Taro_FaceMesh"));
    auto* Ada = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/MetaHumans/Ada/Face/Ada_FaceMesh.Ada_FaceMesh"));
    if (!TestNotNull(TEXT("Shared ARKit Pose Asset"), Pose) || !TestNotNull(TEXT("Taro face mesh"), Taro) ||
        !TestNotNull(TEXT("Ada face mesh"), Ada))
    {
        return false;
    }
    if (!TestTrue(TEXT("Distinct face meshes use the Pose Asset's skeleton"),
        Ada != Taro && Ada->GetSkeleton() == Pose->GetSkeleton() && Taro->GetSkeleton() == Pose->GetSkeleton()))
    {
        return false;
    }

    const FString CurveHash = LexToString(FMD5Hash::HashFile(*CurvesPath));
    TArray<FString> Receipt{CurveHash};
    const FName JawName(TEXT("CTRL_expressions_jawOpen"));
    for (USkeletalMesh* Mesh : {Taro, Ada})
    {
        auto* Map = NewObject<UAILipSyncRigMap>();
        Map->TargetMesh = Mesh;
        Map->FacePoseAsset = Pose;
        auto* Animation = BakeAsset(*Mesh, Map, Clip, Mesh->GetName(), Error,
            TEXT("/Game/AILipSync/Generated/CrossCharacter"));
        if (!TestNotNull(TEXT("Bake the clip for the selected mesh"), Animation))
        {
            AddError(Error);
            return false;
        }

        const IAnimationDataModel* Model = Animation->GetDataModel();
        const FFloatCurve* Jaw = Model->FindFloatCurve(
            FAnimationCurveIdentifier(JawName, ERawCurveTrackTypes::RCT_Float));
        const float First = Jaw ? Jaw->FloatCurve.Eval(0.f) : 0.f;
        const auto& Tracks = Model->GetFloatCurves();
        const bool bCurveValid = Jaw && Jaw->FloatCurve.GetConstRefOfKeys().ContainsByPredicate(
            [First](const FRichCurveKey& Key) { return FMath::Abs(Key.Value - First) > 0.01f; });
        if (!TestTrue(TEXT("Nonconstant RigLogic jaw control, native tracks and unchanged length"),
            bCurveValid && Tracks.Num() > 1 &&
            Model->GetNumberOfFrames() == Clip.Frames.Num() - 1 &&
            Model->GetFrameRate() == FFrameRate(Clip.Fps, 1) &&
            Animation->GetSkeleton() == Mesh->GetSkeleton() && Animation->GetPreviewMesh() == Mesh))
        {
            return false;
        }

        UPackage* Package = Animation->GetOutermost();
        Package->GetMetaData()->SetValue(Animation, TEXT("AILipSync.CurveMD5"), *CurveHash);
        FSavePackageArgs Args;
        Args.TopLevelFlags = RF_Public | RF_Standalone;
        const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(),
            FPackageName::GetAssetPackageExtension());
        if (!TestTrue(TEXT("Save the separately baked animation"),
            UPackage::SavePackage(Package, Animation, *Filename, Args)))
        {
            return false;
        }
        Receipt.Add(Animation->GetPathName());
        AddInfo(FString::Printf(TEXT("%s: %d native controls, %d source frames at %d fps."),
            *Mesh->GetName(), Tracks.Num(), Clip.Frames.Num(), Clip.Fps));
    }
    return TestTrue(TEXT("Write shared-clip hash and both animation paths"),
        FFileHelper::SaveStringArrayToFile(Receipt, *ReceiptPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));
}
#endif
