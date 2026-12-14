#include "AILipSyncPreview.h"

#include "AILipSyncBackend.h"
#include "AILipSyncBake.h"
#include "AILipSyncClosureQa.h"
#include "AILipSyncQa.h"
#include "AILipSyncRigMap.h"
#include "AILipSyncSettings.h"
#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "Animation/SkeletalMeshActor.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/LightComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "Engine/DirectionalLight.h"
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
#include "MovieSceneSpawnable.h"
#include "ObjectTools.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "Sections/MovieSceneSkeletalAnimationSection.h"
#include "Sound/SoundWave.h"
#include "Tracks/MovieSceneAudioTrack.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "Tracks/MovieSceneSkeletalAnimationTrack.h"
#include "Tracks/MovieSceneSpawnTrack.h"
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
    while (Path.EndsWith(TEXT("/")))
    {
        Path.LeftChopInline(1);
    }
    if (Path.IsEmpty())
    {
        OutFolder = GeneratedFolder;
        return true;
    }
    if (Path == TEXT("Game") || Path.StartsWith(TEXT("Game/")))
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
const FName GeneratedPreviewTag(TEXT("AILipSync.GeneratedPreview"));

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

ACameraActor* FindPreviewCamera(UWorld& World, const FVector& Origin)
{
    ACameraActor* Selected = nullptr;
    ACameraActor* Nearest = nullptr;
    float BestDistance = TNumericLimits<float>::Max();
    for (TActorIterator<ACameraActor> It(&World); It; ++It)
    {
        if (!Selected && IsSelected(**It))
        {
            Selected = *It;
        }
        const float Distance = FVector::DistSquared(It->GetActorLocation(), Origin);
        if (Distance < BestDistance)
        {
            BestDistance = Distance;
            Nearest = *It;
        }
    }
    return Selected ? Selected : Nearest;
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
    Camera = FindPreviewCamera(*World, Faces[0]->GetComponentLocation());
    if (!Camera)
    {
        Error = TEXT("The open level has no camera actor.");
        return false;
    }
    Face = Faces[0];
    return true;
}

// The scripted QA capture tooling deliberately uses an authored stage and camera.
struct FPlacedPreviewStage
{
    USkeletalMeshComponent& Face;
    ACameraActor& Camera;
};

bool ConfigurePlacedPreview(ULevelSequence& Preview, const FPlacedPreviewStage& Stage,
    UAnimSequence& Animation, USoundWave& Audio, FString& Error);

