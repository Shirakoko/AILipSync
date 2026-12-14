#include "AILipSyncPreview.h"

#include "AILipSyncBackend.h"
#include "AILipSyncBake.h"
#include "AILipSyncClosureQa.h"
#include "AILipSyncQa.h"
#include "AILipSyncRigMap.h"
#include "AILipSyncSettings.h"
#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Camera/CameraActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "Engine/Selection.h"
#include "Engine/SkeletalMesh.h"
#include "EngineUtils.h"
#include "Factories/SoundFactory.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "LevelSequence.h"
#include "LevelSequenceEditorBlueprintLibrary.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "MovieScene.h"
#include "MovieSceneBinding.h"
#include "MovieScenePossessable.h"
#include "MovieSceneSequencePlayer.h"
#include "ObjectTools.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "Sections/MovieSceneSkeletalAnimationSection.h"
#include "Sound/SoundWave.h"
#include "Tracks/MovieSceneAudioTrack.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "Tracks/MovieSceneSkeletalAnimationTrack.h"
#include "UObject/MetaData.h"
#include "UObject/StrongObjectPtr.h"

namespace AILipSync
{
DEFINE_LOG_CATEGORY_STATIC(LogAILipSyncPreview, Log, All);

bool ResolveAnimationOutputFolder(FString& OutFolder, FString& Error)
{
    const FString Raw = GetDefault<UAILipSyncSettings>()->AnimationSequenceDirectory.Path;
    FString Path = Raw;
    Path.TrimStartAndEndInline();
    Path.ReplaceInline(TEXT("\\"), TEXT("/"));
    while (Path.Contains(TEXT("//")))
    {
        Path.ReplaceInline(TEXT("//"), TEXT("/"));
    }
    while (Path.EndsWith(TEXT("/")))
    {
        Path.LeftChopInline(1);
    }
    if (Path.IsEmpty())
    {
        OutFolder = GeneratedFolder;
        return true;
    }
    if (Path.StartsWith(TEXT("/Content/")))
    {
        Path = TEXT("/Game/") + Path.Mid(9);
    }
    else if (Path.StartsWith(TEXT("Content/")))
    {
        Path = TEXT("/Game/") + Path.Mid(8);
    }
    else if (Path == TEXT("Game") || Path == TEXT("/Game"))
    {
        Path = TEXT("/Game");
    }
    else if (Path.StartsWith(TEXT("Game/")))
    {
        Path = TEXT("/") + Path;
    }
    else if (!Path.StartsWith(TEXT("/")))
    {
        Path = TEXT("/Game/") + Path;
    }

    FText Reason;
    if (Path != TEXT("/Game") && !FPackageName::IsValidLongPackageName(Path, false, &Reason))
    {
        Error = Reason.IsEmpty()
            ? FString::Printf(TEXT("动画序列目录“%s”无效。请选择 Content 下的文件夹，例如 /Game/AILipSync/Generated。"), *Raw)
            : FString::Printf(TEXT("动画序列目录“%s”无效：%s"), *Raw, *Reason.ToString());
        return false;
    }
    OutFolder = Path;
    return true;
}

namespace
{
const FName FaceComponentName(TEXT("Face"));

UWorld* EditorWorld()
{
    return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
}

void EnableEditorFaceAnimation(USkeletalMeshComponent& Face)
{
    // Stationary editor preview, not PIE. Without this transient flag, UE can
    // evaluate Sequencer time and leave the mesh on its first pose.
    Face.SetUpdateAnimationInEditor(true);
    Face.VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
    Face.bEnableUpdateRateOptimizations = false;
    Face.SetComponentTickEnabled(true);
}

bool IsSelected(const AActor& Actor)
{
    return GEditor && GEditor->GetSelectedActors() && GEditor->GetSelectedActors()->IsSelected(&Actor);
}

template<typename T>
T* NewAsset(const FString& Path)
{
    FString PackageName;
    FString AssetName;
    FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get()
        .CreateUniqueAssetName(Path, TEXT(""), PackageName, AssetName);
    return NewObject<T>(CreatePackage(*PackageName), *AssetName, RF_Public | RF_Standalone | RF_Transactional);
}

void RegisterAsset(UObject& Asset)
{
    FAssetRegistryModule::AssetCreated(&Asset);
    Asset.MarkPackageDirty();
}

USoundWave* ImportAudio(const FString& Wav, const FString& Path)
{
    FString PackageName;
    FString AssetName;
    FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get()
        .CreateUniqueAssetName(Path, TEXT(""), PackageName, AssetName);
    auto* Factory = NewObject<USoundFactory>();
    Factory->bAutoCreateCue = false;
    Factory->SuppressImportDialogs();
    return Cast<USoundWave>(UFactory::StaticImportObject(USoundWave::StaticClass(), CreatePackage(*PackageName),
        *AssetName, RF_Public | RF_Standalone | RF_Transactional, *Wav, nullptr, Factory));
}

UAILipSyncRigMap* FindRigMap(const USkeletalMesh& Mesh, FString& Error)
{
    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    TArray<FAssetData> Assets;
    Registry.GetAssetsByClass(UAILipSyncRigMap::StaticClass()->GetClassPathName(), Assets, true);
    TArray<UAILipSyncRigMap*> Matches;
    for (const FAssetData& Asset : Assets)
    {
        if (auto* Map = Cast<UAILipSyncRigMap>(Asset.GetAsset()); Map && Map->TargetMesh.LoadSynchronous() == &Mesh)
        {
            Matches.Add(Map);
        }
    }
    if (Matches.Num() > 1)
    {
        Error = TEXT("More than one rig map targets this mesh. Select the map in the AI Lip Sync panel.");
        return nullptr;
    }
    Error.Reset();
    return Matches.Num() == 1 ? Matches[0] : nullptr;
}

bool ResolveOpenLevel(USkeletalMeshComponent*& Face, UAILipSyncRigMap*& Map, ACameraActor*& Camera, FString& Error)
{
    UWorld* World = EditorWorld();
    if (!World || (GEditor && GEditor->PlayWorld))
    {
        Error = TEXT("Open a level in the editor and leave Play In Editor first.");
        return false;
    }
    TArray<USkeletalMeshComponent*> Faces;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        TInlineComponentArray<USkeletalMeshComponent*> Components(*It);
        for (USkeletalMeshComponent* Component : Components)
        {
            if (Component->GetFName() == FaceComponentName && Component->GetSkeletalMeshAsset())
            {
                Faces.Add(Component);
            }
        }
    }
    if (Faces.Num() != 1)
    {
        Error = Faces.IsEmpty()
            ? TEXT("The open level has no skeletal mesh component named Face.")
            : TEXT("The open level has more than one Face component. Select the character in the panel.");
        return false;
    }
    USkeletalMesh* Mesh = Faces[0]->GetSkeletalMeshAsset();
    FString MapError;
    Map = FindRigMap(*Mesh, MapError);
    if (!MapError.IsEmpty())
    {
        Error = MapError;
        return false;
    }
    FLevelStage Stage;
    if (FindLevelStage(*Mesh, Stage, Error) != ELevelStageResult::Ready)
    {
        return false;
    }
    Face = Stage.Face;
    Camera = Stage.Camera;
    return Face && Camera;
}

ULevelSequence* SaveLevelPreview(const FString& Wav, UAILipSyncRigMap* RigMap, USkeletalMeshComponent& Face,
    ACameraActor& Camera, FString& Error, const FClip* PreparedClip, const FInferenceParameters* Parameters,
    USoundWave* SourceAudio, const FQaBundle* Qa, const FString* ClosureVariant = nullptr)
{
    TStrongObjectPtr<USkeletalMesh> Mesh(Face.GetSkeletalMeshAsset());
    if (!Mesh)
    {
        Error = TEXT("The character has no skeletal mesh.");
        return nullptr;
    }
    if (!ValidateRig(*Mesh, RigMap, Error))
    {
        return nullptr;
    }
    FString OutputFolder = GeneratedFolder;
    if (!ClosureVariant && !Qa && !ResolveAnimationOutputFolder(OutputFolder, Error))
    {
        return nullptr;
    }
    FClip Clip;
    const FMD5Hash AudioHash = Parameters ? FMD5Hash::HashFile(*Wav) : FMD5Hash();
    if (Parameters && !AudioHash.IsValid())
    {
        Error = TEXT("Could not read the selected WAV for generation.");
        return nullptr;
    }
    if (!PreparedClip && !RunBackend(Wav, Clip, Error, Parameters))
    {
        return nullptr;
    }
    const bool bLiveFace = IsValid(&Face);
    const bool bLiveCamera = IsValid(&Camera);
    const bool bSameWorld = bLiveFace && Face.GetOwner() && Face.GetOwner()->GetWorld() == EditorWorld();
    const bool bSameMesh = bLiveFace && Face.GetSkeletalMeshAsset() == Mesh.Get();
    if (!bLiveFace || !bLiveCamera || !bSameWorld || !bSameMesh)
    {
        Error = TEXT("The level or character changed during inference. No preview was saved.");
        return nullptr;
    }
    const FString Folder = ClosureVariant ? FString(GeneratedFolder) / TEXT("ClosurePilot")
        : (Qa ? FString(GeneratedFolder) / TEXT("QA") : OutputFolder);
    const FString SourceName = SourceAudio ? SourceAudio->GetName() : Wav;
    const FString AssetStem = Qa ? Qa->SampleId : FPaths::GetBaseFilename(SourceName);
    // AssetTools interprets a trailing number as a numeric suffix; corpus IDs can exceed int32.
    const FString Stem = ObjectTools::SanitizeObjectName(AssetStem).Left(70) +
        (ClosureVariant ? TEXT("_Closure_") + *ClosureVariant : (Qa ? TEXT("_QA") : TEXT("")));
    TArray<UObject*, TInlineAllocator<3>> NewAssets;
    TArray<FString> UnsavedFiles;
    bool bCommitted = false;
    ON_SCOPE_EXIT
    {
        if (!bCommitted)
        {
            for (UObject* Asset : NewAssets)
            {
                FAssetRegistryModule::AssetDeleted(Asset);
                Asset->GetOutermost()->SetDirtyFlag(false);
                Asset->ClearFlags(RF_Public | RF_Standalone);
                Asset->MarkAsGarbage();
            }
            for (const FString& Filename : UnsavedFiles)
            {
                if (!IFileManager::Get().Delete(*Filename, false, false, true))
                {
                    UE_LOG(LogAILipSyncPreview, Warning, TEXT("Could not roll back new preview file: %s"), *Filename);
                }
            }
        }
    };
    auto* Audio = SourceAudio ? SourceAudio : ImportAudio(Wav, Folder / (TEXT("SW_") + Stem));
    if (Audio && !SourceAudio)
    {
        RegisterAsset(*Audio);
        NewAssets.Add(Audio);
    }
    if (!Audio || Audio->GetDuration() <= 0.f)
    {
        Error = TEXT("Cannot import the WAV as a Sound Wave for synchronized preview.");
        return nullptr;
    }
    auto* Animation = BakeAsset(*Mesh, RigMap, PreparedClip ? *PreparedClip : Clip, Qa ? Stem : SourceName, Error, Folder);
    if (!Animation)
    {
        return nullptr;
    }
    NewAssets.Add(Animation);
    if (ClosureVariant && *ClosureVariant != TEXT("original"))
    {
        UPoseAsset* Pose = RigMap ? RigMap->FacePoseAsset.LoadSynchronous() : nullptr;
        if (!Pose || !Qa)
        {
            Error = TEXT("Closure QA requires a MetaHuman face pose and an aligned QA report.");
            return nullptr;
        }
        const FString Path = FPaths::GetPath(Wav) / (TEXT("native_") + *ClosureVariant + TEXT(".json"));
        if (!ApplyClosureSnapshot(*Animation, *Pose, *Qa, Path, Error))
        {
            return nullptr;
        }
    }
    if (Parameters || SourceAudio || Qa)
    {
        UMetaData* Meta = Animation->GetOutermost()->GetMetaData();
        if (Parameters)
        {
            Meta->SetValue(Animation, TEXT("AILipSync.AudioMD5"), *LexToString(AudioHash));
            Meta->SetValue(Animation, TEXT("AILipSync.Parameters"), *Parameters->ToJson());
        }
        if (SourceAudio)
        {
            Meta->SetValue(Animation, TEXT("AILipSync.SourceAudio"), *SourceAudio->GetPathName());
        }
        if (Qa)
        {
            Meta->SetValue(Animation, TEXT("AILipSync.AudioMD5"), *Qa->AudioMD5);
            Meta->SetValue(Animation, TEXT("AILipSync.CurveMD5"), *Qa->CurveMD5);
            Meta->SetValue(Animation, TEXT("AILipSync.QaSampleId"), *Qa->SampleId);
        }
    }
    auto* Preview = NewAsset<ULevelSequence>(Folder / (TEXT("LS_") + Stem));
    if (!ConfigurePreviewSequence(*Preview, Face, Camera, *Animation, *Audio, Error))
    {
        Preview->ClearFlags(RF_Public | RF_Standalone);
        Preview->MarkAsGarbage();
        return nullptr;
    }
    if (Qa)
    {
        AddQaMarkers(*Preview->GetMovieScene(), *Qa);
    }
    RegisterAsset(*Preview);
    NewAssets.Add(Preview);
    TArray<UPackage*> Packages;
    TArray<FString> NewFiles;
    for (UObject* Asset : NewAssets)
    {
        UPackage* Package = Asset->GetOutermost();
        Packages.Add(Package);
        const FString BaseFile = FPackageName::LongPackageNameToFilename(Package->GetName());
        for (const TCHAR* Extension : {TEXT(".uasset"), TEXT(".uexp"), TEXT(".ubulk"), TEXT(".uptnl")})
        {
            const FString Filename = BaseFile + Extension;
            if (FPaths::FileExists(Filename))
            {
                Error = TEXT("A preview destination already exists. No saved assets were replaced.");
                return nullptr;
            }
            NewFiles.Add(Filename);
        }
    }
    UnsavedFiles = MoveTemp(NewFiles);
    if (!UEditorLoadingAndSavingUtils::SavePackages(Packages, true))
    {
        Error = TEXT("Generated the preview, but Unreal could not save its new assets.");
        return nullptr;
    }
    bCommitted = true;
    UE_LOG(LogAILipSyncPreview, Display, TEXT("Saved %s (%d frames at %d fps, %.3f s of audio)"),
        *Preview->GetPathName(), (PreparedClip ? *PreparedClip : Clip).Frames.Num(),
        (PreparedClip ? *PreparedClip : Clip).Fps, Audio->GetDuration());
    return Preview;
}

bool OpenPreview(ULevelSequence& Preview, USkeletalMeshComponent& Face)
{
    if (!ULevelSequenceEditorBlueprintLibrary::OpenLevelSequence(&Preview))
    {
        return false;
    }
    ULevelSequenceEditorBlueprintLibrary::Pause();
    ULevelSequenceEditorBlueprintLibrary::SetLocalPosition(FMovieSceneSequencePlaybackParams(FFrameTime(0),
        EUpdatePositionMethod::Jump));
    ULevelSequenceEditorBlueprintLibrary::SetLockCameraCutToViewport(true);
    EnableEditorFaceAnimation(Face);
    ULevelSequenceEditorBlueprintLibrary::Play();
    return true;
}
}

