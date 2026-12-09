#include "AILipSyncDemo.h"

#include "AILipSyncBackend.h"
#include "AILipSyncBake.h"
#include "AILipSyncDemoSetup.h"
#include "AILipSyncQa.h"
#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/RectLight.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "EngineUtils.h"
#include "Factories/SoundFactory.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "GameMapsSettings.h"
#include "HAL/FileManager.h"
#include "LevelEditorSubsystem.h"
#include "LevelEditorViewport.h"
#include "LevelSequence.h"
#include "LevelSequenceEditorBlueprintLibrary.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "MovieScene.h"
#include "MovieScenePossessable.h"
#include "MovieSceneSequencePlayer.h"
#include "ObjectTools.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "Sections/MovieSceneSkeletalAnimationSection.h"
#include "Sound/SoundWave.h"
#include "Tracks/MovieSceneAudioTrack.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "Tracks/MovieSceneSkeletalAnimationTrack.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/MetaData.h"

namespace AILipSync
{
DEFINE_LOG_CATEGORY_STATIC(LogAILipSyncDemo, Log, All);

namespace
{
constexpr const TCHAR* DemoFolder = TEXT("/Game/AILipSync/Demo");
constexpr const TCHAR* DemoMap = TEXT("/Game/AILipSync/Demo/L_LipSyncDemo");
constexpr const TCHAR* SetupPackage = TEXT("/Game/AILipSync/Demo/DA_LipSyncDemo");
constexpr const TCHAR* SetupPath = TEXT("/Game/AILipSync/Demo/DA_LipSyncDemo.DA_LipSyncDemo");
const FName CharacterTag(TEXT("AILipSyncDemoCharacter"));
const FName CameraTag(TEXT("AILipSyncDemoCamera"));
const FName FaceComponentName(TEXT("Face"));

struct FDemoContext
{
    UAILipSyncDemoSetup* Setup = nullptr;
    USkeletalMeshComponent* Face = nullptr;
    ACameraActor* Camera = nullptr;
};

void ShowError(const FString& Error)
{
    UE_LOG(LogAILipSyncDemo, Warning, TEXT("%s"), *Error);
    if (!FApp::IsUnattended())
    {
        FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
    }
}

UWorld* EditorWorld()
{
    return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
}

USkeletalMeshComponent* FindFace(AActor& Actor)
{
    TInlineComponentArray<USkeletalMeshComponent*> Components(&Actor);
    for (USkeletalMeshComponent* Component : Components)
    {
        if (Component->GetFName() == FaceComponentName && Component->GetSkeletalMeshAsset())
        {
            return Component;
        }
    }
    return nullptr;
}

void EnableEditorFaceAnimation(USkeletalMeshComponent& Face)
{
    // This is a stationary editor preview, not PIE. Without this transient
    // flag UE can evaluate Sequencer time but leave the mesh on its first pose.
    Face.SetUpdateAnimationInEditor(true);
    Face.VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
    Face.bEnableUpdateRateOptimizations = false;
    Face.SetComponentTickEnabled(true);
}

USkeletalMesh* FindFaceTemplate(UBlueprintGeneratedClass& Class)
{
    if (auto* CDO = Cast<AActor>(Class.GetDefaultObject()))
    {
        if (USkeletalMeshComponent* Component = FindFace(*CDO))
        {
            return Component->GetSkeletalMeshAsset();
        }
    }
    for (auto* Parent = &Class; Parent; Parent = Cast<UBlueprintGeneratedClass>(Parent->GetSuperClass()))
    {
        if (!Parent->SimpleConstructionScript)
        {
            continue;
        }
        for (USCS_Node* Node : Parent->SimpleConstructionScript->GetAllNodes())
        {
            if (Node->GetVariableName() == FaceComponentName)
            {
                if (auto* Face = Cast<USkeletalMeshComponent>(Node->GetActualComponentTemplate(&Class)))
                {
                    return Face->GetSkeletalMeshAsset();
                }
            }
        }
    }
    return nullptr;
}

UPoseAsset* FindFacePoseAsset(USkeletalMesh& Mesh, FString& Error)
{
    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    TArray<FAssetData> Assets;
    Registry.GetAssetsByClass(UPoseAsset::StaticClass()->GetClassPathName(), Assets);
    for (const FName PreferredName : {FName(TEXT("mh_arkit_mapping_pose_A2F")), FName(TEXT("mh_arkit_mapping_pose"))})
    {
        for (const FAssetData& Asset : Assets)
        {
            if (Asset.AssetName == PreferredName)
            {
                if (auto* Pose = Cast<UPoseAsset>(Asset.GetAsset()); Pose && Pose->GetSkeleton() == Mesh.GetSkeleton())
                {
                    return Pose;
                }
            }
        }
    }
    Error = TEXT("Could not find a UE 5.5 mh_arkit_mapping_pose for this face mesh. Migrate the official character Blueprint and its common MetaHuman Face dependencies.");
    return nullptr;
}

bool ResolveDemo(FDemoContext& Out, FString& Error)
{
    if (!IsDemoLevelOpen() || GEditor->PlayWorld)
    {
        Error = TEXT("Open the AI Lip Sync demo level in the editor and exit Play In Editor first.");
        return false;
    }
    Out.Setup = LoadObject<UAILipSyncDemoSetup>(nullptr, SetupPath);
    UWorld* World = EditorWorld();
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        if (It->ActorHasTag(CharacterTag))
        {
            Out.Face = FindFace(**It);
        }
        else if (It->ActorHasTag(CameraTag))
        {
            Out.Camera = Cast<ACameraActor>(*It);
        }
    }
    if (!Out.Setup || !Out.Setup->RigMap || !Out.Face || !Out.Camera ||
        Out.Setup->RigMap->TargetMesh.LoadSynchronous() != Out.Face->GetSkeletalMeshAsset())
    {
        Error = TEXT("The demo level is missing its character, camera, or role mapping. Use the original demo setup.");
        return false;
    }
    return true;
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

ULevelSequence* GeneratePreview(const FString& Wav, UAILipSyncRigMap& RigMap, USkeletalMeshComponent& Face,
    ACameraActor& Camera, bool bSample, FString& Error, const FClip* PreparedClip = nullptr,
    const FInferenceParameters* Parameters = nullptr, USoundWave* SourceAudio = nullptr, const FQaBundle* Qa = nullptr)
{
    TStrongObjectPtr<USkeletalMesh> Mesh(Face.GetSkeletalMeshAsset());
    if (!Mesh)
    {
        Error = TEXT("The demo character has no face mesh.");
        return nullptr;
    }
    if (!ValidateRig(*Mesh, &RigMap, Error))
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
    if (!bLiveFace || !bLiveCamera || (!bSample && !IsDemoLevelOpen()) || !bSameWorld || !bSameMesh)
    {
        Error = FString::Printf(TEXT("The demo level or character changed during inference. No preview was replaced. [Face=%d Camera=%d World=%d Mesh=%d]"),
            bLiveFace, bLiveCamera, bSameWorld, bSameMesh);
        return nullptr;
    }
    const FString Folder = FString(DemoFolder) / (bSample ? TEXT("Sample") : Qa ? TEXT("Generated/QA") : TEXT("Generated"));
    const FString SourceName = SourceAudio ? SourceAudio->GetName() : Wav;
    const FString AssetStem = Qa ? Qa->SampleId : FPaths::GetBaseFilename(SourceName);
    const FString Stem = bSample ? TEXT("Starter") : ObjectTools::SanitizeObjectName(AssetStem).Left(70);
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
                    UE_LOG(LogAILipSyncDemo, Warning, TEXT("Could not roll back new preview file: %s"), *Filename);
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
    auto* Animation = BakeAsset(*Mesh, &RigMap, PreparedClip ? *PreparedClip : Clip, Qa ? Stem : SourceName, Error, Folder);
    if (!Animation)
    {
        return nullptr;
    }
    NewAssets.Add(Animation);
    if (Parameters)
    {
        UMetaData* Meta = Animation->GetOutermost()->GetMetaData();
        Meta->SetValue(Animation, TEXT("AILipSync.AudioMD5"), *LexToString(AudioHash));
        Meta->SetValue(Animation, TEXT("AILipSync.Parameters"), *Parameters->ToJson());
    }
    if (Qa)
    {
        UMetaData* Meta = Animation->GetOutermost()->GetMetaData();
        Meta->SetValue(Animation, TEXT("AILipSync.AudioMD5"), *Qa->AudioMD5);
        Meta->SetValue(Animation, TEXT("AILipSync.CurveMD5"), *Qa->CurveMD5);
        Meta->SetValue(Animation, TEXT("AILipSync.QaSampleId"), *Qa->SampleId);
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
        Error = TEXT("Generated the preview, but Unreal could not save its new assets. The previous preview was not replaced.");
        return nullptr;
    }
    bCommitted = true;
    UE_LOG(LogAILipSyncDemo, Display, TEXT("Saved %s (%d frames at %d fps, %.3f s of audio)"),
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
    FDemoContext Context;
    FString Error;
    if (ResolveDemo(Context, Error))
    {
        EnableEditorFaceAnimation(*Context.Face);
    }
    ULevelSequenceEditorBlueprintLibrary::Play();
    return true;
}

void SpawnLight(UWorld& World, const FVector& Location, const FVector& Focus, float Intensity, float Size, const TCHAR* Label)
{
    if (ARectLight* Light = World.SpawnActor<ARectLight>(Location, (Focus - Location).Rotation()))
    {
        Light->SetActorLabel(Label);
        auto* Component = CastChecked<URectLightComponent>(Light->GetLightComponent());
        Component->SetMobility(EComponentMobility::Movable);
        Component->SetIntensity(Intensity);
        Component->SetSourceWidth(Size);
        Component->SetSourceHeight(Size);
    }
}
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
    AnimationSection->Params.bForceCustomMode = true; // Use the baked controls, not Face_AnimBP's ARKit input path.
    Cut->SetRange(Scene->GetPlaybackRange());
    Error.Reset();
    return true;
}

bool IsDemoLevelOpen()
{
    const UWorld* World = EditorWorld();
    return World && World->GetOutermost()->GetName() == DemoMap;
}

bool FocusDemoCamera()
{
    if (!IsDemoLevelOpen() || GEditor->PlayWorld)
    {
        return false;
    }
    UWorld* World = EditorWorld();
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        if (It->ActorHasTag(CharacterTag))
        {
            if (USkeletalMeshComponent* Face = FindFace(**It))
            {
                EnableEditorFaceAnimation(*Face);
            }
            break;
        }
    }
    for (TActorIterator<ACameraActor> It(World); It; ++It)
    {
        if (!It->ActorHasTag(CameraTag))
        {
            continue;
        }
        bool bFramed = false;
        for (FLevelEditorViewportClient* View : GEditor->GetLevelViewportClients())
        {
            if (View && View->GetWorld() == World && View->IsPerspective())
            {
                View->SetViewLocation(It->GetActorLocation());
                View->SetViewRotation(It->GetActorRotation());
                View->ViewFOV = It->GetCameraComponent()->FieldOfView;
                View->Invalidate();
                bFramed = true;
            }
        }
        if (bFramed)
        {
            UE_LOG(LogAILipSyncDemo, Display, TEXT("Framed the Taro demo with its saved camera."));
        }
        return bFramed;
    }
    return false;
}

void RefreshDemoFaceForSequencer()
{
    if (!IsDemoLevelOpen() || GEditor->PlayWorld)
    {
        return;
    }
    const ULevelSequence* Preview = ULevelSequenceEditorBlueprintLibrary::GetCurrentLevelSequence();
    if (!Preview || !Preview->GetPathName().StartsWith(FString(DemoFolder) + TEXT("/")))
    {
        return;
    }
    // UE 5.5 can advance the Sequence Evaluator without refreshing the editor
    // mesh's bones. Refresh only this preview's face when the playhead changes.
    static TWeakObjectPtr<const ULevelSequence> LastPreview;
    static FFrameTime LastTime(FFrameNumber(-1));
    const auto Position = ULevelSequenceEditorBlueprintLibrary::GetLocalPosition();
    if (LastPreview.Get() == Preview && LastTime == Position.Frame)
    {
        return;
    }
    for (TActorIterator<AActor> It(EditorWorld()); It; ++It)
    {
        if (!It->ActorHasTag(CharacterTag))
        {
            continue;
        }
        if (USkeletalMeshComponent* Face = FindFace(**It); Face &&
            Face->GetAnimationMode() == EAnimationMode::AnimationCustomMode && Face->GetAnimInstance())
        {
            EnableEditorFaceAnimation(*Face);
            Face->HandleExistingParallelEvaluationTask(true, true);
            Face->TickAnimation(0.f, false);
            Face->RefreshBoneTransforms();
            LastPreview = Preview;
            LastTime = Position.Frame;
        }
        break;
    }
}

bool CanPlayDemoSample()
{
    return IsDemoLevelOpen() && !GEditor->PlayWorld && FPackageName::DoesPackageExist(SetupPackage);
}

void PlayDemoSample()
{
    FDemoContext Context;
    FString Error;
    if (!ResolveDemo(Context, Error))
    {
        ShowError(Error);
    }
    else if (!Context.Setup->Sample)
    {
        ShowError(TEXT("The baked sample is missing from this demo."));
    }
    else
    {
        if (!OpenPreview(*Context.Setup->Sample))
        {
            ShowError(TEXT("Unreal could not open the sample's Level Sequence."));
        }
    }
}

ULevelSequence* BuildDemoPreview(const FString& Wav, const FInferenceParameters* Parameters, FString& Error,
    USoundWave* SourceAudio)
{
    FDemoContext Context;
    if (!ResolveDemo(Context, Error))
    {
        return nullptr;
    }
    // The process progress dialog can pump editor events. Keep the live objects referenced during the bake.
    TStrongObjectPtr<UAILipSyncDemoSetup> Setup(Context.Setup);
    TStrongObjectPtr<USkeletalMeshComponent> Face(Context.Face);
    TStrongObjectPtr<ACameraActor> Camera(Context.Camera);
    return GeneratePreview(Wav, *Setup->RigMap, *Face, *Camera, false, Error, nullptr, Parameters, SourceAudio);
}

bool GenerateAndOpenDemoPreview(const FString& Wav, const FInferenceParameters* Parameters, FString& Error,
    USoundWave* SourceAudio)
{
    if (ULevelSequence* Preview = BuildDemoPreview(Wav, Parameters, Error, SourceAudio))
    {
        if (!FApp::IsUnattended() && !OpenPreview(*Preview))
        {
            Error = TEXT("The assets were saved, but Unreal could not open their Level Sequence.");
            return false;
        }
        return true;
    }
    return false;
}

ULevelSequence* BuildQaDemoPreview(const FString& ReportPath, FQaBundle& Bundle, FString& Error)
{
    FDemoContext Context;
    if (!ResolveDemo(Context, Error) || !LoadQaBundle(ReportPath, Bundle, Error))
    {
        return nullptr;
    }
    return GeneratePreview(Bundle.Wav, *Context.Setup->RigMap, *Context.Face, *Context.Camera,
        false, Error, &Bundle.Clip, nullptr, nullptr, &Bundle);
}

bool OpenQaDemoPreview(const FString& ReportPath, FQaBundle& Bundle, FString& Error)
{
    if (ULevelSequence* Preview = BuildQaDemoPreview(ReportPath, Bundle, Error))
    {
        if (!FApp::IsUnattended() && !OpenPreview(*Preview))
        {
            Error = TEXT("质检预览已保存，但未能打开 Sequencer。");
            return false;
        }
        return true;
    }
    return false;
}

void GenerateDemoPreviewFromWav(const FString& Wav)
{
    FString Error;
    if (!GenerateAndOpenDemoPreview(Wav, nullptr, Error))
    {
        ShowError(Error);
    }
}

void CreateDemoFromBlueprint(UBlueprint& Blueprint)
{
    if (!GEditor || GEditor->PlayWorld)
    {
        return;
    }
    if (FPackageName::DoesPackageExist(DemoMap) || FindPackage(nullptr, DemoMap) ||
        FPackageName::DoesPackageExist(SetupPackage) || FindPackage(nullptr, SetupPackage))
    {
        ShowError(TEXT("This demo level or setup already exists. The setup action will not overwrite it."));
        return;
    }
    TStrongObjectPtr<UBlueprint> KeepBlueprint(&Blueprint);
    auto* Class = Cast<UBlueprintGeneratedClass>(Blueprint.GeneratedClass);
    USkeletalMesh* TemplateMesh = Class && Class->IsChildOf(AActor::StaticClass()) ? FindFaceTemplate(*Class) : nullptr;
    FString Error;
    if (!TemplateMesh || !TemplateMesh->GetPostProcessAnimBlueprint())
    {
        ShowError(TEXT("Select a complete UE 5.5 MetaHuman Blueprint with a Face component and RigLogic post-process Anim Blueprint."));
        return;
    }
    UPoseAsset* Pose = FindFacePoseAsset(*TemplateMesh, Error);
    if (!Pose)
    {
        ShowError(Error);
        return;
    }
    TStrongObjectPtr<USkeletalMesh> KeepTemplateMesh(TemplateMesh);
    TStrongObjectPtr<UPoseAsset> KeepPose(Pose);
    TStrongObjectPtr<UAILipSyncRigMap> ValidationMap(NewObject<UAILipSyncRigMap>());
    ValidationMap->TargetMesh = TemplateMesh;
    ValidationMap->FacePoseAsset = Pose;
    if (!ValidateRig(*TemplateMesh, ValidationMap.Get(), Error))
    {
        ShowError(Error);
        return;
    }
    const FString SampleWav = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() /
        TEXT("ThirdParty/Audio2Face-3D-SDK/sample-data/audio_4sec_16k_s16le.wav"));
    if (!FPaths::FileExists(SampleWav))
    {
        ShowError(TEXT("The local four-second SDK sample WAV is missing. Restore it before setting up the demo."));
        return;
    }
    // Check the local backend before creating or saving a level.
    FClip SampleClip;
    if (!RunBackend(SampleWav, SampleClip, Error))
    {
        ShowError(Error + TEXT("\nRestart with OpenDemo.cmd to configure CUDA and TensorRT."));
        return;
    }

