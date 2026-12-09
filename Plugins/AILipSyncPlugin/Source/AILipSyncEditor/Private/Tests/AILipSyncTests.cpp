#include "AILipSyncAudio.h"
#include "AILipSyncBake.h"
#include "AILipSyncBackend.h"
#include "AILipSyncDemo.h"
#include "AILipSyncQa.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "Animation/Skeleton.h"
#include "Animation/SkeletalMeshActor.h"
#include "Camera/CameraActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "LevelSequence.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "MovieScene.h"
#include "MovieSceneBinding.h"
#include "MovieSceneMarkedFrame.h"
#include "MovieSceneSection.h"
#include "ReferenceSkeleton.h"
#include "Sections/MovieSceneSkeletalAnimationSection.h"
#include "Sound/SoundWave.h"
#include "Tracks/MovieSceneAudioTrack.h"
#include "Tracks/MovieSceneSkeletalAnimationTrack.h"
#include "UObject/MetaData.h"

using namespace AILipSync;

namespace
{
USkeletalMesh* MakeTestMesh()
{
    USkeletalMesh* Mesh = NewObject<USkeletalMesh>();
    USkeleton* Skeleton = NewObject<USkeleton>();
    {
        FReferenceSkeletonModifier Modifier(Mesh->GetRefSkeleton(), nullptr);
        Modifier.Add(FMeshBoneInfo(TEXT("root"), TEXT("root"), INDEX_NONE), FTransform::Identity);
    }
    if (!Skeleton->MergeAllBonesToBoneTree(Mesh, false))
    {
        return nullptr;
    }
    Mesh->SetSkeleton(Skeleton);
    return Mesh;
}

bool StartsAtZero(const UMovieSceneTrack* Track)
{
    return Track && Track->GetAllSections().Num() == 1 &&
        Track->GetAllSections()[0]->GetInclusiveStartFrame() == FFrameNumber(0);
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncClipBakeTest, "AILipSync.Core.ClipAndBake",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncClipBakeTest::RunTest(const FString& Parameters)
{
    if (!TestEqual(TEXT("Canonical name count"), Channels().Num(), ChannelCount))
    {
        return false;
    }
    TArray<FString> Names, Neutral, Mid, Peak;
    for (int32 Index = ChannelCount - 1; Index >= 0; --Index)
    {
        Names.Add(FString::Printf(TEXT("\"%s\""), *Channels()[Index]));
        Neutral.Add(TEXT("0"));
        const bool bJaw = Channels()[Index] == TEXT("jawOpen");
        Mid.Add(bJaw ? TEXT("0.25") : TEXT("0"));
        Peak.Add(bJaw ? TEXT("0.75") : TEXT("0"));
    }
    const FString Json = FString::Printf(
        TEXT("{\"schema\":\"ailipsync.arkit52.v1\",\"fps\":30,\"channels\":[%s],\"frames\":[[%s],[%s],[%s]]}"),
        *FString::Join(Names, TEXT(",")), *FString::Join(Neutral, TEXT(",")), *FString::Join(Mid, TEXT(",")),
        *FString::Join(Peak, TEXT(",")));

    FClip Clip;
    FString Error;
    if (!TestTrue(TEXT("Parse valid JSON with reversed channel order"), ParseClip(Json, Clip, Error)))
    {
        AddError(Error);
        return false;
    }
    TestEqual(TEXT("Clip fps"), Clip.Fps, 30);
    TestFalse(TEXT("Reject duplicate channel"), ParseClip(Json.Replace(TEXT("jawOpen"), TEXT("jawLeft")), Clip, Error));
    TestFalse(TEXT("Reject unknown channel"), ParseClip(Json.Replace(TEXT("jawOpen"), TEXT("jawGap")), Clip, Error));
    TestFalse(TEXT("Reject out-of-range weight"), ParseClip(Json.Replace(TEXT("0.75"), TEXT("1.25")), Clip, Error));
    TestFalse(TEXT("Reject boolean weight"), ParseClip(Json.Replace(TEXT("0.75"), TEXT("true")), Clip, Error));
    TestFalse(TEXT("Reject fractional frame rate"), ParseClip(Json.Replace(TEXT(":30"), TEXT(":29.5")), Clip, Error));
    if (!TestEqual(TEXT("Invalid input leaves the valid clip intact"), Clip.Frames.Num(), 3))
    {
        return false;
    }

    USkeletalMesh* Mesh = MakeTestMesh();
    if (!TestNotNull(TEXT("Create a mesh with a one-bone skeleton"), Mesh))
    {
        return false;
    }
    USkeleton* Skeleton = Mesh->GetSkeleton();
    const FName Target(TEXT("FaceJaw"));
    Skeleton->AddCurveMetaData(Target, false);
    UAILipSyncRigMap* Map = NewObject<UAILipSyncRigMap>();
    Map->Channels.Add(TEXT("jawOpen"), {Target, EAILipSyncCurveKind::AnimationCurve, 2.0f});
    TArray<FBinding> Bindings;
    TestFalse(TEXT("Direct rig rejects missing morph targets"), ResolveRig(*Mesh, nullptr, Bindings, Error));
    Map->Channels.Add(TEXT("mouthClose"), {Target, EAILipSyncCurveKind::AnimationCurve, 1.0f});
    TestFalse(TEXT("Explicit rig rejects duplicate destinations"), ResolveRig(*Mesh, Map, Bindings, Error));
    Map->Channels.Remove(TEXT("mouthClose"));
    if (!TestTrue(TEXT("Resolve the named skeleton curve"), ResolveRig(*Mesh, Map, Bindings, Error)))
    {
        AddError(Error);
        return false;
    }

    UAnimSequence* Sequence = NewObject<UAnimSequence>();
    Sequence->SetSkeleton(Skeleton);
    if (!TestTrue(TEXT("Write UE animation curves"), WriteCurves(*Sequence, Clip, Bindings, Error)))
    {
        AddError(Error);
        return false;
    }
    const IAnimationDataModel* Model = Sequence->GetDataModel();
    TestEqual(TEXT("Frame intervals"), Model->GetNumberOfFrames(), 2);
    TestEqual(TEXT("Play length"), Sequence->GetPlayLength(), 2.0f / 30.0f);
    const FFloatCurve* Curve = Model->FindFloatCurve(FAnimationCurveIdentifier(Target, ERawCurveTrackTypes::RCT_Float));
    if (TestNotNull(TEXT("Mapped curve from reordered JSON"), Curve))
    {
        TestEqual(TEXT("Apply gain"), Curve->FloatCurve.Eval(1.0f / 30.0f), 0.5f);
        TestEqual(TEXT("Clamp gain to a unit weight"), Curve->FloatCurve.Eval(2.0f / 30.0f), 1.0f);
        TestEqual(TEXT("Linear interpolation"), Curve->FloatCurve.Eval(0.5f / 30.0f), 0.25f);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncMetaHumanPreviewTest, "AILipSync.Core.MetaHumanPreview",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncMetaHumanPreviewTest::RunTest(const FString& Parameters)
{
    USkeletalMesh* Mesh = MakeTestMesh();
    if (!TestNotNull(TEXT("Test face mesh"), Mesh))
    {
        return false;
    }
    TArray<FName> PoseNames{TEXT("Neutral"), TEXT("jawOpen"), TEXT("mouthClose"), TEXT("mouthFunnel"), TEXT("mouthPucker")};
    const TArray<FName> Controls{TEXT("CTRL_expressions_jawOpen"), TEXT("CTRL_expressions_mouthLipsTogetherUL"),
        TEXT("CTRL_expressions_mouthFunnel"), TEXT("CTRL_expressions_mouthLipsPurse")};
    FClip PoseSource;
    PoseSource.Fps = 30;
    PoseSource.Frames.SetNum(PoseNames.Num());
    for (TArray<float>& Frame : PoseSource.Frames)
    {
        Frame.Init(0.0f, ChannelCount);
    }
    FClip Speech;
    Speech.Fps = 30;
    Speech.Frames = PoseSource.Frames;
    TArray<FBinding> Bindings;
    TArray<int32> ARKitIndices;
    for (int32 Index = 0; Index < Controls.Num(); ++Index)
    {
        const int32 ARKitIndex = Channels().IndexOfByKey(PoseNames[Index + 1].ToString());
        if (!TestTrue(TEXT("Known ARKit source"), ARKitIndex != INDEX_NONE))
        {
            return false;
        }
        ARKitIndices.Add(ARKitIndex);
        PoseSource.Frames[Index + 1][ARKitIndex] = 1.0f;
        Speech.Frames[Index + 1][ARKitIndex] = 0.75f;
        Bindings.Add({ARKitIndex, {Controls[Index], EAILipSyncCurveKind::AnimationCurve, 1.0f}});
    }
    // In stock UE 5.5 MetaHuman, MouthClose is not a named pose.
    PoseNames[2] = TEXT("LipReference");
    const FName ExtraLipControls[]{TEXT("CTRL_expressions_mouthLipsTogetherUR"),
        TEXT("CTRL_expressions_mouthLipsTogetherDL"), TEXT("CTRL_expressions_mouthLipsTogetherDR")};
    for (FName Control : ExtraLipControls)
    {
        Bindings.Add({ARKitIndices[1], {Control, EAILipSyncCurveKind::AnimationCurve, 1.0f}});
    }
    Speech.Frames.Add(PoseSource.Frames[0]);
    Speech.Frames.Add(PoseSource.Frames[0]);
    Speech.Frames.Last()[ARKitIndices[0]] = 0.6f;
    Speech.Frames.Last()[ARKitIndices[1]] = 0.4f;

    auto* Source = NewObject<UAnimSequence>();
    Source->SetSkeleton(Mesh->GetSkeleton());
    FString Error;
    if (!TestTrue(TEXT("Build pose source"), WriteCurves(*Source, PoseSource, Bindings, Error)))
    {
        AddError(Error);
        return false;
    }
    auto* Pose = NewObject<UPoseAsset>();
    Pose->CreatePoseFromAnimation(Source, &PoseNames);
    auto* Animation = NewObject<UAnimSequence>();
    Animation->SetSkeleton(Mesh->GetSkeleton());
    if (!TestTrue(TEXT("Bake ARKit into native expression controls"), WriteFacePoseCurves(*Animation, *Pose, Speech, Error)))
    {
        AddError(Error);
        return false;
    }
    const auto* Model = Animation->GetDataModel();
    TestEqual(TEXT("Only output native tracks"), Model->GetFloatCurves().Num(),
        Controls.Num() + static_cast<int32>(UE_ARRAY_COUNT(ExtraLipControls)));
    TestEqual(TEXT("Preserve source length"), Model->GetNumberOfFrames(), Speech.Frames.Num() - 1);
    for (int32 Index = 0; Index < Controls.Num(); ++Index)
    {
        const auto* Curve = Model->FindFloatCurve(FAnimationCurveIdentifier(Controls[Index], ERawCurveTrackTypes::RCT_Float));
        if (TestNotNull(TEXT("Has native track"), Curve))
        {
            TestEqual(TEXT("Fractional pose weight"), Curve->FloatCurve.Eval(float(Index + 1) / 30.0f), 0.75f);
            TestEqual(TEXT("Neutral frame clears previous weights"), Curve->FloatCurve.Eval(5.0f / 30.0f), 0.0f);
            const float Simultaneous = Index == 0 ? 0.6f : Index == 1 ? 0.4f : 0.f;
            TestEqual(TEXT("Jaw and mouth closure remain independently driven"), Curve->FloatCurve.Eval(6.0f / 30.0f), Simultaneous);
        }
    }
    auto* WrongAnimation = NewObject<UAnimSequence>();
    WrongAnimation->SetSkeleton(NewObject<USkeleton>());
    TestFalse(TEXT("Reject a mismatched face skeleton"), WriteFacePoseCurves(*WrongAnimation, *Pose, Speech, Error));
    for (FName Control : ExtraLipControls)
    {
        const auto* Curve = Model->FindFloatCurve(FAnimationCurveIdentifier(Control, ERawCurveTrackTypes::RCT_Float));
        if (TestNotNull(Control.ToString(), Curve))
        {
            TestEqual(TEXT("Drive all stock lip-together controls"), Curve->FloatCurve.Eval(6.0f / 30.0f), 0.4f);
        }
    }

    auto* Wave = NewObject<USoundWave>();
    Wave->Duration = 2.0f;
    UWorld* World = UWorld::CreateWorld(EWorldType::EditorPreview, false, NAME_None, GetTransientPackage());
    ON_SCOPE_EXIT { World->DestroyWorld(false); };
    auto* Actor = World->SpawnActor<ASkeletalMeshActor>();
    auto* Camera = World->SpawnActor<ACameraActor>();
    if (!TestNotNull(TEXT("Test character"), Actor) || !TestNotNull(TEXT("Test camera"), Camera))
    {
        return false;
    }
    auto* Face = Actor->GetSkeletalMeshComponent();
    // This in-memory fixture deliberately has a Skeleton but no renderable geometry.
    AddExpectedMessagePlain(TEXT("has no render data"), ELogVerbosity::Warning);
    Face->SetSkeletalMesh(Mesh);
    auto* Sequence = NewObject<ULevelSequence>();
    if (!TestTrue(TEXT("Build sequence with face, audio and camera"), ConfigurePreviewSequence(*Sequence, *Face, *Camera, *Animation, *Wave, Error)))
    {
        AddError(Error);
        return false;
    }
    auto* Scene = Sequence->GetMovieScene();
    TestEqual(TEXT("Three possessable bindings"), Scene->GetPossessableCount(), 3);
    TestNotNull(TEXT("Camera cut track"), Scene->GetCameraCutTrack());
    TestEqual(TEXT("Sequence includes full sound duration"), Scene->GetPlaybackRange().GetUpperBoundValue(), FFrameNumber(48000));
    const auto* FaceBinding = Scene->GetBindings().FindByPredicate(
        [](const FMovieSceneBinding& Binding) { return Binding.GetName() == TEXT("Face"); });
    TestTrue(TEXT("Audio section starts at zero"), StartsAtZero(Scene->FindTrack<UMovieSceneAudioTrack>()));
    TestTrue(TEXT("Facial animation section starts at zero"),
        FaceBinding && StartsAtZero(Scene->FindTrack<UMovieSceneSkeletalAnimationTrack>(FaceBinding->GetObjectGuid())));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncModelParametersTest, "AILipSync.Core.ModelParameters",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncModelParametersTest::RunTest(const FString& Parameters)
{
    const FString Json = TEXT("{\"schema\":\"ailipsync.claire.parameters.v1\",\"model\":\"test\",")
        TEXT("\"emotions\":[{\"name\":\"sadness\",\"default\":0.25},{\"name\":\"joy\",\"default\":0}],")
        TEXT("\"skin\":{\"upper-face-strength\":1,\"lower-face-strength\":1.25,")
        TEXT("\"upper-face-smoothing\":0.001,\"lower-face-smoothing\":0.006}}");
    FInferenceParameters Parsed;
    FString Error;
    if (!TestTrue(TEXT("Read model parameter description"), ParseBackendDescription(Json, Parsed, Error)))
    {
        AddError(Error);
        return false;
    }
    TestEqual(TEXT("Preserve declaration order"), Parsed.Emotions[0].Name, FString(TEXT("sadness")));
    TestEqual(TEXT("Second native name"), Parsed.Emotions[1].Name, FString(TEXT("joy")));
    TestEqual(TEXT("Load declared emotion default"), Parsed.Emotions[0].Value, 0.25f);
    TestEqual(TEXT("Load declared skin default"), Parsed.Skin[1].Value, 1.25f);
    Parsed.Emotions[0].Value = 0.8f;
    Parsed.Emotions[1].Value = 0.7f;
    Parsed.Skin[3].Value = 0.05f;
    Parsed.ResetValues();
    TestEqual(TEXT("Reset first emotion"), Parsed.Emotions[0].Value, 0.25f);
    TestEqual(TEXT("Reset second emotion"), Parsed.Emotions[1].Value, 0.f);
    TestEqual(TEXT("Reset SDK smoothing"), Parsed.Skin[3].Value, 0.006f);
    TestFalse(TEXT("Reject repeated emotion names"),
        ParseBackendDescription(Json.Replace(TEXT("\"joy\""), TEXT("\"sadness\"")), Parsed, Error));
    TestFalse(TEXT("Reject out-of-range smoothing default"),
        ParseBackendDescription(Json.Replace(TEXT("0.006"), TEXT("0.6")), Parsed, Error));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncOfflineTest, "AILipSync.Integration.LocalBackend",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncOfflineTest::RunTest(const FString& Parameters)
{
    FString Wav;
    if (!FParse::Value(FCommandLine::Get(), TEXT("AILipSyncTestWav="), Wav))
    {
        AddInfo(TEXT("Skipped external inference. Set the backend and pass -AILipSyncTestWav=<spoken WAV> to enable."));
        return true;
    }
    FClip Clip;
    FString Error;
    if (!TestTrue(TEXT("Invoke configured offline executable and parse WAV-derived JSON"), RunBackend(Wav, Clip, Error)))
    {
        AddError(Error);
        return false;
    }
    const int32 JawOpen = Channels().IndexOfByKey(TEXT("jawOpen"));
    float Min = 1.0f;
    float Max = 0.0f;
    for (const TArray<float>& Frame : Clip.Frames)
    {
        Min = FMath::Min(Min, Frame[JawOpen]);
        Max = FMath::Max(Max, Frame[JawOpen]);
    }
    TestTrue(TEXT("Spoken audio produces changing jawOpen weights"), Max - Min > 0.01f);
    AddInfo(FString::Printf(TEXT("Inference produced %d frames at %d fps, jawOpen range %.4f–%.4f."), Clip.Frames.Num(), Clip.Fps, Min, Max));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncOfflineParametersTest, "AILipSync.Integration.NativeParameters",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncOfflineParametersTest::RunTest(const FString& Unused)
{
    FString Wav;
    if (!FParse::Value(FCommandLine::Get(), TEXT("AILipSyncTestWav="), Wav))
    {
        AddInfo(TEXT("Skipped external inference. Pass -AILipSyncTestWav=<spoken WAV> to enable."));
        return true;
    }
    FInferenceParameters Options;
    FString Error;
    FClip Baseline, WithParameters;
    if (!DescribeBackend(Options, Error) || !RunBackend(Wav, Baseline, Error, &Options))
    {
        AddError(Error);
        return false;
    }
    auto* Joy = Options.Emotions.FindByPredicate([](const FInferenceParameter& It) { return It.Name == TEXT("joy"); });
    auto* Anger = Options.Emotions.FindByPredicate([](const FInferenceParameter& It) { return It.Name == TEXT("anger"); });
    if (!TestNotNull(TEXT("Claire native joy channel"), Joy) || !TestNotNull(TEXT("Claire native anger channel"), Anger))
    {
        return false;
    }
    Joy->Value = 0.65f;
    Anger->Value = 0.55f;
    Options.Skin[3].Value = 0.04f;
    if (!RunBackend(Wav, WithParameters, Error, &Options))
    {
        AddError(Error);
        return false;
    }
    if (!TestEqual(TEXT("Same frame count"), WithParameters.Frames.Num(), Baseline.Frames.Num()))
    {
        return false;
    }
    TestEqual(TEXT("Same frame rate"), WithParameters.Fps, Baseline.Fps);
    float Difference = 0;
    for (int32 Frame = 0; Frame < Baseline.Frames.Num(); ++Frame)
    {
        for (int32 Channel = 0; Channel < ChannelCount; ++Channel)
        {
            Difference = FMath::Max(Difference, FMath::Abs(
                WithParameters.Frames[Frame][Channel] - Baseline.Frames[Frame][Channel]));
        }
    }
    TestTrue(TEXT("Native parameter changes reach the local model"), Difference > 0.01f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncProductionPreviewTest, "AILipSync.Integration.DemoAssets",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncProductionPreviewTest::RunTest(const FString& Unused)
{
    FString Wav;
    if (!FParse::Param(FCommandLine::Get(), TEXT("AILipSyncTestDemoAssets")) ||
        !FParse::Value(FCommandLine::Get(), TEXT("AILipSyncTestWav="), Wav))
    {
        AddInfo(TEXT("Skipped asset-writing smoke test. In a disposable Taro project pass -AILipSyncTestDemoAssets and -AILipSyncTestWav."));
        return true;
    }

    FInferenceParameters Options;
    FString Error;
    if (!DescribeBackend(Options, Error))
    {
        AddError(Error);
        return false;
    }
    const auto GetFaceAnimation = [](ULevelSequence& Preview) -> UAnimSequence*
    {
        for (const FMovieSceneBinding& Binding : Preview.GetMovieScene()->GetBindings())
        {
            if (const auto* Track = Preview.GetMovieScene()->FindTrack<UMovieSceneSkeletalAnimationTrack>(Binding.GetObjectGuid()))
            {
                if (Track->GetAllSections().Num() == 1)
                {
                    const auto* Section = Cast<UMovieSceneSkeletalAnimationSection>(Track->GetAllSections()[0]);
                    return Section ? Cast<UAnimSequence>(Section->Params.Animation) : nullptr;
                }
            }
        }
        return nullptr;
    };

    ULevelSequence* Baseline = BuildDemoPreview(Wav, &Options, Error);
    if (!TestNotNull(TEXT("Build and save default Taro preview"), Baseline))
    {
        AddError(Error);
        return false;
    }
    auto* Joy = Options.Emotions.FindByPredicate([](const FInferenceParameter& It) { return It.Name == TEXT("joy"); });
    if (!TestNotNull(TEXT("Resolve Claire's native joy input"), Joy))
    {
        return false;
    }
    Joy->Value = 0.8f;
    ULevelSequence* Emoted = BuildDemoPreview(Wav, &Options, Error);
    if (!TestNotNull(TEXT("Build and save joy Taro preview"), Emoted))
    {
        AddError(Error);
        return false;
    }
    UAnimSequence* DefaultFace = GetFaceAnimation(*Baseline);
    UAnimSequence* JoyFace = GetFaceAnimation(*Emoted);
    if (!TestNotNull(TEXT("Default animation binding"), DefaultFace) || !TestNotNull(TEXT("Joy animation binding"), JoyFace))
    {
        return false;
    }
    TestNotEqual(TEXT("A new sequence is saved without replacing the previous preview"), Emoted->GetPathName(), Baseline->GetPathName());
    TestEqual(TEXT("Same length after emotion change"), JoyFace->GetPlayLength(), DefaultFace->GetPlayLength());
    for (UObject* Asset : {static_cast<UObject*>(Baseline), static_cast<UObject*>(Emoted), static_cast<UObject*>(JoyFace)})
    {
        TestTrue(TEXT("Generated package exists on disk"), FPackageName::DoesPackageExist(Asset->GetOutermost()->GetName()));
    }
    UMetaData* Meta = JoyFace->GetOutermost()->GetMetaData();
    TestTrue(TEXT("Audio fingerprint recorded"), !FString(Meta->GetValue(JoyFace, TEXT("AILipSync.AudioMD5"))).IsEmpty());
    TestEqual(TEXT("Actual model and parameter snapshot recorded"),
        FString(Meta->GetValue(JoyFace, TEXT("AILipSync.Parameters"))), Options.ToJson());

    const auto& DefaultCurves = DefaultFace->GetDataModel()->GetFloatCurves();
    const auto& JoyCurves = JoyFace->GetDataModel()->GetFloatCurves();
    if (!TestEqual(TEXT("Same RigLogic channel count"), JoyCurves.Num(), DefaultCurves.Num()))
    {
        return false;
    }
    float Difference = 0.f;
    for (int32 CurveIndex = 0; CurveIndex < JoyCurves.Num(); ++CurveIndex)
    {
        for (int32 Sample = 0; Sample <= 60; ++Sample)
        {
            const float Time = JoyFace->GetPlayLength() * Sample / 60.f;
            Difference = FMath::Max(Difference, FMath::Abs(JoyCurves[CurveIndex].FloatCurve.Eval(Time) -
                DefaultCurves[CurveIndex].FloatCurve.Eval(Time)));
        }
    }
    TestTrue(TEXT("Native emotion survives conversion to Taro's RigLogic curves"), Difference > 0.01f);
    return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncQaBundleTest, "AILipSync.Core.QaBundle",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncQaBundleTest::RunTest(const FString& Unused)
{
    const FString Parent = FPaths::ProjectIntermediateDir() / TEXT("AILipSync");
    IFileManager::Get().MakeDirectory(*Parent, true);
    const FString Dir = FPaths::CreateTempFilename(*Parent, TEXT("QaTest"));
    IFileManager::Get().MakeDirectory(*Dir);
    const FString Report = Dir / TEXT("review.qa.json");
    const FString Audio = Dir / TEXT("input.wav");
    const FString Curves = Dir / TEXT("curves.json");
    ON_SCOPE_EXIT
    {
        for (const FString& Path : {Report, Audio, Curves})
        {
            IFileManager::Get().Delete(*Path);
        }
        IFileManager::Get().DeleteDirectory(*Dir);
    };

    TArray<int16> Samples;
    Samples.AddZeroed(16000);
    TArray<uint8> Wav;
    FString Error;
    if (!MakeInferenceWav(Samples, 16000, 1, Wav, Error) || !FFileHelper::SaveArrayToFile(Wav, *Audio))
    {
        AddError(TEXT("Could not create the test WAV."));
        return false;
    }
    TArray<FString> Names, Values;
    for (const FString& Name : Channels())
    {
        Names.Add(FString::Printf(TEXT("\"%s\""), *Name));
        Values.Add(TEXT("0"));
    }
    const FString Row = FString::Join(Values, TEXT(","));
    const FString Clip = FString::Printf(
        TEXT("{\"schema\":\"ailipsync.arkit52.v1\",\"fps\":2,\"channels\":[%s],\"frames\":[[%s],[%s],[%s]]}"),
        *FString::Join(Names, TEXT(",")), *Row, *Row, *Row);
    if (!TestTrue(TEXT("Write fixture curves"), FFileHelper::SaveStringToFile(Clip, *Curves)))
    {
        return false;
    }
    const FString AudioHash = LexToString(FMD5Hash::HashFile(*Audio));
    const FString CurveHash = LexToString(FMD5Hash::HashFile(*Curves));
    const auto Write = [&](const FString& Hash, double Seconds)
    {
        return FFileHelper::SaveStringToFile(FString::Printf(
            TEXT("{\"schema\":\"ailipsync.qa.v1\",\"sample_id\":\"fixture\",\"transcript\":\"爸\",")
            TEXT("\"audio_md5\":\"%s\",\"curve_md5\":\"%s\",\"alignment_status\":\"aligned\",")
            TEXT("\"events\":[{\"phone\":\"b\",\"word\":\"爸\",\"status\":\"suspect\",\"anchor_s\":%f},")
            TEXT("{\"phone\":\"p\",\"status\":\"clear\"},{\"phone\":\"m\",\"status\":\"unassessed\"}]}"),
            *AudioHash, *Hash, Seconds), *Report, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
    };
    FQaBundle Bundle;
    if (!Write(CurveHash, 0.5) || !TestTrue(TEXT("Load matching QA bundle"), LoadQaBundle(Report, Bundle, Error)))
    {
        AddError(Error);
        return false;
    }
    TestEqual(TEXT("Only suspects create marks"), Bundle.Issues.Num(), 1);
    TestEqual(TEXT("Unassessed is not passed"), Bundle.Unassessed, 1);
    UMovieScene* Scene = NewObject<UMovieScene>();
    Scene->SetTickResolutionDirectly(FFrameRate(24000, 1));
    Scene->SetPlaybackRange(FFrameNumber(0), 24000);
    AddQaMarkers(*Scene, Bundle);
    if (TestEqual(TEXT("One marker"), Scene->GetMarkedFrames().Num(), 1))
    {
        TestEqual(TEXT("Mark is on the 24 kHz timebase, not the display rate"),
            Scene->GetMarkedFrames()[0].FrameNumber.Value, 12000);
    }
    TestTrue(TEXT("Write mismatched fixture"), Write(FString::ChrN(32, TEXT('0')), 0.5));
    TestFalse(TEXT("Reject mismatched curve hash"), LoadQaBundle(Report, Bundle, Error));
    TestTrue(TEXT("Write out-of-bounds fixture"), Write(CurveHash, 1.01));
    TestFalse(TEXT("Reject mark past end of clip"), LoadQaBundle(Report, Bundle, Error));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncQaPreviewTest, "AILipSync.Integration.QaPreview",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncQaPreviewTest::RunTest(const FString& Unused)
{
    FString Report, Folder;
    TArray<FString> Reports;
    if (FParse::Value(FCommandLine::Get(), TEXT("AILipSyncTestQa="), Report))
    {
        Reports.Add(Report);
    }
    else if (FParse::Value(FCommandLine::Get(), TEXT("AILipSyncTestQaDir="), Folder))
    {
        IFileManager::Get().FindFilesRecursive(Reports, *Folder, TEXT("review.qa.json"), true, false);
        if (Reports.IsEmpty())
        {
            AddError(TEXT("No QA reports were found in the requested directory."));
            return false;
        }
        Reports.Sort();
    }
    else
    {
        AddInfo(TEXT("Pass -AILipSyncTestQa=<review.qa.json> in the Taro demo to verify the saved QA preview."));
        return true;
    }

    for (const FString& Path : Reports)
    {
        FQaBundle Bundle;
        FString Error;
        ULevelSequence* Preview = BuildQaDemoPreview(Path, Bundle, Error);
        if (!TestNotNull(TEXT("Bake and save the previously computed QA curves"), Preview))
        {
            AddError(Path + TEXT(": ") + Error);
            return false;
        }
        TestTrue(TEXT("QA sequence is saved"), FPackageName::DoesPackageExist(Preview->GetOutermost()->GetName()));
        const UMovieScene* Scene = Preview->GetMovieScene();
        TestEqual(TEXT("Saved mark count agrees with the report"), Scene->GetMarkedFrames().Num(), Bundle.Issues.Num());
        TestTrue(TEXT("Sound starts at zero"), StartsAtZero(Scene->FindTrack<UMovieSceneAudioTrack>()));
        AddInfo(FString::Printf(TEXT("QA sequence: %s"), *Preview->GetPathName()));
    }
    return true;
}
#endif
