#include "AILipSyncInferencePanel.h"

#include "AILipSyncAudio.h"
#include "AILipSyncBackend.h"
#include "AILipSyncBake.h"
#include "AILipSyncPreview.h"
#include "AILipSyncQa.h"
#include "AILipSyncSettings.h"
#include "Animation/AnimSequence.h"
#include "ContentBrowserModule.h"
#include "DesktopPlatformModule.h"
#include "IContentBrowserSingleton.h"
#include "Editor.h"
#include "EditorFramework/AssetImportData.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/FileManager.h"
#include "IDesktopPlatform.h"
#include "ISettingsModule.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Modules/ModuleManager.h"
#include "PropertyCustomizationHelpers.h"
#include "Sound/SoundWave.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/MetaData.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AILipSyncInferencePanel"

namespace AILipSync
{
namespace
{
const FName InferenceTabId(TEXT("AILipSync.InferencePanel"));
constexpr const TCHAR* PickerConfigSection = TEXT("AILipSync.FilePicker");
constexpr const TCHAR* QaDirectoryKey = TEXT("LastQaReportDirectory");
TWeakPtr<SDockTab> InferenceTab;
DEFINE_LOG_CATEGORY_STATIC(LogAILipSyncPanel, Log, All);

enum class ETargetKind : uint8
{
    Mesh,
    FaceMap
};

UClass* GetTargetClass(ETargetKind Kind)
{
    return Kind == ETargetKind::Mesh ? USkeletalMesh::StaticClass() : UAILipSyncRigMap::StaticClass();
}

FText GetTargetLabel(ETargetKind Kind)
{
    return Kind == ETargetKind::Mesh ? LOCTEXT("TargetMesh", "骨骼网格体") : LOCTEXT("TargetMap", "面部映射资产");
}

struct FPanelState
{
    FInferenceParameters Parameters;
    ETargetKind TargetKind = ETargetKind::FaceMap;
    FAssetData Target;
    FAssetData Audio;
    FString Wav;
    FText Status;
    bool bRunning = false;
    bool bHasModel = false;
    bool bTriedModel = false;
    bool bModelReadQueued = false;
    bool bReloadRequested = false;
    TWeakPtr<SVerticalBox> ModelControls;
    FDelegateHandle SettingsChangedHandle;

    FString TargetPath(ETargetKind Kind) const
    {
        return Kind == TargetKind ? Target.GetSoftObjectPath().ToString() : FString();
    }

    void SetTargetKind(ETargetKind Kind)
    {
        if (TargetKind != Kind)
        {
            TargetKind = Kind;
            Target = FAssetData();
            ClearResult();
        }
    }

    void SetTarget(const FAssetData& Asset)
    {
        if (const UClass* Class = Asset.GetClass())
        {
            TargetKind = Class->IsChildOf(UAILipSyncRigMap::StaticClass()) ? ETargetKind::FaceMap : ETargetKind::Mesh;
        }
        Target = Asset;
        ClearResult();
    }

    void ClearResult()
    {
        if (bHasModel)
        {
            Status = FText::GetEmpty();
        }
    }
};

TWeakPtr<FPanelState> PanelState;

const void* GetPickerParent(const TWeakPtr<SDockTab>& WeakTab)
{
    return FSlateApplication::Get().FindBestParentWindowHandleForDialogs(WeakTab.Pin());
}

FString DefaultModelDirectory()
{
    const FString Configured = GetDefault<UAILipSyncSettings>()->Model;
    if (!Configured.IsEmpty())
    {
        const FString Full = FPaths::ConvertRelativePathToFull(FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()), Configured);
        const FString Folder = FPaths::GetPath(Full);
        if (FPaths::DirectoryExists(Folder))
        {
            return Folder;
        }
    }
    const FString Fallback = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("ThirdParty/Models/Claire"));
    IFileManager::Get().MakeDirectory(*Fallback, true);
    return Fallback;
}