    auto* LevelEditor = GEditor->GetEditorSubsystem<ULevelEditorSubsystem>();
    if (!LevelEditor || !LevelEditor->NewLevel(DemoMap))
    {
        ShowError(TEXT("Unreal did not create the demo level. The startup level was not changed."));
        return;
    }
    // NewLevel saves a copy of the temporary world. Reload the package so that
    // Sequencer's possessable paths are resolved in the final /Game map.
    if (!LevelEditor->LoadLevel(DemoMap) || !IsDemoLevelOpen())
    {
        ShowError(TEXT("Unreal could not reopen the new demo level with its final package name. The startup level was not changed."));
        return;
    }
    UWorld* World = EditorWorld();
    AActor* Character = World->SpawnActor<AActor>(Class, FTransform::Identity);
    if (Character)
    {
        // Editing an actor label can reconstruct Blueprint-owned components.
        Character->SetActorLabel(TEXT("Lip Sync Demo Character"));
        Character->Tags.AddUnique(CharacterTag);
    }
    USkeletalMeshComponent* Face = Character ? FindFace(*Character) : nullptr;
    if (!Face || Face->GetSkeletalMeshAsset() != TemplateMesh || !Face->DoesSocketExist(TEXT("head")))
    {
        ShowError(TEXT("The Blueprint did not spawn the expected face mesh and head bone. The startup level was not changed."));
        return;
    }
    // Keep the demo body in its authored neutral pose while Sequencer overrides only Face.
    // With no body motion, the neck does not need Face_AnimBP's live body-pose forwarding.
    TInlineComponentArray<USkeletalMeshComponent*> Parts(Character);
    for (USkeletalMeshComponent* Part : Parts)
    {
        if (Part->GetFName() == TEXT("Body"))
        {
            Part->SetAnimationMode(EAnimationMode::AnimationSingleNode);
            Part->SetAnimation(nullptr);
            Part->RefreshBoneTransforms();
            break;
        }
    }
    Face->SetDisablePostProcessBlueprint(false);
    Face->RefreshBoneTransforms();
    const FVector Head = Face->GetSocketLocation(TEXT("head"));
    FVector Front = Character->GetActorForwardVector().GetSafeNormal2D();
    if (Face->DoesSocketExist(TEXT("FACIAL_L_Eye")) && Face->DoesSocketExist(TEXT("FACIAL_R_Eye")))
    {
        const FVector Eyes = (Face->GetSocketLocation(TEXT("FACIAL_L_Eye")) +
            Face->GetSocketLocation(TEXT("FACIAL_R_Eye"))) * 0.5;
        const FVector HeadFront = (Eyes - Head).GetSafeNormal2D();
        if (!HeadFront.IsNearlyZero())
        {
            Front = HeadFront;
        }
    }
    const FVector Side = FVector::CrossProduct(FVector::UpVector, Front);
    const FVector Focus = Head + Front * 8.f + FVector(0, 0, 4);
    const FVector CameraLocation = Focus + Front * 120.f + FVector(0, 0, 4);
    auto* Camera = World->SpawnActor<ACameraActor>(CameraLocation, (Focus - CameraLocation).Rotation());
    if (!Camera)
    {
        ShowError(TEXT("Could not spawn the demo camera."));
        return;
    }
    Camera->SetActorLabel(TEXT("Lip Sync Demo Camera"));
    Camera->Tags.AddUnique(CameraTag);
    Camera->GetCameraComponent()->SetFieldOfView(30.f);
    SpawnLight(*World, Focus + Front * 100.f - Side * 55.f + FVector(0, 0, 60), Focus, 2700.f, 65.f, TEXT("Lip Sync Key"));
    SpawnLight(*World, Focus + Front * 75.f + Side * 80.f + FVector(0, 0, 30), Focus, 1600.f, 90.f, TEXT("Lip Sync Fill"));
    SpawnLight(*World, Focus - Front * 65.f + Side * 45.f + FVector(0, 0, 65), Focus, 1200.f, 45.f, TEXT("Lip Sync Rim"));
    GEditor->MoveViewportCamerasToActor(*Camera, true);