ULevelSequence* SaveLevelPreview(const FString& Wav, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh,
    FString& Error, const FClip* PreparedClip, const FInferenceParameters* Parameters,
    USoundWave* SourceAudio, const FQaBundle* Qa, const FPlacedPreviewStage* PlacedStage = nullptr,
    const FString* ClosureVariant = nullptr)
{
    TStrongObjectPtr<USkeletalMesh> KeepMesh(&Mesh);
    TStrongObjectPtr<UAILipSyncRigMap> KeepMap(RigMap);
    if (!ValidateRig(Mesh, RigMap, Error))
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
    UWorld* World = EditorWorld();
    if (!World || GEditor->PlayWorld || !IsValid(&Mesh) || (RigMap && !IsValid(RigMap)) ||
        (PlacedStage && (!IsValid(&PlacedStage->Face) || !IsValid(&PlacedStage->Camera) ||
            PlacedStage->Face.GetWorld() != World || PlacedStage->Camera.GetWorld() != World ||
            PlacedStage->Face.GetSkeletalMeshAsset() != &Mesh)))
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
    auto* Animation = BakeAsset(Mesh, RigMap, PreparedClip ? *PreparedClip : Clip, Qa ? Stem : SourceName, Error, Folder);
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
    const bool bConfigured = PlacedStage
        ? ConfigurePlacedPreview(*Preview, *PlacedStage, *Animation, *Audio, Error)
        : ConfigurePreviewSequence(*Preview, Mesh, *Animation, *Audio, Error);
    if (!bConfigured)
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

bool OpenPreview(ULevelSequence& Preview)
{
    if (!ULevelSequenceEditorBlueprintLibrary::OpenLevelSequence(&Preview))
    {
        return false;
    }
    ULevelSequenceEditorBlueprintLibrary::Pause();
    ULevelSequenceEditorBlueprintLibrary::SetLocalPosition(FMovieSceneSequencePlaybackParams(FFrameTime(0),
        EUpdatePositionMethod::Jump));
    ULevelSequenceEditorBlueprintLibrary::SetLockCameraCutToViewport(true);
    RefreshPreviewFace();
    ULevelSequenceEditorBlueprintLibrary::Play();
    return true;
}

bool InitializePreview(ULevelSequence& Preview, const USkeletalMesh* Mesh,
    const UAnimSequence& Animation, const USoundWave& Audio, FString& Error)
{
    if (!Mesh || !Mesh->GetSkeleton() ||
        Animation.GetSkeleton() != Mesh->GetSkeleton() || Audio.GetDuration() <= 0.f ||
        Animation.GetPlayLength() <= 0.f)
    {
        Error = TEXT("Preview needs a skeletal mesh, matching animation, and sound.");
        return false;
    }

    Preview.Initialize();
    UMovieScene* Scene = Preview.GetMovieScene();
    const FFrameRate TickRate(24000, 1);
    Scene->SetTickResolutionDirectly(TickRate);
    Scene->SetDisplayRate(FFrameRate(60, 1));
    const int32 End = FMath::CeilToInt(TickRate.AsDecimal() * FMath::Max(Audio.GetDuration(), Animation.GetPlayLength()));
    Scene->SetPlaybackRange(FFrameNumber(0), End);

    return true;
}

bool AddPreviewTracks(UMovieScene& Scene, const FGuid& MeshId, const FGuid& CameraId,
    UAnimSequence& Animation, USoundWave& Audio, FString& Error)
{
    auto* AnimationTrack = Scene.AddTrack<UMovieSceneSkeletalAnimationTrack>(MeshId);
    auto* AudioTrack = Scene.AddTrack<UMovieSceneAudioTrack>();
    auto* CutTrack = Cast<UMovieSceneCameraCutTrack>(Scene.AddCameraCutTrack(UMovieSceneCameraCutTrack::StaticClass()));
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
    Cut->SetRange(Scene.GetPlaybackRange());
    Error.Reset();
    return true;
}

bool ConfigurePlacedPreview(ULevelSequence& Preview, const FPlacedPreviewStage& Stage,
    UAnimSequence& Animation, USoundWave& Audio, FString& Error)
{
    AActor* Character = Stage.Face.GetOwner();
    UWorld* World = Character ? Character->GetWorld() : nullptr;
    if (!World || World != Stage.Camera.GetWorld())
    {
        Error = TEXT("The authored preview needs a character and camera in the same world.");
        return false;
    }
    if (!InitializePreview(Preview, Stage.Face.GetSkeletalMeshAsset(), Animation, Audio, Error))
    {
        return false;
    }
    UMovieScene* Scene = Preview.GetMovieScene();
    const FGuid ActorId = Scene->AddPossessable(Character->GetActorLabel(), Character->GetClass());
    Preview.BindPossessableObject(ActorId, *Character, World);
    const FGuid FaceId = Scene->AddPossessable(TEXT("Face"), Stage.Face.GetClass());
    Scene->FindPossessable(FaceId)->SetParent(ActorId, Scene);
    Preview.BindPossessableObject(FaceId, Stage.Face, Character);
    const FGuid CameraId = Scene->AddPossessable(Stage.Camera.GetActorLabel(), Stage.Camera.GetClass());
    Preview.BindPossessableObject(CameraId, Stage.Camera, World);
    return AddPreviewTracks(*Scene, FaceId, CameraId, Animation, Audio, Error);
}

FGuid AddPreviewSpawnable(UMovieScene& Scene, const TCHAR* Name, AActor& Template)
{
    const FGuid Id = Scene.AddSpawnable(Name, Template);
    auto* Track = Scene.AddTrack<UMovieSceneSpawnTrack>(Id);
    if (!Track)
    {
        return {};
    }
    UMovieSceneSection* Section = Track->CreateNewSection();
    Section->SetRange(Scene.GetPlaybackRange());
    Track->AddSection(*Section);
    return Id;
}

bool OpenGeneratedPreview(const FString& Wav, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh, FString& Error,
    const FClip* Clip, const FInferenceParameters* Parameters, USoundWave* SourceAudio, const FQaBundle* Qa,
    const TCHAR* OpenError)
{
    if (!EditorWorld() || GEditor->PlayWorld)
    {
        Error = TEXT("请先打开一个编辑器关卡并退出游戏运行状态。关卡可以为空。");
        return false;
    }
    ULevelSequence* Preview = SaveLevelPreview(Wav, RigMap, Mesh, Error, Clip, Parameters, SourceAudio, Qa);
    if (!Preview)
    {
        return false;
    }
    if (!FApp::IsUnattended() && !OpenPreview(*Preview))
    {
        Error = OpenError;
        return false;
    }
    return true;
}

struct FHeldLevel
{
    USkeletalMeshComponent* Face = nullptr;
    UAILipSyncRigMap* Map = nullptr;
    ACameraActor* Camera = nullptr;
    TStrongObjectPtr<UAILipSyncRigMap> KeepMap;
    TStrongObjectPtr<USkeletalMeshComponent> KeepFace;
    TStrongObjectPtr<ACameraActor> KeepCamera;
};

bool LoadHeldLevel(const FString& ReportPath, FQaBundle& Bundle, FHeldLevel& Level, FString& Error)
{
    if (!ResolveOpenLevel(Level.Face, Level.Map, Level.Camera, Error) || !LoadQaBundle(ReportPath, Bundle, Error))
    {
        return false;
    }
    Level.KeepMap.Reset(Level.Map);
    Level.KeepFace.Reset(Level.Face);
    Level.KeepCamera.Reset(Level.Camera);
    return true;
}
}

