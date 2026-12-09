#include "AILipSyncInferencePanel.h"

#include "AILipSyncAudio.h"
#include "AILipSyncBackend.h"
#include "AILipSyncBake.h"
#include "AILipSyncDemo.h"
#include "AILipSyncQa.h"
#include "AILipSyncSettings.h"
#include "Animation/AnimSequence.h"
#include "DesktopPlatformModule.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "IDesktopPlatform.h"
#include "ISettingsModule.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Modules/ModuleManager.h"
#include "PropertyCustomizationHelpers.h"
#include "Sound/SoundWave.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/MetaData.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AILipSyncInferencePanel"

namespace AILipSync
{
namespace
{
TWeakPtr<SWindow> InferenceWindow;
DEFINE_LOG_CATEGORY_STATIC(LogAILipSyncPanel, Log, All);

struct FPanelState
{
    FInferenceParameters Parameters;
    FAssetData Target;
    FAssetData Audio;
    FString Wav;
    FText Status;
    bool bRunning = false;
    bool bHasModel = false;
    bool bUseDemo = false;

    FString TargetPath(const UClass* Class) const
    {
        return Target.GetClass() == Class ? Target.GetSoftObjectPath().ToString() : FString();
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

bool GeneratePreview(const FPanelState& State, FText& Status, FString& Error)
{
    const FAssetData Target = State.Target;
    TStrongObjectPtr<UObject> TargetObject(State.bUseDemo ? nullptr : Target.GetAsset());
    UAILipSyncRigMap* Map = Cast<UAILipSyncRigMap>(TargetObject.Get());
    TStrongObjectPtr<USkeletalMesh> Mesh(Map ? Map->TargetMesh.LoadSynchronous() : Cast<USkeletalMesh>(TargetObject.Get()));
    if (!State.bUseDemo)
    {
        if (!Mesh)
        {
            Error = LOCTEXT("MissingTargetMesh", "请选择骨骼网格体，或在映射资产里设置目标网格体。").ToString();
            return false;
        }
        if (!ValidateRig(*Mesh, Map, Error))
        {
            return false;
        }
    }

    const FAssetData Audio = State.Audio;
    TStrongObjectPtr<USoundWave> Sound(Audio.IsValid() ? Cast<USoundWave>(Audio.GetAsset()) : nullptr);
    FString Wav = State.Wav;
    if (Audio.IsValid() && (!Sound || !WriteInferenceWav(*Sound, Wav, Error)))
    {
        if (!Sound) { Error = LOCTEXT("MissingSound", "无法加载所选音频资产。").ToString(); }
        return false;
    }
    ON_SCOPE_EXIT
    {
        if (Sound)
        {
            IFileManager::Get().Delete(*Wav, false, false, true);
        }
    };
    if (State.bUseDemo)
    {
        Status = LOCTEXT("DemoFinished", "生成结果已保存，已在 Sequencer 中打开音画同步预览。");
        return GenerateAndOpenDemoPreview(Wav, &State.Parameters, Error, Sound.Get());
    }

    const FMD5Hash Hash = FMD5Hash::HashFile(*Wav);
    if (!Hash.IsValid())
    {
        Error = LOCTEXT("UnreadableWav", "无法读取所选 WAV。").ToString();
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
    UAnimSequence* Sequence = BakeAsset(*Mesh, Map, Clip, Sound ? Sound->GetName() : Wav, Error);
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
    Status = bOpened ?
        LOCTEXT("AssetFinished", "已打开动画预览。请保存动画及有改动的骨架资产。") :
        LOCTEXT("AssetCreated", "动画已生成。可在内容浏览器中打开预览，确认后请保存。");
    return true;
}

TSharedRef<SWidget> MakeTargetPicker(const TSharedRef<FPanelState>& State, UClass* Class, FText Label)
{
    return SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(0.24f).VAlign(VAlign_Center)
        [SNew(STextBlock).Text(Label)]
        + SHorizontalBox::Slot().FillWidth(0.76f)
        [
            SNew(SObjectPropertyEntryBox).AllowedClass(Class).AllowClear(true)
            .ObjectPath_Lambda([State, Class] { return State->TargetPath(Class); })
            .OnObjectChanged_Lambda([State, Class](const FAssetData& Asset)
            {
                if (Asset.IsValid() || State->Target.GetClass() == Class)
                {
                    State->Target = Asset;
                    State->ClearResult();
                }
            })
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
}

void OpenInferencePanel(const FAssetData* InitialTarget, bool bUseDemo)
{
    if (const TSharedPtr<SWindow> Existing = InferenceWindow.Pin())
    {
        if (const TSharedPtr<FPanelState> State = PanelState.Pin(); State && !State->bRunning)
        {
            if (InitialTarget)
            {
                State->Target = *InitialTarget;
                State->bUseDemo = false;
                State->ClearResult();
            }
            else if (bUseDemo)
            {
                State->bUseDemo = true;
                State->ClearResult();
            }
        }
        Existing->BringToFront();
        return;
    }

    const TSharedRef<FPanelState> State = MakeShared<FPanelState>();
    PanelState = State;
    State->bUseDemo = bUseDemo;
    if (InitialTarget)
    {
        State->Target = *InitialTarget;
    }
    FString Error;
    State->bHasModel = DescribeBackend(State->Parameters, Error);
    if (!State->bHasModel)
    {
        State->Status = FText::Format(LOCTEXT("DescribeFailed", "无法读取模型参数。请检查后端设置，或通过 OpenDemo.cmd 启动编辑器。\n{0}"),
            FText::FromString(Error.Left(600)));
    }
    const TSharedRef<SWindow> Window = SNew(SWindow)
        .Title(LOCTEXT("Title", "AI 口型 — 生成并预览"))
        .ClientSize(FVector2D(660, 685))
        .SupportsMaximize(false).SupportsMinimize(false);
    InferenceWindow = Window;
    const TWeakPtr<SWindow> WeakWindow = Window;
    const auto CanEdit = [State] { return !State->bRunning; };
    Window->SetContent(
        SNew(SVerticalBox).IsEnabled_Lambda(CanEdit)
        + SVerticalBox::Slot().AutoHeight().Padding(14, 12, 14, 2)
        [
            SNew(SCheckBox)
            .Visibility_Lambda([State] { return State->bUseDemo || CanPlayDemoSample() ? EVisibility::Visible : EVisibility::Collapsed; })
            .IsEnabled_Lambda([] { return CanPlayDemoSample(); })
            .ToolTipText(LOCTEXT("DemoTargetTip", "自动使用演示关卡中的 MetaHuman 和它的面部映射。勾选后只需选择音频。"))
            .IsChecked_Lambda([State] { return State->bUseDemo ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
            .OnCheckStateChanged_Lambda([State](ECheckBoxState Value)
            {
                State->bUseDemo = Value == ECheckBoxState::Checked;
                State->ClearResult();
            })
            [SNew(STextBlock).Text(LOCTEXT("DemoTarget", "使用当前 MetaHuman 演示角色（在 Sequencer 中同步预览音画）"))]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 4)
        [
            SNew(SVerticalBox)
            .Visibility_Lambda([State] { return State->bUseDemo ? EVisibility::Collapsed : EVisibility::Visible; })
            + SVerticalBox::Slot().AutoHeight().Padding(0, 2)
            [MakeTargetPicker(State, USkeletalMesh::StaticClass(), LOCTEXT("TargetMesh", "骨骼网格体"))]
            + SVerticalBox::Slot().AutoHeight().Padding(0, 2)
            [MakeTargetPicker(State, UAILipSyncRigMap::StaticClass(), LOCTEXT("TargetMap", "或面部映射资产"))]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 4)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(0.24f).VAlign(VAlign_Center)
            [SNew(STextBlock).Text(LOCTEXT("AudioAsset", "音频资产"))]
            + SHorizontalBox::Slot().FillWidth(0.76f)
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
                    LOCTEXT("SelectAudio", "或选择本地 WAV 文件（16 kHz、单声道 PCM16）") : FText::FromString(State->Wav); })
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
            [
                SNew(SButton).Text(LOCTEXT("Browse", "浏览 WAV…"))
                .OnClicked_Lambda([State, WeakWindow]
                {
                    TArray<FString> Files;
                    if (IDesktopPlatform* Desktop = FDesktopPlatformModule::Get())
                    {
                        const FString InitialDir = State->Wav.IsEmpty() ? FPaths::ProjectDir() : FPaths::GetPath(State->Wav);
                        if (Desktop->OpenFileDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(WeakWindow.Pin()),
                            LOCTEXT("PickWavTitle", "选择 16 kHz 单声道 PCM16 WAV").ToString(),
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
        + SVerticalBox::Slot().FillHeight(1).Padding(14, 2)
        [
            SNew(SScrollBox)
            + SScrollBox::Slot().Padding(0, 4)
            [
                SNew(STextBlock).Text(FText::Format(LOCTEXT("Emotions", "模型：{0}  |  情绪权重（0–1，可混合，应用于整段音频）"),
                    FText::FromString(State->Parameters.ModelId)))
            ]
            + SScrollBox::Slot()[MakeControls(State, false)]
            + SScrollBox::Slot().Padding(0, 8)
            [
                SNew(SExpandableArea).InitiallyCollapsed(true)
                .HeaderContent()[SNew(STextBlock).Text(LOCTEXT("Advanced", "高级面部参数"))]
                .BodyContent()[MakeControls(State, true)]
            ]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 4)
        [
            SNew(SButton).Text(LOCTEXT("QaPreview", "打开质检预览…"))
            .ToolTipText(LOCTEXT("QaPreviewTip", "打开离线报告，在当前 Taro 演示关卡查看标记。不需要重新推理。"))
            .IsEnabled_Lambda([] { return GEditor && CanPlayDemoSample(); })
            .OnClicked_Lambda([State, WeakWindow]
            {
                auto* Desktop = FDesktopPlatformModule::Get();
                TArray<FString> Files;
                if (Desktop && Desktop->OpenFileDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(WeakWindow.Pin()),
                    LOCTEXT("QaTitle", "选择 review.qa.json").ToString(), FPaths::ProjectSavedDir() / TEXT("AILipSync/QA"),
                    TEXT(""), TEXT("Lip Sync QA (*.qa.json)|*.qa.json"), EFileDialogFlags::None, Files) && !Files.IsEmpty())
                {
                    FQaBundle Bundle;
                    FString Error;
                    TGuardValue<bool> Running(State->bRunning, true);
                    if (OpenQaDemoPreview(Files[0], Bundle, Error))
                    {
                        State->Status = Bundle.bAligned ?
                            FText::Format(LOCTEXT("QaDone", "疑似漏闭唇：{0} 处，无法判定：{1} 处。请在 Sequencer 复核。\n台词：{2}"),
                                FText::AsNumber(Bundle.Issues.Num()), FText::AsNumber(Bundle.Unassessed), FText::FromString(Bundle.Transcript)) :
                            LOCTEXT("QaUnassessed", "预览已打开，但台词未成功对齐；没有标记不代表口型通过。");
                    }
                    else
                    {
                        UE_LOG(LogAILipSyncPanel, Warning, TEXT("%s"), *Error);
                        State->Status = FText::Format(LOCTEXT("QaFailed", "质检预览失败：{0}"), FText::FromString(Error.Left(600)));
                    }
                }
                return FReply::Handled();
            })
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 4)
        [
            SNew(STextBlock).AutoWrapText(true).Text_Lambda([State] { return State->Status; })
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(14, 8)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SButton).Text(LOCTEXT("Settings", "后端设置…"))
                .ToolTipText(LOCTEXT("SettingsTip", "更换后端程序或模型后，请关闭并重新打开本面板。"))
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
            + SHorizontalBox::Slot().FillWidth(1)
            + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 8, 0)
            [
                SNew(SButton).Text(LOCTEXT("Reset", "重置参数"))
                .IsEnabled(State->bHasModel)
                .OnClicked_Lambda([State]
                {
                    State->Parameters.ResetValues();
                    State->Status = FText::GetEmpty();
                    return FReply::Handled();
                })
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SButton).Text(LOCTEXT("Generate", "生成并预览"))
                .ToolTipText(LOCTEXT("GenerateTip", "选择有效的角色和音频后即可生成。请在非游戏运行状态下使用。"))
                .IsEnabled_Lambda([State]
                {
                    return State->bHasModel && GEditor && !GEditor->PlayWorld &&
                        (State->Audio.IsValid() || !State->Wav.IsEmpty()) &&
                        (State->bUseDemo ? CanPlayDemoSample() : State->Target.IsValid());
                })
                .OnClicked_Lambda([State]
                {
                    TGuardValue<bool> Running(State->bRunning, true);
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
        ]);
    FSlateApplication::Get().AddWindow(Window);
}

void CloseInferencePanel()
{
    if (const TSharedPtr<SWindow> Window = InferenceWindow.Pin())
    {
        Window->RequestDestroyWindow();
    }
    InferenceWindow.Reset();
    PanelState.Reset();
}
}

#undef LOCTEXT_NAMESPACE
