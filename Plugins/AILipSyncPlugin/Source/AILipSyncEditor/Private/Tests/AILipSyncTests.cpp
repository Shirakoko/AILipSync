#include "AILipSyncAudio.h"
#include "AILipSyncBake.h"
#include "Audio.h"
#include "AILipSyncBackend.h"
#include "AILipSyncPreview.h"
#include "AILipSyncQa.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "Animation/Skeleton.h"
#include "Animation/SkeletalMeshActor.h"
#include "Camera/CameraActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "LevelSequence.h"
#include "LevelSequencePlayer.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "MovieScene.h"
#include "MovieSceneMarkedFrame.h"
#include "MovieSceneSpawnable.h"
#include "ReferenceSkeleton.h"
#include "Sections/MovieSceneAudioSection.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "Sound/SoundWave.h"
#include "Tracks/MovieSceneAudioTrack.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "Tracks/MovieSceneSkeletalAnimationTrack.h"
#include "Tracks/MovieSceneSpawnTrack.h"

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
    TestFalse(TEXT("Reject duplicate channel"), ParseClip(Json.Replace(TEXT("jawOpen"), TEXT("jawLeft")), Clip, Error));
    TestFalse(TEXT("Reject out-of-range weight"), ParseClip(Json.Replace(TEXT("0.75"), TEXT("1.25")), Clip, Error));

    USkeletalMesh* Mesh = MakeTestMesh();
    if (!TestNotNull(TEXT("Create a mesh with a one-bone skeleton"), Mesh))
    {
        return false;
    }
    USkeleton* Skeleton = Mesh->GetSkeleton();
    const FName Target(TEXT("FaceJaw"));
    Skeleton->AddCurveMetaData(Target, false);
    UAILipSyncRigMap* Map = NewObject<UAILipSyncRigMap>();
    Map->Channels.Add(TEXT("jawOpen"), FAILipSyncCurveBinding{
        .Kind = EAILipSyncCurveKind::AnimationCurve, .TargetCurve = Target, .Gain = 2.0f});
    const TArray<FString> Listed = Map->GetChannelOptions();
    Map->Channels.Add(TEXT("jawGap"), FAILipSyncCurveBinding{});
    const TArray<FString> WithUnknown = Map->GetChannelOptions();
    Map->Channels.Remove(TEXT("jawGap"));
    TArray<FName> CurveNames;
    CollectRigTargetNames(Mesh, EAILipSyncCurveKind::AnimationCurve, CurveNames);
    if (!TestEqual(TEXT("Channel dropdown lists the Claire channels"), Listed.Num(), ChannelCount) ||
        !TestTrue(TEXT("Channel dropdown keeps a saved name outside the 52"), WithUnknown.Contains(TEXT("jawGap"))) ||
        !TestTrue(TEXT("Animation curve dropdown reads skeleton curves"), CurveNames.Contains(Target)))
    {
        return false;
    }
    TArray<FBinding> Bindings;
    TestFalse(TEXT("Direct rig rejects missing morph targets"), ResolveRig(*Mesh, nullptr, Bindings, Error));
    Map->Channels.Add(TEXT("mouthClose"), FAILipSyncCurveBinding{
        .Kind = EAILipSyncCurveKind::AnimationCurve, .TargetCurve = Target, .Gain = 1.0f});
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
    const FFloatCurve* Curve = Model->FindFloatCurve(FAnimationCurveIdentifier(Target, ERawCurveTrackTypes::RCT_Float));
    if (TestNotNull(TEXT("Mapped curve from reordered JSON"), Curve))
    {
        TestEqual(TEXT("Apply gain"), Curve->FloatCurve.Eval(1.0f / 30.0f), 0.5f);
        TestEqual(TEXT("Clamp gain to a unit weight"), Curve->FloatCurve.Eval(2.0f / 30.0f), 1.0f);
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
        if (ARKitIndex == INDEX_NONE)
        {
            AddError(TEXT("Missing ARKit source."));
            return false;
        }
        ARKitIndices.Add(ARKitIndex);
        PoseSource.Frames[Index + 1][ARKitIndex] = 1.0f;
        Speech.Frames[Index + 1][ARKitIndex] = 0.75f;
        Bindings.Add({ARKitIndex, FAILipSyncCurveBinding{
            .Kind = EAILipSyncCurveKind::AnimationCurve, .TargetCurve = Controls[Index], .Gain = 1.0f}});
    }
    // In stock UE 5.5 MetaHuman, MouthClose is not a named pose.
    PoseNames[2] = TEXT("LipReference");
    const FName ExtraLipControls[]{TEXT("CTRL_expressions_mouthLipsTogetherUR"),
        TEXT("CTRL_expressions_mouthLipsTogetherDL"), TEXT("CTRL_expressions_mouthLipsTogetherDR")};
    for (FName Control : ExtraLipControls)
    {
        Bindings.Add({ARKitIndices[1], FAILipSyncCurveBinding{
            .Kind = EAILipSyncCurveKind::AnimationCurve, .TargetCurve = Control, .Gain = 1.0f}});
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
    const auto* Jaw = Model->FindFloatCurve(FAnimationCurveIdentifier(Controls[0], ERawCurveTrackTypes::RCT_Float));
    if (TestNotNull(TEXT("Jaw control"), Jaw))
    {
        TestEqual(TEXT("Fractional pose weight"), Jaw->FloatCurve.Eval(1.0f / 30.0f), 0.75f);
    }
    for (FName Control : ExtraLipControls)
    {
        const auto* Curve = Model->FindFloatCurve(FAnimationCurveIdentifier(Control, ERawCurveTrackTypes::RCT_Float));
        if (TestNotNull(Control.ToString(), Curve))
        {
            TestEqual(TEXT("Drive all stock lip-together controls"), Curve->FloatCurve.Eval(6.0f / 30.0f), 0.4f);
        }
    }

    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncSpawnablePreviewTest, "AILipSync.Core.SpawnablePreview",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncSpawnablePreviewTest::RunTest(const FString& Parameters)
{
    auto* Mesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
    if (!TestNotNull(TEXT("Load a stock skeletal mesh with render data"), Mesh))
    {
        return false;
    }
    auto* Animation = NewObject<UAnimSequence>();
    Animation->SetSkeleton(Mesh->GetSkeleton());
    FClip Clip;
    Clip.Fps = 30;
    Clip.Frames.SetNum(3);
    for (TArray<float>& Frame : Clip.Frames)
    {
        Frame.Init(0.0f, ChannelCount);
    }
    auto* Wave = NewObject<USoundWave>();
    Wave->Duration = 2.0f;
    auto* Sequence = NewObject<ULevelSequence>();
    FString Error;
    if (!WriteCurves(*Animation, Clip, {}, Error) ||
        !TestTrue(TEXT("Build a sequence without any level actors"), ConfigurePreviewSequence(*Sequence, *Mesh, *Animation, *Wave, Error)))
    {
        AddError(Error);
        return false;
    }
    auto* Scene = Sequence->GetMovieScene();
    TestEqual(TEXT("Sequence includes full sound duration"), Scene->GetPlaybackRange().GetUpperBoundValue(), FFrameNumber(48000));
    TestEqual(TEXT("No bindings to placed actors"), Scene->GetPossessableCount(), 0);
    TestEqual(TEXT("Mesh, camera, and light are spawned by Sequencer"), Scene->GetSpawnableCount(), 3);

    FGuid MeshId, CameraId, LightId;
    for (int32 Index = 0; Index < Scene->GetSpawnableCount(); ++Index)
    {
        const FMovieSceneSpawnable& Spawnable = Scene->GetSpawnable(Index);
        const UObject* Template = Spawnable.GetObjectTemplate();
        if (!TestNotNull(TEXT("Each spawnable has an actor template"), Template))
        {
            return false;
        }
        TestNotNull(TEXT("Each object has a Spawn track"), Scene->FindTrack<UMovieSceneSpawnTrack>(Spawnable.GetGuid()));
        if (Template->IsA<ASkeletalMeshActor>()) { MeshId = Spawnable.GetGuid(); }
        if (Template->IsA<ACameraActor>()) { CameraId = Spawnable.GetGuid(); }
        if (Template->IsA<ADirectionalLight>()) { LightId = Spawnable.GetGuid(); }
    }
    auto* AnimTrack = Scene->FindTrack<UMovieSceneSkeletalAnimationTrack>(MeshId);
    auto* AudioTrack = Scene->FindTrack<UMovieSceneAudioTrack>();
    auto* CutTrack = Cast<UMovieSceneCameraCutTrack>(Scene->GetCameraCutTrack());
    if (!TestTrue(TEXT("All three timeline tracks have one section"),
        AnimTrack && AnimTrack->GetAllSections().Num() == 1 && AudioTrack && AudioTrack->GetAllSections().Num() == 1 &&
        CutTrack && CutTrack->GetAllSections().Num() == 1))
    {
        return false;
    }
    const auto* AudioSection = CastChecked<UMovieSceneAudioSection>(AudioTrack->GetAllSections()[0]);
    const auto* CameraCut = CastChecked<UMovieSceneCameraCutSection>(CutTrack->GetAllSections()[0]);
    TestEqual(TEXT("Audio starts at frame zero"), AudioSection->GetInclusiveStartFrame(), FFrameNumber(0));
    TestEqual(TEXT("Animation starts at frame zero"), AnimTrack->GetAllSections()[0]->GetInclusiveStartFrame(), FFrameNumber(0));
    TestEqual(TEXT("Camera cut targets the spawned camera"), CameraCut->GetCameraBindingID().GetGuid(), CameraId);
    TestTrue(TEXT("Audio track uses the source wave"), AudioSection->GetSound() == Wave);

    // Exercise actual spawn/cleanup in a world with no stage. The stub wave has no PCM to play.
    AudioTrack->SetEvalDisabled(true);
    UWorld* World = UWorld::CreateWorld(EWorldType::EditorPreview, false, NAME_None, GetTransientPackage());
    GEngine->CreateNewWorldContext(EWorldType::EditorPreview).SetCurrentWorld(World);
    ON_SCOPE_EXIT
    {
        World->DestroyWorld(false);
        GEngine->DestroyWorldContext(World);
    };
    ALevelSequenceActor* PlayerActor = nullptr;
    ULevelSequencePlayer* Player = ULevelSequencePlayer::CreateLevelSequencePlayer(World, Sequence, {}, PlayerActor);
    if (!TestNotNull(TEXT("Create an evaluation player"), Player))
    {
        return false;
    }
    Player->Play();
    Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(1), EUpdatePositionMethod::Jump));
    const auto MeshObjects = Player->GetBoundObjects(UE::MovieScene::FRelativeObjectBindingID(MeshId));
    auto* MeshActor = MeshObjects.Num() == 1 ? Cast<ASkeletalMeshActor>(MeshObjects[0]) : nullptr;
    if (TestNotNull(TEXT("Evaluation spawns the mesh actor"), MeshActor))
    {
        TestTrue(TEXT("Spawned actor uses the selected mesh"),
            MeshActor->GetSkeletalMeshComponent()->GetSkeletalMeshAsset() == Mesh);
        TestTrue(TEXT("Sequencer drives the spawned mesh's animation"),
            MeshActor->GetSkeletalMeshComponent()->GetAnimationMode() == EAnimationMode::AnimationCustomMode);
        TestTrue(TEXT("Spawned actor is not saved with the level"), MeshActor->HasAnyFlags(RF_Transient));
    }
    const auto CameraObjects = Player->GetBoundObjects(UE::MovieScene::FRelativeObjectBindingID(CameraId));
    auto* Camera = CameraObjects.Num() == 1 ? Cast<ACameraActor>(CameraObjects[0]) : nullptr;
    if (TestNotNull(TEXT("Evaluation spawns the camera"), Camera) && MeshActor)
    {
        const FVector MeshCenter = MeshActor->GetActorTransform().TransformPosition(Mesh->GetBounds().Origin);
        TestTrue(TEXT("Camera points at the preview bounds"),
            Camera->GetActorForwardVector().Equals((MeshCenter - Camera->GetActorLocation()).GetSafeNormal(), 0.001));
    }
    const auto LightObjects = Player->GetBoundObjects(UE::MovieScene::FRelativeObjectBindingID(LightId));
    auto* Light = LightObjects.Num() == 1 ? Cast<ADirectionalLight>(LightObjects[0]) : nullptr;
    TestNotNull(TEXT("Evaluation spawns the light"), Light);
    Player->Stop();
    TestTrue(TEXT("Stopping the player removes the mesh, camera, and light"),
        !IsValid(MeshActor) && !IsValid(Camera) && !IsValid(Light));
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
    TestEqual(TEXT("Load declared emotion default"), Parsed.Emotions[0].Value, 0.25f);
    Parsed.Emotions[0].Value = 0.8f;
    Parsed.ResetValues();
    TestEqual(TEXT("Reset first emotion"), Parsed.Emotions[0].Value, 0.25f);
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
    UMovieScene* Scene = NewObject<UMovieScene>();
    Scene->SetTickResolutionDirectly(FFrameRate(24000, 1));
    Scene->SetPlaybackRange(FFrameNumber(0), 24000);
    AddQaMarkers(*Scene, Bundle);
    if (Bundle.Issues.Num() == 1)
    {
        TestEqual(TEXT("Mark is on the 24 kHz timebase, not the display rate"),
            Scene->GetMarkedFrames()[0].FrameNumber.Value, 12000);
    }
    else
    {
        AddError(TEXT("Expected one suspect marker."));
    }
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
        AddInfo(TEXT("Pass -AILipSyncTestQa=<review.qa.json> with one Face component and a camera in the open level."));
        return true;
    }

    for (const FString& Path : Reports)
    {
        FQaBundle Bundle;
        FString Error;
        ULevelSequence* Preview = BuildOpenLevelQaPreview(Path, Bundle, Error);
        if (!TestNotNull(TEXT("Bake and save the previously computed QA curves"), Preview))
        {
            AddError(Path + TEXT(": ") + Error);
            return false;
        }
        TestTrue(TEXT("QA sequence is saved"), FPackageName::DoesPackageExist(Preview->GetOutermost()->GetName()));
        TestEqual(TEXT("Saved mark count agrees with the report"),
            Preview->GetMovieScene()->GetMarkedFrames().Num(), Bundle.Issues.Num());
        AddInfo(FString::Printf(TEXT("QA sequence: %s"), *Preview->GetPathName()));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAILipSyncWavPrepareTest, "AILipSync.Core.WavPrepare",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAILipSyncWavPrepareTest::RunTest(const FString& Unused)
{
    const FString Dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / TEXT("AILipSync/WavPrepareTest"));
    IFileManager::Get().MakeDirectory(*Dir, true);
    const FString Ready = Dir / TEXT("ready.wav");
    const FString Stereo = Dir / TEXT("stereo24k.wav");
    const FString Junk = Dir / TEXT("notes.wav");
    TArray<FString> Converted;
    ON_SCOPE_EXIT
    {
        for (const FString& Path : {Ready, Stereo, Junk})
        {
            IFileManager::Get().Delete(*Path);
        }
        for (const FString& Path : Converted)
        {
            IFileManager::Get().Delete(*Path);
        }
        IFileManager::Get().DeleteDirectory(*Dir, false, true);
    };

    auto ExpectFormat = [this](const FString& Path, int32 MinFrames, int32 FrameLimit, double MinMean, double MaxMean)
    {
        TArray<uint8> Bytes;
        FWaveModInfo Info;
        if (!TestTrue(TEXT("Read converted WAV"), FFileHelper::LoadFileToArray(Bytes, *Path) &&
            Info.ReadWaveInfo(Bytes.GetData(), Bytes.Num()) && Info.pChannels && Info.pSamplesPerSec &&
            Info.pBitsPerSample && Info.pFormatTag && Info.SampleDataStart))
        {
            return;
        }
        TestEqual(TEXT("Converted channels"), int32(*Info.pChannels), 1);
        TestEqual(TEXT("Converted rate"), int32(*Info.pSamplesPerSec), 16000);
        const int32 Frames = int32(Info.SampleDataSize / 2);
        TestTrue(TEXT("Converted length stays near one second"), Frames > MinFrames && Frames < FrameLimit);
        int64 Sum = 0;
        const int32 Start = Frames / 4;
        const int32 End = Frames - Start;
        for (int32 Index = Start; Index < End; ++Index)
        {
            int16 Value = 0;
            FMemory::Memcpy(&Value, Info.SampleDataStart + Index * 2, sizeof(int16));
            Sum += Value;
        }
        const double Mean = double(Sum) / double(End - Start);
        TestTrue(TEXT("Converted level follows the source"), Mean > MinMean && Mean < MaxMean);
    };

    TArray<int16> Samples;
    Samples.AddZeroed(16000);
    Samples[100] = 12000;
    TArray<uint8> Wav;
    FString Error;
    if (!TestTrue(TEXT("Build 16 kHz fixture"), MakeInferenceWav(Samples, 16000, 1, Wav, Error) &&
        FFileHelper::SaveArrayToFile(Wav, *Ready)))
    {
        AddError(Error);
        return false;
    }
    FString Prepared;
    bool bTemporary = true;
    if (!TestTrue(TEXT("16 kHz mono PCM16 is used as-is"), PrepareInferenceWavFile(Ready, Prepared, bTemporary, Error)))
    {
        AddError(Error);
        return false;
    }
    TestFalse(TEXT("Ready file is not copied"), bTemporary);

    TArray<uint8> StereoWav;
    auto Put = [&StereoWav](uint32 Value, int32 Bytes)
    {
        for (int32 Byte = 0; Byte < Bytes; ++Byte)
        {
            StereoWav.Add(uint8(Value >> (8 * Byte)));
        }
    };
    constexpr int32 StereoFrames = 24000;
    const uint32 StereoBytes = uint32(StereoFrames * 4);
    StereoWav.Append(reinterpret_cast<const uint8*>("RIFF"), 4);
    Put(36 + StereoBytes, 4);
    StereoWav.Append(reinterpret_cast<const uint8*>("WAVEfmt "), 8);
    Put(16, 4);
    Put(1, 2);
    Put(2, 2);
    Put(24000, 4);
    Put(96000, 4);
    Put(4, 2);
    Put(16, 2);
    StereoWav.Append(reinterpret_cast<const uint8*>("data"), 4);
    Put(StereoBytes, 4);
    for (int32 Frame = 0; Frame < StereoFrames; ++Frame)
    {
        Put(16000, 2);
        Put(0, 2);
    }
    if (!TestTrue(TEXT("Write 24 kHz stereo"), FFileHelper::SaveArrayToFile(StereoWav, *Stereo)))
    {
        return false;
    }
    const FString StereoHash = LexToString(FMD5Hash::HashFile(*Stereo));
    if (!TestTrue(TEXT("Convert 24 kHz stereo"), PrepareInferenceWavFile(Stereo, Prepared, bTemporary, Error)))
    {
        AddError(Error);
        return false;
    }
    Converted.Add(Prepared);
    TestTrue(TEXT("24 kHz file is converted"), bTemporary);
    ExpectFormat(Prepared, 15000, 17000, 4000.0, 12000.0);
    TestEqual(TEXT("Source stereo file stays untouched"), LexToString(FMD5Hash::HashFile(*Stereo)), StereoHash);

    TestTrue(TEXT("Write a non-WAV"), FFileHelper::SaveStringToFile(TEXT("not audio"), *Junk));
    TestFalse(TEXT("Reject a file that is not a WAV"), PrepareInferenceWavFile(Junk, Prepared, bTemporary, Error));
    return true;
}
#endif