ELevelStageResult FindLevelStage(const USkeletalMesh& Mesh, FLevelStage& Out, FString& Error)
{
    Out = FLevelStage();
    UWorld* World = EditorWorld();
    if (!World || (GEditor && GEditor->PlayWorld))
    {
        Error = TEXT("Open a level in the editor and leave Play In Editor first.");
        return ELevelStageResult::Absent;
    }

    TArray<USkeletalMeshComponent*> Matches;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        TInlineComponentArray<USkeletalMeshComponent*> Components(*It);
        for (USkeletalMeshComponent* Component : Components)
        {
            if (Component->GetSkeletalMeshAsset() == &Mesh)
            {
                Matches.Add(Component);
            }
        }
    }
    if (Matches.IsEmpty())
    {
        Error = TEXT("The open level has no actor using this skeletal mesh.");
        return ELevelStageResult::Absent;
    }

    TArray<USkeletalMeshComponent*> Selected;
    for (USkeletalMeshComponent* Component : Matches)
    {
        if (Component->GetOwner() && IsSelected(*Component->GetOwner()))
        {
            Selected.Add(Component);
        }
    }
    const TArray<USkeletalMeshComponent*>& Candidates = Selected.IsEmpty() ? Matches : Selected;
    USkeletalMeshComponent* Face = nullptr;
    if (Candidates.Num() == 1)
    {
        Face = Candidates[0];
    }
    else
    {
        for (USkeletalMeshComponent* Component : Candidates)
        {
            if (Component->GetFName() == FaceComponentName)
            {
                if (Face)
                {
                    Error = TEXT("Several characters use this mesh. Select the actor to preview.");
                    return ELevelStageResult::Ambiguous;
                }
                Face = Component;
            }
        }
        if (!Face)
        {
            Error = TEXT("Several characters use this mesh. Select the actor to preview.");
            return ELevelStageResult::Ambiguous;
        }
    }

    TArray<ACameraActor*> Cameras;
    for (TActorIterator<ACameraActor> It(World); It; ++It)
    {
        Cameras.Add(*It);
    }
    ACameraActor* Camera = nullptr;
    for (ACameraActor* Candidate : Cameras)
    {
        if (IsSelected(*Candidate))
        {
            Camera = Candidate;
            break;
        }
    }
    if (!Camera && Cameras.Num() == 1)
    {
        Camera = Cameras[0];
    }
    else if (!Camera && Cameras.Num() > 1)
    {
        float BestDistance = TNumericLimits<float>::Max();
        const FVector Origin = Face->GetComponentLocation();
        for (ACameraActor* Candidate : Cameras)
        {
            const float Distance = FVector::DistSquared(Candidate->GetActorLocation(), Origin);
            if (Distance < BestDistance)
            {
                BestDistance = Distance;
                Camera = Candidate;
            }
        }
    }
    if (!Camera)
    {
        Error = TEXT("The open level has no camera actor.");
        return ELevelStageResult::Absent;
    }

    Out.Face = Face;
    Out.Camera = Camera;
    Error.Reset();
    return ELevelStageResult::Ready;
}