FString GetQaReportDirectory(const FPanelState& State)
{
    FString AudioFile = State.Wav;
    if (AudioFile.IsEmpty() && State.Audio.IsValid())
    {
        if (const USoundWave* Sound = Cast<USoundWave>(State.Audio.GetAsset()); Sound && Sound->AssetImportData)
        {
            AudioFile = Sound->AssetImportData->GetFirstFilename();
        }
    }
    if (!AudioFile.IsEmpty())
    {
        const FString AudioFolder = FPaths::GetPath(FPaths::ConvertRelativePathToFull(AudioFile));
        if (FPaths::FileExists(AudioFolder / TEXT("review.qa.json")))
        {
            return AudioFolder;
        }
    }

    IFileManager& Files = IFileManager::Get();
    FString RecentFolder;
    if (GConfig && GConfig->GetString(PickerConfigSection, QaDirectoryKey, RecentFolder, GEditorPerProjectIni) &&
        Files.DirectoryExists(*RecentFolder))
    {
        return RecentFolder;
    }

    const FString QaRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("AILipSync/QA"));
    if (Files.DirectoryExists(*QaRoot))
    {
        TArray<FString> Reports;
        Files.FindFiles(Reports, *(QaRoot / TEXT("*.qa.json")), true, false);
        if (!Reports.IsEmpty())
        {
            return QaRoot;
        }
        // Prefer unmodified evaluation bundles to test fixtures when both exist.
        Files.FindFilesRecursive(Reports, *(QaRoot / TEXT("bundles")), TEXT("*.qa.json"), true, false);
        if (Reports.IsEmpty())
        {
            Files.FindFilesRecursive(Reports, *QaRoot, TEXT("*.qa.json"), true, false);
        }
        Reports.Sort();
        return Reports.IsEmpty() ? QaRoot : FPaths::GetPath(Reports[0]);
    }
    return FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
}

void RememberQaReportDirectory(const FString& Report)
{
    if (GConfig)
    {
        const FString Folder = FPaths::GetPath(FPaths::ConvertRelativePathToFull(Report));
        GConfig->SetString(PickerConfigSection, QaDirectoryKey, *Folder, GEditorPerProjectIni);
        GConfig->Flush(false, GEditorPerProjectIni);
    }
}

bool ResolveTarget(const FPanelState& State, TStrongObjectPtr<UObject>& TargetObject, UAILipSyncRigMap*& Map,
    TStrongObjectPtr<USkeletalMesh>& Mesh, FString& Error)
{
    TargetObject.Reset(State.Target.GetAsset());
    Map = Cast<UAILipSyncRigMap>(TargetObject.Get());
    Mesh.Reset(Map ? Map->TargetMesh.LoadSynchronous() : Cast<USkeletalMesh>(TargetObject.Get()));
    if (!Mesh)
    {
        Error = LOCTEXT("MissingTargetMesh", "请选择骨骼网格体，或在映射资产里设置目标网格体。").ToString();
        return false;
    }
    return ValidateRig(*Mesh, Map, Error);
}