    auto* Map = NewAsset<UAILipSyncRigMap>(FString(DemoFolder) / TEXT("DA_MetaHumanFaceMap"));
    Map->TargetMesh = TemplateMesh;
    Map->FacePoseAsset = Pose;
    RegisterAsset(*Map);
    Face = FindFace(*Character);
    if (!Face)
    {
        ShowError(TEXT("The character Face component is unavailable after scene setup."));
        return;
    }
    auto* Preview = GeneratePreview(SampleWav, *Map, *Face, *Camera, true, Error, &SampleClip);
    if (!Preview)
    {
        ShowError(Error + TEXT("\nThe startup level was not changed."));
        return;
    }
    auto* Setup = NewAsset<UAILipSyncDemoSetup>(FString(DemoFolder) / TEXT("DA_LipSyncDemo"));
    Setup->RigMap = Map;
    Setup->Sample = Preview;
    RegisterAsset(*Setup);
    World->MarkPackageDirty();
    if (!UEditorLoadingAndSavingUtils::SavePackages({Map->GetPackage(), Setup->GetPackage()}, true) ||
        !LevelEditor->SaveCurrentLevel())
    {
        ShowError(TEXT("Unreal could not save the completed demo. The startup level was not changed."));
        return;
    }

    auto* Maps = GetMutableDefault<UGameMapsSettings>();
    const FString MapObjectPath = FString(DemoMap) + TEXT(".L_LipSyncDemo");
    const FSoftObjectPath PreviousEditorMap = Maps->EditorStartupMap;
    const FString PreviousGameMap = UGameMapsSettings::GetGameDefaultMap();
    Maps->EditorStartupMap = FSoftObjectPath(MapObjectPath);
    UGameMapsSettings::SetGameDefaultMap(MapObjectPath);
    if (!Maps->TryUpdateDefaultConfigFile())
    {
        Maps->EditorStartupMap = PreviousEditorMap;
        UGameMapsSettings::SetGameDefaultMap(PreviousGameMap);
        ShowError(TEXT("The demo was saved, but Unreal could not set the startup map. Set L_LipSyncDemo in Project Settings > Maps & Modes."));
        return;
    }
    UE_LOG(LogAILipSyncDemo, Display, TEXT("Created and saved demo startup map %s"), *MapObjectPath);
}
}