bool ConfigurePreviewSequence(ULevelSequence& Preview, USkeletalMeshComponent& Face, ACameraActor& Camera,
    UAnimSequence& Animation, USoundWave& Audio, FString& Error)
{
    AActor* Character = Face.GetOwner();
    UWorld* World = Character ? Character->GetWorld() : nullptr;
    const USkeletalMesh* Mesh = Face.GetSkeletalMeshAsset();
    if (!World || World != Camera.GetWorld() || !Mesh || !Mesh->GetSkeleton() ||
        Animation.GetSkeleton() != Mesh->GetSkeleton() || Audio.GetDuration() <= 0.f ||
        Animation.GetPlayLength() <= 0.f)
    {
        Error = TEXT("Preview needs a face component, camera, matching face animation, and sound.");
        return false;
    }

    Preview.Initialize();
    UMovieScene* Scene = Preview.GetMovieScene();
    const FFrameRate TickRate(24000, 1);
    Scene->SetTickResolutionDirectly(TickRate);
    Scene->SetDisplayRate(FFrameRate(60, 1));
    const int32 End = FMath::CeilToInt(TickRate.AsDecimal() * FMath::Max(Audio.GetDuration(), Animation.GetPlayLength()));
    Scene->SetPlaybackRange(FFrameNumber(0), End);

    const FGuid ActorId = Scene->AddPossessable(Character->GetActorLabel(), Character->GetClass());
    Preview.BindPossessableObject(ActorId, *Character, World);
    const FGuid FaceId = Scene->AddPossessable(TEXT("Face"), Face.GetClass());
    Scene->FindPossessable(FaceId)->SetParent(ActorId, Scene);
    Preview.BindPossessableObject(FaceId, Face, Character);
    const FGuid CameraId = Scene->AddPossessable(Camera.GetActorLabel(), Camera.GetClass());
    Preview.BindPossessableObject(CameraId, Camera, World);

    auto* AnimationTrack = Scene->AddTrack<UMovieSceneSkeletalAnimationTrack>(FaceId);
    auto* AudioTrack = Scene->AddTrack<UMovieSceneAudioTrack>();
    auto* CutTrack = Cast<UMovieSceneCameraCutTrack>(Scene->AddCameraCutTrack(UMovieSceneCameraCutTrack::StaticClass()));
    if (!AnimationTrack || !AudioTrack || !CutTrack)
    {
        Error = TEXT("Sequencer could not create the camera, face or audio track.");
        return false;
    }
    auto* AnimationSection = Cast<UMovieSceneSkeletalAnimationSection>(AnimationTrack->AddNewAnimation(FFrameNumber(0), &Animation));
    UMovieSceneSection* AudioSection = AudioTrack->AddNewSound(&Audio, FFrameNumber(0));
    auto* Cut = CutTrack->AddNewCameraCut(UE::MovieScene::FRelativeObjectBindingID(CameraId), FFrameNumber(0));
    if (!AnimationSection || !AudioSection || !Cut)
    {
        Error = TEXT("Sequencer could not add a section for the camera, face or audio track.");
        return false;
    }
    AnimationSection->Params.bForceCustomMode = true;
    Cut->SetRange(Scene->GetPlaybackRange());
    Error.Reset();
    return true;
}