bool GeneratePreview(const FPanelState& State, FText& Status, FString& Error)
{
    TStrongObjectPtr<UObject> TargetObject;
    UAILipSyncRigMap* Map = nullptr;
    TStrongObjectPtr<USkeletalMesh> Mesh;
    if (!ResolveTarget(State, TargetObject, Map, Mesh, Error))
    {
        return false;
    }

    const FAssetData Audio = State.Audio;
    TStrongObjectPtr<USoundWave> Sound(Audio.IsValid() ? Cast<USoundWave>(Audio.GetAsset()) : nullptr);
    FString Wav = State.Wav;
    bool bDeleteWav = false;
    bool bConvertedWav = false;
    if (Audio.IsValid())
    {
        if (!Sound || !WriteInferenceWav(*Sound, Wav, Error))
        {
            if (!Sound) { Error = LOCTEXT("MissingSound", "无法加载所选音频资产。").ToString(); }
            return false;
        }
        bDeleteWav = true;
    }
    else if (!Wav.IsEmpty())
    {
        FString Prepared;
        if (!PrepareInferenceWavFile(Wav, Prepared, bDeleteWav, Error))
        {
            return false;
        }
        bConvertedWav = bDeleteWav;
        Wav = MoveTemp(Prepared);
    }
    ON_SCOPE_EXIT
    {
        if (bDeleteWav)
        {
            IFileManager::Get().Delete(*Wav, false, false, true);
        }
    };
    const auto NoteConversion = [&]()
    {
        if (bConvertedWav)
        {
            Status = FText::Format(LOCTEXT("WavConverted", "{0}\n所选 WAV 已自动转为 16 kHz、单声道、16 位 PCM，源文件未修改。"), Status);
        }
    };
    FLevelStage Stage;
    FString StageError;
    const ELevelStageResult StageResult = FindLevelStage(*Mesh, Stage, StageError);
    if (StageResult == ELevelStageResult::Ambiguous)
    {
        Error = StageError;
        return false;
    }
    if (StageResult == ELevelStageResult::Ready)
    {
        Status = LOCTEXT("SequenceFinished", "已保存动画和 Level Sequence，并在 Sequencer 中打开音画预览。");
        const bool bReady = GenerateAndOpenLevelPreview(Wav, Map, *Mesh, Error, &State.Parameters, Sound.Get());
        if (bReady)
        {
            NoteConversion();
        }
        return bReady;
    }

    const FMD5Hash Hash = FMD5Hash::HashFile(*Wav);
    if (!Hash.IsValid())
    {
        Error = LOCTEXT("UnreadableWav", "无法读取所选 WAV。").ToString();
        return false;
    }
    FString OutputFolder;
    if (!ResolveAnimationOutputFolder(OutputFolder, Error))
    {
        return false;
    }
    FClip Clip;
    if (!RunBackend(Wav, Clip, Error, &State.Parameters))
    {
        return false;
    }
    if (!GEditor || GEditor->PlayWorld || !IsValid(Mesh.Get()) || (Map && !IsValid(Map)))
    {
        Error = LOCTEXT("TargetChanged", "推理期间目标或编辑器状态发生变化，未创建动画。").ToString();
        return false;
    }
    UAnimSequence* Sequence = BakeAsset(*Mesh, Map, Clip, Sound ? Sound->GetName() : Wav, Error, OutputFolder);
    if (!Sequence)
    {
        return false;
    }
    UMetaData* Meta = Sequence->GetOutermost()->GetMetaData();
    Meta->SetValue(Sequence, TEXT("AILipSync.AudioMD5"), *LexToString(Hash));
    Meta->SetValue(Sequence, TEXT("AILipSync.Parameters"), *State.Parameters.ToJson());
    if (Sound)
    {
        Meta->SetValue(Sequence, TEXT("AILipSync.SourceAudio"), *Sound->GetPathName());
    }
    const TArray<UObject*> Assets{Sequence};
    GEditor->SyncBrowserToObjects(Assets);
    UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
    const bool bOpened = Editors && Editors->OpenEditorForAsset(Sequence);
    const FText Saved = bOpened ?
        LOCTEXT("AssetFinished", "已打开动画预览。请保存动画及有改动的骨架资产。") :
        LOCTEXT("AssetCreated", "动画已生成。可在内容浏览器中打开预览，确认后请保存。");
    Status = FText::Format(LOCTEXT("AssetWithoutStage", "{0}\n当前关卡里没有匹配的角色和摄像机，因此没有建立 Sequencer。把角色和一台摄像机放进关卡后再生成，即可同步预览音画。"), Saved);
    NoteConversion();
    return true;
}

FString AnimationOutputLabel()
{
    FString Folder;
    FString Error;
    if (ResolveAnimationOutputFolder(Folder, Error))
    {
        return Folder;
    }
    const FString Raw = GetDefault<UAILipSyncSettings>()->AnimationSequenceDirectory.Path;
    return Raw.IsEmpty() ? FString(GeneratedFolder) : Raw;
}

void SaveAnimationOutputFolder(const FString& Path)
{
    if (UAILipSyncSettings* Settings = GetMutableDefault<UAILipSyncSettings>())
    {
        Settings->AnimationSequenceDirectory.Path = Path;
        Settings->SaveConfig();
    }
}

TSharedRef<SWidget> MakeOutputFolderRow(const TSharedRef<STextBlock>& Label)
{
    const TSharedRef<TWeakPtr<SComboButton>> Button = MakeShared<TWeakPtr<SComboButton>>();
    const TSharedRef<SComboButton> Combo = SNew(SComboButton)
        .ToolTipText(LOCTEXT("OutputFolderTip", "生成的 Animation Sequence 保存到此 Content 目录。默认 /Game/AILipSync/Generated。"))
        .OnGetMenuContent_Lambda([Label, Button]
        {
            FContentBrowserModule& ContentBrowser = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
            FPathPickerConfig Config;
            Config.DefaultPath = AnimationOutputLabel();
            Config.bAllowContextMenu = false;
            Config.bFocusSearchBoxWhenOpened = false;
            Config.OnPathSelected = FOnPathSelected::CreateLambda([Label, Button](const FString& Path)
            {
                SaveAnimationOutputFolder(Path);
                Label->SetText(FText::FromString(AnimationOutputLabel()));
                if (const TSharedPtr<SComboButton> Picker = Button->Pin())
                {
                    Picker->SetIsOpen(false);
                }
            });
            return SNew(SBox).WidthOverride(300.f).HeightOverride(300.f)
                [ContentBrowser.Get().CreatePathPicker(Config)];
        })
        .ButtonContent()
        [
            Label
        ];
    *Button = Combo;
    return SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 2)
        [SNew(STextBlock).Text(LOCTEXT("OutputFolder", "动画序列目录"))]
        + SVerticalBox::Slot().AutoHeight()
        [Combo];
}