bool ConfigurePreviewSequence(ULevelSequence& Preview, USkeletalMesh& Mesh,
    UAnimSequence& Animation, USoundWave& Audio, FString& Error)
{
    if (!InitializePreview(Preview, &Mesh, Animation, Audio, Error))
    {
        return false;
    }
    UMovieScene& Scene = *Preview.GetMovieScene();
    // These are serialized actor templates, not actors placed in the editor world.
    auto* MeshActor = NewObject<ASkeletalMeshActor>(&Scene, TEXT("LipSyncMeshTemplate"), RF_Transactional);
    auto* Camera = NewObject<ACameraActor>(&Scene, TEXT("LipSyncCameraTemplate"), RF_Transactional);
    auto* Light = NewObject<ADirectionalLight>(&Scene, TEXT("LipSyncLightTemplate"), RF_Transactional);

    constexpr double CameraFov = 35.0;
    constexpr double AspectRatio = 16.0 / 9.0;
    const FBoxSphereBounds Bounds = Mesh.GetBounds();
    const double HalfVerticalFov = FMath::Atan(FMath::Tan(FMath::DegreesToRadians(CameraFov / 2.0)) / AspectRatio);
    const double Distance = FMath::Max(Bounds.SphereRadius * 1.1 / FMath::Sin(HalfVerticalFov), Bounds.SphereRadius + 20.0);
    // Keep the preview clear of typical level geometry; it has no dependency on the active viewport.
    const FVector Focus(0.0, 0.0, 10000.0);
    const FVector ViewDirection = Mesh.GetHasCustomDefaultEditorCamera()
        ? Mesh.GetDefaultEditorCameraRotation().Vector() : FVector(-1.0, 0.0, -0.05).GetSafeNormal();
    const FVector CameraOffset = -ViewDirection * Distance;
    const FRotator ViewRotation = (-CameraOffset).Rotation();
    auto* Component = MeshActor->GetSkeletalMeshComponent();
    MeshActor->Tags.Add(GeneratedPreviewTag);
    Component->SetSkeletalMesh(&Mesh);
    Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Component->SetRelativeLocation_Direct(Focus - Bounds.Origin);
    // Keep the preview light off the surrounding scene.
    Component->SetLightingChannels(false, false, true);

    Camera->GetRootComponent()->SetRelativeLocation_Direct(Focus + CameraOffset);
    Camera->GetRootComponent()->SetRelativeRotation_Direct(ViewRotation);
    Camera->GetCameraComponent()->SetFieldOfView(CameraFov);
    Camera->GetCameraComponent()->SetAspectRatio(AspectRatio);
    Camera->GetCameraComponent()->SetConstraintAspectRatio(true);

    Light->GetRootComponent()->SetMobility(EComponentMobility::Movable);
    Light->GetRootComponent()->SetRelativeLocation_Direct(Focus + CameraOffset);
    Light->GetRootComponent()->SetRelativeRotation_Direct(ViewRotation + FRotator(-18.0, 20.0, 0.0));
    Light->GetLightComponent()->SetLightingChannels(false, false, true);
    Light->GetLightComponent()->SetIntensity(8.0f);
    Light->GetLightComponent()->SetCastShadows(false);

    const FGuid MeshId = AddPreviewSpawnable(Scene, TEXT("Preview Mesh"), *MeshActor);
    const FGuid CameraId = AddPreviewSpawnable(Scene, TEXT("Preview Camera"), *Camera);
    const FGuid LightId = AddPreviewSpawnable(Scene, TEXT("Preview Light"), *Light);
    if (!MeshId.IsValid() || !CameraId.IsValid() || !LightId.IsValid())
    {
        Error = TEXT("Sequencer could not create the preview mesh, camera, or light.");
        return false;
    }
    return AddPreviewTracks(Scene, MeshId, CameraId, Animation, Audio, Error);
}