bool GenerateAndOpenLevelPreview(const FString& Wav, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh, FString& Error,
    const FInferenceParameters* Parameters, USoundWave* SourceAudio)
{
    FLevelStage Stage;
    if (FindLevelStage(Mesh, Stage, Error) != ELevelStageResult::Ready)
    {
        return false;
    }
    TStrongObjectPtr<UAILipSyncRigMap> KeepMap(RigMap);
    TStrongObjectPtr<USkeletalMesh> KeepMesh(&Mesh);
    TStrongObjectPtr<USkeletalMeshComponent> Face(Stage.Face);
    TStrongObjectPtr<ACameraActor> Camera(Stage.Camera);
    if (ULevelSequence* Preview = SaveLevelPreview(Wav, RigMap, *Face, *Camera, Error, nullptr, Parameters, SourceAudio, nullptr))
    {
        if (!FApp::IsUnattended() && !OpenPreview(*Preview, *Face))
        {
            Error = TEXT("The assets were saved, but Unreal could not open their Level Sequence.");
            return false;
        }
        return true;
    }
    return false;
}

bool OpenQaPreview(const FString& ReportPath, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh, FQaBundle& Bundle, FString& Error)
{
    FLevelStage Stage;
    if (FindLevelStage(Mesh, Stage, Error) != ELevelStageResult::Ready || !LoadQaBundle(ReportPath, Bundle, Error))
    {
        return false;
    }
    TStrongObjectPtr<UAILipSyncRigMap> KeepMap(RigMap);
    TStrongObjectPtr<USkeletalMesh> KeepMesh(&Mesh);
    TStrongObjectPtr<USkeletalMeshComponent> Face(Stage.Face);
    TStrongObjectPtr<ACameraActor> Camera(Stage.Camera);
    if (ULevelSequence* Preview = SaveLevelPreview(Bundle.Wav, RigMap, *Face, *Camera, Error, &Bundle.Clip, nullptr, nullptr, &Bundle))
    {
        if (!FApp::IsUnattended() && !OpenPreview(*Preview, *Face))
        {
            Error = TEXT("质检预览已保存，但未能打开 Sequencer。");
            return false;
        }
        return true;
    }
    return false;
}