TSharedRef<SWidget> MakeTargetPicker(const TSharedRef<FPanelState>& State, ETargetKind Kind)
{
    return SNew(SObjectPropertyEntryBox).AllowedClass(GetTargetClass(Kind)).AllowClear(true)
        .ObjectPath_Lambda([State, Kind] { return State->TargetPath(Kind); })
        .OnObjectChanged_Lambda([State, Kind](const FAssetData& Asset)
        {
            if (State->TargetKind == Kind)
            {
                State->SetTarget(Asset);
            }
        });
}

TSharedRef<SWidget> MakeTargetRow(const TSharedRef<FPanelState>& State)
{
    return SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 2)
        [SNew(STextBlock).Text(LOCTEXT("Character", "角色"))]
        + SVerticalBox::Slot().AutoHeight()
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
            [
                SNew(SComboButton)
                .ToolTipText(LOCTEXT("TargetKindTip", "选择角色资产类型，再在右侧选取对应资产。"))
                .OnGetMenuContent_Lambda([State]()
                {
                    FMenuBuilder Menu(true, nullptr);
                    for (const ETargetKind Kind : {ETargetKind::Mesh, ETargetKind::FaceMap})
                    {
                        Menu.AddMenuEntry(GetTargetLabel(Kind), FText::GetEmpty(), FSlateIcon(),
                            FUIAction(FExecuteAction::CreateLambda([State, Kind] { State->SetTargetKind(Kind); }),
                                FCanExecuteAction(),
                                FIsActionChecked::CreateLambda([State, Kind] { return State->TargetKind == Kind; })),
                            NAME_None, EUserInterfaceActionType::RadioButton);
                    }
                    return Menu.MakeWidget();
                })
                .ButtonContent()[SNew(STextBlock).Text_Lambda([State] { return GetTargetLabel(State->TargetKind); })]
            ]
            + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
            [
                SNew(SWidgetSwitcher).WidgetIndex_Lambda([State] { return static_cast<int32>(State->TargetKind); })
                + SWidgetSwitcher::Slot()[MakeTargetPicker(State, ETargetKind::Mesh)]
                + SWidgetSwitcher::Slot()[MakeTargetPicker(State, ETargetKind::FaceMap)]
            ]
        ];
}

FText GetParameterLabel(const FString& Name)
{
    static const TMap<FString, FText> Labels
    {
        { TEXT("amazement"), LOCTEXT("EmotionAmazement", "惊叹") },
        { TEXT("anger"), LOCTEXT("EmotionAnger", "愤怒") },
        { TEXT("cheekiness"), LOCTEXT("EmotionCheekiness", "俏皮") },
        { TEXT("disgust"), LOCTEXT("EmotionDisgust", "厌恶") },
        { TEXT("fear"), LOCTEXT("EmotionFear", "害怕") },
        { TEXT("grief"), LOCTEXT("EmotionGrief", "哀痛") },
        { TEXT("joy"), LOCTEXT("EmotionJoy", "喜悦") },
        { TEXT("outofbreath"), LOCTEXT("EmotionOutOfBreath", "喘息") },
        { TEXT("pain"), LOCTEXT("EmotionPain", "疼痛") },
        { TEXT("sadness"), LOCTEXT("EmotionSadness", "悲伤") },
        { TEXT("upper-face-strength"), LOCTEXT("UpperStrength", "上脸动作幅度") },
        { TEXT("lower-face-strength"), LOCTEXT("LowerStrength", "下脸动作幅度") },
        { TEXT("upper-face-smoothing"), LOCTEXT("UpperSmoothing", "上脸平滑时间（秒）") },
        { TEXT("lower-face-smoothing"), LOCTEXT("LowerSmoothing", "下脸平滑时间（秒）") }
    };
    const FText* Label = Labels.Find(Name);
    return Label ? *Label : FText::FromString(Name);
}