bool GenerateAndOpenLevelPreview(const FString& Wav, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh, FString& Error,
    const FInferenceParameters* Parameters, USoundWave* SourceAudio)
{
    return OpenGeneratedPreview(Wav, RigMap, Mesh, Error, nullptr, Parameters, SourceAudio, nullptr,
        TEXT("The assets were saved, but Unreal could not open their Level Sequence."));
}

bool OpenQaPreview(const FString& ReportPath, UAILipSyncRigMap* RigMap, USkeletalMesh& Mesh, FQaBundle& Bundle, FString& Error)
{
    return LoadQaBundle(ReportPath, Bundle, Error) && OpenGeneratedPreview(Bundle.Wav, RigMap, Mesh, Error,
        &Bundle.Clip, nullptr, nullptr, &Bundle, TEXT("质检预览已保存，但未能打开 Sequencer。"));
}

ULevelSequence* BuildOpenLevelQaPreview(const FString& ReportPath, FQaBundle& Bundle, FString& Error)
{
    FHeldLevel Level;
    if (!LoadHeldLevel(ReportPath, Bundle, Level, Error))
    {
        return nullptr;
    }
    const FPlacedPreviewStage Stage{*Level.Face, *Level.Camera};
    return SaveLevelPreview(Bundle.Wav, Level.Map, *Level.Face->GetSkeletalMeshAsset(), Error,
        &Bundle.Clip, nullptr, nullptr, &Bundle, &Stage);
}