ULevelSequence* BuildOpenLevelQaPreview(const FString& ReportPath, FQaBundle& Bundle, FString& Error)
{
    USkeletalMeshComponent* Face = nullptr;
    UAILipSyncRigMap* Map = nullptr;
    ACameraActor* Camera = nullptr;
    if (!ResolveOpenLevel(Face, Map, Camera, Error) || !LoadQaBundle(ReportPath, Bundle, Error))
    {
        return nullptr;
    }
    TStrongObjectPtr<UAILipSyncRigMap> KeepMap(Map);
    TStrongObjectPtr<USkeletalMeshComponent> KeepFace(Face);
    TStrongObjectPtr<ACameraActor> KeepCamera(Camera);
    return SaveLevelPreview(Bundle.Wav, Map, *Face, *Camera, Error, &Bundle.Clip, nullptr, nullptr, &Bundle);
}

bool ExportOpenLevelClosureQa(const FString& ReportPath, FString& Error)
{
    USkeletalMeshComponent* Face = nullptr;
    UAILipSyncRigMap* Map = nullptr;
    ACameraActor* Camera = nullptr;
    FQaBundle Bundle;
    if (!ResolveOpenLevel(Face, Map, Camera, Error) || !LoadQaBundle(ReportPath, Bundle, Error))
    {
        return false;
    }
    TStrongObjectPtr<UPoseAsset> Pose(Map ? Map->FacePoseAsset.LoadSynchronous() : nullptr);
    if (!Pose.Get() || !Bundle.bAligned)
    {
        Error = TEXT("Closure QA export requires an aligned clip and a MetaHuman face pose.");
        return false;
    }
    TStrongObjectPtr<UAnimSequence> Animation(NewObject<UAnimSequence>());
    Animation->SetSkeleton(Face->GetSkeletalMeshAsset()->GetSkeleton());
    Animation->SetPreviewMesh(Face->GetSkeletalMeshAsset(), false);
    const FString Output = FPaths::GetPath(ReportPath) / TEXT("native_original.json");
    return WriteFacePoseCurves(*Animation, *Pose, Bundle.Clip, Error) &&
        ExportClosureSnapshot(*Animation, *Pose, Bundle, Output, Error);
}