TSharedRef<SVerticalBox> MakeControls(const TSharedRef<FPanelState>& State, bool bSkin)
{
    auto& Items = bSkin ? State->Parameters.Skin : State->Parameters.Emotions;
    TSharedRef<SVerticalBox> Controls = SNew(SVerticalBox);
    for (int32 Index = 0; Index < Items.Num(); ++Index)
    {
        const auto Value = [State, Index, bSkin]() -> FInferenceParameter&
        {
            return (bSkin ? State->Parameters.Skin : State->Parameters.Emotions)[Index];
        };
        const FInferenceParameter& Item = Items[Index];
        const FText ParameterId = FText::FromString(Item.Name);
        Controls->AddSlot().AutoHeight().Padding(0, 2)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
            [SNew(STextBlock).Text(GetParameterLabel(Item.Name)).ToolTipText(ParameterId)]
            + SHorizontalBox::Slot().FillWidth(1)
            [
                SNew(SSpinBox<float>)
                .ToolTipText(ParameterId)
                .MinValue(0.f).MinSliderValue(0.f).MaxValue(Item.Maximum).MaxSliderValue(Item.Maximum)
                .Delta(Item.Maximum <= 0.1f ? 0.001f : 0.01f).MaxFractionalDigits(4)
                .Value_Lambda([Value] { return Value().Value; })
                .OnValueChanged_Lambda([Value](float NewValue) { Value().Value = NewValue; })
                .OnValueCommitted_Lambda([Value](float NewValue, ETextCommit::Type) { Value().Value = NewValue; })
            ]
        ];
    }
    return Controls;
}

void ReadModelIntoPanel(const TSharedRef<FPanelState>& State, const TSharedRef<SVerticalBox>& ModelControls)
{
    State->bTriedModel = true;
    FString Error;
    State->bHasModel = DescribeBackend(State->Parameters, Error);
    ModelControls->ClearChildren();
    if (State->bHasModel)
    {
        ModelControls->AddSlot().AutoHeight().Padding(0, 4)
        [
            SNew(STextBlock).AutoWrapText(true)
            .Text(FText::Format(LOCTEXT("Emotions", "模型：{0} | 情绪权重（0–1，应用于整段音频）"),
                FText::FromString(State->Parameters.ModelId)))
        ];
        ModelControls->AddSlot().AutoHeight()[MakeControls(State, false)];
        ModelControls->AddSlot().AutoHeight().Padding(0, 8)
        [
            SNew(SExpandableArea).InitiallyCollapsed(true)
            .HeaderContent()[SNew(STextBlock).Text(LOCTEXT("Advanced", "高级面部参数"))]
            .BodyContent()[MakeControls(State, true)]
        ];
        State->Status = FText::GetEmpty();
    }
    else
    {
        State->Status = FText::Format(LOCTEXT("DescribeFailed", "无法读取模型参数。请确认模型目录里已有 network.trt，且 CUDA / TensorRT 位于 ThirdParty 或项目设置中填写的目录。\n{0}"),
            FText::FromString(Error.Left(600)));
    }
}

void QueueModelRead(const TSharedRef<SDockTab>& Tab, const TSharedRef<FPanelState>& State,
    const TWeakPtr<SVerticalBox>& WeakModelControls)
{
    if (State->bModelReadQueued || State->bTriedModel)
    {
        return;
    }
    State->bModelReadQueued = true;
    const TWeakPtr<SDockTab> WeakTab = Tab;
    Tab->RegisterActiveTimer(0.f, FWidgetActiveTimerDelegate::CreateLambda(
        [State, WeakTab, WeakModelControls](double, float)
        {
            State->bModelReadQueued = false;
            const TSharedPtr<SDockTab> LiveTab = WeakTab.Pin();
            const TSharedPtr<SVerticalBox> ModelControls = WeakModelControls.Pin();
            if (!LiveTab || !LiveTab->IsForeground() || !ModelControls || State->bTriedModel)
            {
                return EActiveTimerReturnType::Stop;
            }
            ReadModelIntoPanel(State, ModelControls.ToSharedRef());
            return EActiveTimerReturnType::Stop;
        }));
}

bool AffectsLoadedModel(const FPropertyChangedEvent& Event)
{
    const bool bInteractive = (Event.ChangeType & EPropertyChangeType::Interactive) != 0;
    const bool bCommitted = (Event.ChangeType & (EPropertyChangeType::ValueSet | EPropertyChangeType::Unspecified)) != 0;
    if (bInteractive && !bCommitted)
    {
        return false;
    }
    const FName Member = Event.GetMemberPropertyName();
    return Member != GET_MEMBER_NAME_CHECKED(UAILipSyncSettings, TimeoutSeconds)
        && Member != GET_MEMBER_NAME_CHECKED(UAILipSyncSettings, AnimationSequenceDirectory);
}