bool ExportOpenLevelClosureQa(const FString& ReportPath, FString& Error)
{
    FQaBundle Bundle;
    FHeldLevel Level;
    if (!LoadHeldLevel(ReportPath, Bundle, Level, Error))
    {
        return false;
    }
    TStrongObjectPtr<UPoseAsset> Pose(Level.Map ? Level.Map->FacePoseAsset.LoadSynchronous() : nullptr);
    if (!Pose.Get() || !Bundle.bAligned)
    {
        Error = TEXT("Closure QA export requires an aligned clip and a MetaHuman face pose.");
        return false;
    }
    TStrongObjectPtr<UAnimSequence> Animation(NewObject<UAnimSequence>());
    Animation->SetSkeleton(Level.Face->GetSkeletalMeshAsset()->GetSkeleton());
    Animation->SetPreviewMesh(Level.Face->GetSkeletalMeshAsset(), false);
    return WriteFacePoseCurves(*Animation, *Pose, Bundle.Clip, Error) &&
        ExportClosureSnapshot(*Animation, *Pose, Bundle, FPaths::GetPath(ReportPath) / TEXT("native_original.json"), Error);
}

ULevelSequence* BuildOpenLevelClosureQaPreview(const FString& ReportPath, const FString& Variant, FString& Error)
{
    if (Variant != TEXT("original") && Variant != TEXT("script") && Variant != TEXT("model"))
    {
        Error = TEXT("Unsupported closure QA variant.");
        return nullptr;
    }
    FQaBundle Bundle;
    FHeldLevel Level;
    if (!LoadHeldLevel(ReportPath, Bundle, Level, Error))
    {
        return nullptr;
    }
    if (!Level.Map || Level.Map->FacePoseAsset.IsNull() || !Bundle.bAligned)
    {
        Error = TEXT("Closure QA preview requires an aligned clip and a MetaHuman face pose.");
        return nullptr;
    }
    const FPlacedPreviewStage Stage{*Level.Face, *Level.Camera};
    return SaveLevelPreview(Bundle.Wav, Level.Map, *Level.Face->GetSkeletalMeshAsset(), Error,
        &Bundle.Clip, nullptr, nullptr, &Bundle, &Stage, &Variant);
}

void RefreshPreviewFace()
{
    if (!GEditor || GEditor->PlayWorld)
    {
        return;
    }
    const ULevelSequence* Preview = ULevelSequenceEditorBlueprintLibrary::GetCurrentLevelSequence();
    if (!Preview)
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
    UMovieScene* Scene = Preview->GetMovieScene();
    if (!Scene)
    {
        return;
    }
    bool bRefreshed = false;
    bool bAllReady = true;
    const bool bAllowLegacyBindings = Preview->GetPathName().StartsWith(TEXT("/Game/AILipSync/"));
    for (const FMovieSceneBinding& Binding : Scene->GetBindings())
    {
        if (!Scene->FindTrack<UMovieSceneSkeletalAnimationTrack>(Binding.GetObjectGuid()))
        {
            continue;
        }
        if (!bAllowLegacyBindings)
        {
            const FMovieSceneSpawnable* Spawnable = Scene->FindSpawnable(Binding.GetObjectGuid());
            const AActor* Template = Spawnable ? Cast<AActor>(Spawnable->GetObjectTemplate()) : nullptr;
            if (!Template || !Template->ActorHasTag(GeneratedPreviewTag))
            {
                continue;
            }
        }
        const TArray<UObject*> Objects = ULevelSequenceEditorBlueprintLibrary::GetBoundObjects(
            UE::MovieScene::FRelativeObjectBindingID(Binding.GetObjectGuid()));
        bAllReady &= !Objects.IsEmpty();
        for (UObject* Object : Objects)
        {
            auto* Face = Cast<USkeletalMeshComponent>(Object);
            if (auto* Actor = Cast<ASkeletalMeshActor>(Object))
            {
                Face = Actor->GetSkeletalMeshComponent();
            }
            if (Face)
            {
                EnableEditorFaceAnimation(*Face);
            }
            if (!Face || Face->GetAnimationMode() != EAnimationMode::AnimationCustomMode || !Face->GetAnimInstance())
            {
                bAllReady = false;
                continue;
            }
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