ULevelSequence* BuildOpenLevelClosureQaPreview(const FString& ReportPath, const FString& Variant, FString& Error)
{
    if (Variant != TEXT("original") && Variant != TEXT("script") && Variant != TEXT("model"))
    {
        Error = TEXT("Unsupported closure QA variant.");
        return nullptr;
    }
    USkeletalMeshComponent* Face = nullptr;
    UAILipSyncRigMap* Map = nullptr;
    ACameraActor* Camera = nullptr;
    FQaBundle Bundle;
    if (!ResolveOpenLevel(Face, Map, Camera, Error) || !LoadQaBundle(ReportPath, Bundle, Error))
    {
        return nullptr;
    }
    if (!Map || Map->FacePoseAsset.IsNull() || !Bundle.bAligned)
    {
        Error = TEXT("Closure QA preview requires an aligned clip and a MetaHuman face pose.");
        return nullptr;
    }
    TStrongObjectPtr<UAILipSyncRigMap> KeepMap(Map);
    TStrongObjectPtr<USkeletalMeshComponent> KeepFace(Face);
    TStrongObjectPtr<ACameraActor> KeepCamera(Camera);
    return SaveLevelPreview(Bundle.Wav, Map, *Face, *Camera, Error, &Bundle.Clip, nullptr, nullptr, &Bundle, &Variant);
}