void ReloadModelNow(const TSharedRef<FPanelState>& State)
{
    State->bReloadRequested = false;
    const TSharedPtr<SVerticalBox> Controls = State->ModelControls.Pin();
    if (!Controls)
    {
        return;
    }
    State->bTriedModel = false;
    State->bModelReadQueued = false;
    State->bHasModel = false;
    Controls->ClearChildren();
    ReadModelIntoPanel(State, Controls.ToSharedRef());
}

struct FBusyScope
{
    TSharedRef<FPanelState> State;
    TGuardValue<bool> Running;

    explicit FBusyScope(const TSharedRef<FPanelState>& InState)
        : State(InState), Running(State->bRunning, true)
    {
    }

    ~FBusyScope()
    {
        if (State->bReloadRequested)
        {
            ReloadModelNow(State);
        }
    }
};

TSharedRef<SDockTab> SpawnInferenceTab(const FSpawnTabArgs&)
{
    const TSharedRef<FPanelState> State = MakeShared<FPanelState>();
    PanelState = State;
    const TSharedRef<SDockTab> Tab = SNew(SDockTab)
        .TabRole(ETabRole::NomadTab)
        .Label(LOCTEXT("Title", "AI 口型"));
    InferenceTab = Tab;
    const TWeakPtr<SDockTab> WeakTab = Tab;
    const TSharedRef<SVerticalBox> ModelControls = SNew(SVerticalBox);
    State->ModelControls = ModelControls;
    const TSharedRef<STextBlock> OutputFolderLabel = SNew(STextBlock).Text(FText::FromString(AnimationOutputLabel()));
    const TSharedRef<SVerticalBox> Inputs = SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(14, 12, 14, 4)
        [MakeTargetRow(State)]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 4)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 2)
            [SNew(STextBlock).Text(LOCTEXT("AudioAsset", "音频资产"))]
            + SVerticalBox::Slot().AutoHeight()
            [
                SNew(SObjectPropertyEntryBox).AllowedClass(USoundWave::StaticClass()).AllowClear(true)
                .ObjectPath_Lambda([State] { return State->Audio.GetSoftObjectPath().ToString(); })
                .OnObjectChanged_Lambda([State](const FAssetData& Asset)
                {
                    State->Audio = Asset;
                    if (Asset.IsValid())
                    {
                        State->Wav.Reset();
                    }
                    State->ClearResult();
                })
            ]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 10)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(0, 0, 8, 0)
            [
                SNew(STextBlock).AutoWrapText(true)
                .Text_Lambda([State] { return State->Wav.IsEmpty() ?
                    LOCTEXT("SelectAudio", "或选择本地 WAV（生成时自动转为 16 kHz 单声道）") : FText::FromString(State->Wav); })
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
            [
                SNew(SButton).Text(LOCTEXT("Browse", "浏览 WAV…"))
                .ToolTipText(LOCTEXT("BrowseTip", "Audio2Face 需要 16 kHz、单声道、16 位 PCM。其他采样率、声道或位深会在生成前自动转换，源文件不会被修改。"))
                .OnClicked_Lambda([State, WeakTab]
                {
                    TArray<FString> Files;
                    if (IDesktopPlatform* Desktop = FDesktopPlatformModule::Get())
                    {
                        const FString InitialDir = State->Wav.IsEmpty() ? FPaths::ProjectDir() : FPaths::GetPath(State->Wav);
                        if (Desktop->OpenFileDialog(GetPickerParent(WeakTab),
                            LOCTEXT("PickWavTitle", "选择 WAV").ToString(),
                            InitialDir, TEXT(""), LOCTEXT("WavFilter", "WAV 音频 (*.wav)|*.wav").ToString(),
                            EFileDialogFlags::None, Files) && !Files.IsEmpty())
                        {
                            State->Wav = MoveTemp(Files[0]);
                            State->Audio = FAssetData();
                            State->ClearResult();
                        }
                    }
                    return FReply::Handled();
                })
            ]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 4)
        [MakeOutputFolderRow(OutputFolderLabel)]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 2)[ModelControls];

    Tab->SetContent(
        SNew(SVerticalBox).IsEnabled_Lambda([State] { return !State->bRunning; })
        + SVerticalBox::Slot().FillHeight(1.f)
        [
            SNew(SScrollBox)
            + SScrollBox::Slot()[Inputs]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 4)
        [
            SNew(STextBlock).AutoWrapText(true).Text_Lambda([State] { return State->Status; })
            .Visibility_Lambda([State] { return State->Status.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 8)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
            [
                SNew(SButton).Text(LOCTEXT("Prepare", "准备模型…"))
                .ToolTipText(LOCTEXT("PrepareTip", "选择目录并下载 Claire v2.3.1。已有的完整文件会跳过。network.trt 仍需本机 TensorRT 生成。"))
                .OnClicked_Lambda([State, WeakTab]
                {
                    IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
                    if (!Desktop)
                    {
                        State->Status = LOCTEXT("NoPreparePicker", "无法打开目录选择窗口。");
                        return FReply::Handled();
                    }
                    FString Folder = DefaultModelDirectory();
                    if (!Desktop->OpenDirectoryDialog(GetPickerParent(WeakTab),
                        LOCTEXT("PrepareTitle", "选择 Claire 模型目录").ToString(), Folder, Folder))
                    {
                        return FReply::Handled();
                    }
                    const FBusyScope Busy(State);
                    FString Message;
                    bool bEngineReady = false;
                    if (!PrepareClaireModel(Folder, Message, bEngineReady))
                    {
                        State->Status = FText::FromString(Message);
                        return FReply::Handled();
                    }
                    if (!bEngineReady)
                    {
                        State->Status = FText::FromString(Message);
                        return FReply::Handled();
                    }
                    ReloadModelNow(State);
                    return FReply::Handled();
                })
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
            [
                SNew(SButton).Text(LOCTEXT("Settings", "后端设置…"))
                .ToolTipText(LOCTEXT("SettingsTip", "修改后端程序、模型或 CUDA / TensorRT 目录后，已打开的面板会重新读取模型参数。"))
                .OnClicked_Lambda([]
                {
                    if (ISettingsModule* Settings = FModuleManager::LoadModulePtr<ISettingsModule>(TEXT("Settings")))
                    {
                        const UAILipSyncSettings* Defaults = GetDefault<UAILipSyncSettings>();
                        Settings->ShowViewer(Defaults->GetContainerName(), Defaults->GetCategoryName(), Defaults->GetSectionName());
                    }
                    return FReply::Handled();
                })
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
            [
                SNew(SButton).Text(LOCTEXT("Reset", "重置参数"))
                .IsEnabled_Lambda([State] { return State->bHasModel; })
                .OnClicked_Lambda([State]
                {
                    State->Parameters.ResetValues();
                    State->Status = FText::GetEmpty();
                    return FReply::Handled();
                })
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
            [
                SNew(SButton).Text(LOCTEXT("Generate", "生成并预览"))
                .ToolTipText(LOCTEXT("GenerateTip", "选择角色和音频后生成。关卡里放好角色和摄像机时，会打开 Sequencer。请在非游戏运行状态下使用。"))
                .IsEnabled_Lambda([State]
                {
                    return State->bHasModel && GEditor && !GEditor->PlayWorld &&
                        (State->Audio.IsValid() || !State->Wav.IsEmpty()) && State->Target.IsValid();
                })
                .OnClicked_Lambda([State]
                {
                    const FBusyScope Busy(State);
                    State->Status = LOCTEXT("Running", "正在使用本机 GPU 生成口型……");
                    FString Error;
                    FText Result;
                    if (GeneratePreview(*State, Result, Error))
                    {
                        State->Status = Result;
                    }
                    else
                    {
                        // Keep the panel compact; the full backend diagnostic remains in the editor log.
                        UE_LOG(LogAILipSyncPanel, Warning, TEXT("%s"), *Error);
                        State->Status = FText::Format(LOCTEXT("GenerateFailed", "生成失败：{0}"), FText::FromString(Error.Left(600)));
                    }
                    return FReply::Handled();
                })
            ]
            + SHorizontalBox::Slot().FillWidth(1.f)
            [
                SNew(SSpacer)
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).HAlign(HAlign_Right)
            [
                SNew(SButton).Text(LOCTEXT("QaPreview", "打开质检预览…"))
                .ToolTipText(LOCTEXT("QaPreviewTip", "用当前角色加载离线报告，在 Sequencer 里查看时间标记。不重新推理。"))
                .IsEnabled_Lambda([State] { return GEditor && !GEditor->PlayWorld && State->Target.IsValid(); })
                .OnClicked_Lambda([State, WeakTab]
                {
                    auto* Desktop = FDesktopPlatformModule::Get();
                    TArray<FString> Files;
                    if (Desktop && Desktop->OpenFileDialog(GetPickerParent(WeakTab),
                        LOCTEXT("QaTitle", "选择质检报告（review.qa.json）").ToString(), GetQaReportDirectory(*State),
                        TEXT(""), TEXT("Lip Sync QA (*.qa.json)|*.qa.json"), EFileDialogFlags::None, Files) && !Files.IsEmpty())
                    {
                        TStrongObjectPtr<UObject> TargetObject;
                        UAILipSyncRigMap* Map = nullptr;
                        TStrongObjectPtr<USkeletalMesh> Mesh;
                        FQaBundle Bundle;
                        FString Error;
                        const FBusyScope Busy(State);
                        if (!ResolveTarget(*State, TargetObject, Map, Mesh, Error) ||
                            !OpenQaPreview(Files[0], Map, *Mesh, Bundle, Error))
                        {
                            UE_LOG(LogAILipSyncPanel, Warning, TEXT("%s"), *Error);
                            State->Status = FText::Format(LOCTEXT("QaFailed", "质检预览失败：{0}"), FText::FromString(Error.Left(600)));
                        }
                        else
                        {
                            RememberQaReportDirectory(Files[0]);
                            State->Status = Bundle.bAligned ? FText::GetEmpty() :
                                LOCTEXT("QaUnassessed", "预览已打开，但台词未成功对齐；没有标记不代表口型通过。");
                        }
                    }
                    return FReply::Handled();
                })
            ]
        ]);
    const TWeakPtr<SVerticalBox> WeakModelControls = ModelControls;
    if (UAILipSyncSettings* SettingsObject = GetMutableDefault<UAILipSyncSettings>())
    {
        State->SettingsChangedHandle = SettingsObject->OnSettingChanged().AddLambda(
            [State, WeakTab, OutputFolderLabel](UObject*, FPropertyChangedEvent& Event)
            {
                if (Event.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UAILipSyncSettings, AnimationSequenceDirectory))
                {
                    OutputFolderLabel->SetText(FText::FromString(AnimationOutputLabel()));
                }
                if (!AffectsLoadedModel(Event))
                {
                    return;
                }
                const TSharedPtr<SDockTab> LiveTab = WeakTab.Pin();
                if (!LiveTab)
                {
                    return;
                }
                if (!LiveTab->IsForeground())
                {
                    State->bReloadRequested = true;
                    State->bHasModel = false;
                    State->Status = LOCTEXT("SettingsPending", "后端设置已更新，切回本面板时会读取模型参数。");
                    if (const TSharedPtr<SVerticalBox> Controls = State->ModelControls.Pin())
                    {
                        Controls->ClearChildren();
                    }
                    return;
                }
                if (State->bRunning)
                {
                    State->bReloadRequested = true;
                    return;
                }
                ReloadModelNow(State);
            });
        Tab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateLambda([State](TSharedRef<SDockTab>)
        {
            if (UAILipSyncSettings* Settings = GetMutableDefault<UAILipSyncSettings>())
            {
                Settings->OnSettingChanged().Remove(State->SettingsChangedHandle);
            }
        }));
    }
    Tab->SetOnTabActivated(SDockTab::FOnTabActivatedCallback::CreateLambda(
        [State, WeakModelControls, OutputFolderLabel](TSharedRef<SDockTab> ActivatedTab, ETabActivationCause)
        {
            OutputFolderLabel->SetText(FText::FromString(AnimationOutputLabel()));
            if (State->bReloadRequested && !State->bRunning)
            {
                ReloadModelNow(State);
            }
            else if (!State->bReloadRequested)
            {
                QueueModelRead(ActivatedTab, State, WeakModelControls);
            }
        }));
    // A restored tab can be spawned before docking has selected its foreground tab.
    QueueModelRead(Tab, State, WeakModelControls);
    return Tab;
}
}

void RegisterInferencePanel()
{
    FGlobalTabmanager::Get()->RegisterNomadTabSpawner(InferenceTabId, FOnSpawnTab::CreateStatic(&SpawnInferenceTab))
        .SetDisplayName(LOCTEXT("Title", "AI 口型"))
        .SetMenuType(ETabSpawnerMenuType::Hidden); // The existing Window menu entry opens this tab.
}

void UnregisterInferencePanel()
{
    if (const TSharedPtr<SDockTab> Tab = InferenceTab.Pin())
    {
        Tab->RequestCloseTab();
    }
    FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(InferenceTabId);
    InferenceTab.Reset();
    PanelState.Reset();
}

void OpenInferencePanel(const FAssetData* InitialTarget)
{
    if (!FGlobalTabmanager::Get()->TryInvokeTab(InferenceTabId))
    {
        return;
    }
    if (const TSharedPtr<FPanelState> State = PanelState.Pin(); State && !State->bRunning && InitialTarget)
    {
        State->SetTarget(*InitialTarget);
    }
}
}

#undef LOCTEXT_NAMESPACE