void RefreshPreviewFace()
{
    if (!GEditor || GEditor->PlayWorld)
    {
        return;
    }
    const ULevelSequence* Preview = ULevelSequenceEditorBlueprintLibrary::GetCurrentLevelSequence();
    if (!Preview || !Preview->GetPathName().StartsWith(TEXT("/Game/AILipSync/")))
    {
        return;
    }
    // UE 5.5 can advance the Sequence Evaluator without refreshing the editor mesh.
    static TWeakObjectPtr<const ULevelSequence> LastPreview;
    static FFrameTime LastTime(FFrameNumber(-1));
    const auto Position = ULevelSequenceEditorBlueprintLibrary::GetLocalPosition();
    if (LastPreview.Get() == Preview && LastTime == Position.Frame)
    {
        return;
    }
    const UMovieScene* Scene = Preview->GetMovieScene();
    if (!Scene)
    {
        return;
    }
    bool bRefreshed = false;
    bool bAllReady = true;
    for (const FMovieSceneBinding& Binding : Scene->GetBindings())
    {
        if (!Scene->FindTrack<UMovieSceneSkeletalAnimationTrack>(Binding.GetObjectGuid()))
        {
            continue;
        }
        const TArray<UObject*> Objects = ULevelSequenceEditorBlueprintLibrary::GetBoundObjects(
            UE::MovieScene::FRelativeObjectBindingID(Binding.GetObjectGuid()));
        bAllReady &= !Objects.IsEmpty();
        for (UObject* Object : Objects)
        {
            auto* Face = Cast<USkeletalMeshComponent>(Object);
            if (!Face || Face->GetAnimationMode() != EAnimationMode::AnimationCustomMode || !Face->GetAnimInstance())
            {
                bAllReady = false;
                continue;
            }
            EnableEditorFaceAnimation(*Face);
            Face->HandleExistingParallelEvaluationTask(true, true);
            Face->TickAnimation(0.f, false);
            Face->RefreshBoneTransforms();
            bRefreshed = true;
        }
    }
    if (bRefreshed && bAllReady)
    {
        LastPreview = Preview;
        LastTime = Position.Frame;
    }
}
}
