#include "AILipSyncBackend.h"
#include "AILipSyncBake.h"
#include "AILipSyncDemo.h"
#include "AILipSyncInferencePanel.h"
#include "AILipSyncMenus.h"
#include "Animation/AnimSequence.h"
#include "ContentBrowserMenuContexts.h"
#include "Containers/Ticker.h"
#include "DesktopPlatformModule.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "IDesktopPlatform.h"
#include "HAL/IConsoleManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/MessageDialog.h"
#include "Modules/ModuleManager.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "UObject/StrongObjectPtr.h"

#define LOCTEXT_NAMESPACE "AILipSync"

namespace
{
void ProcessSelection(FAssetData Asset, bool bInfer)
{
    UAILipSyncRigMap* Map = Cast<UAILipSyncRigMap>(Asset.GetAsset());
    USkeletalMesh* Mesh = Map ? Map->TargetMesh.LoadSynchronous() : Cast<USkeletalMesh>(Asset.GetAsset());
    if (!Mesh)
    {
        FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("NoMesh", "Select a Skeletal Mesh, or set Target Mesh on the AI Lip Sync rig map."));
        return;
    }
    TStrongObjectPtr<USkeletalMesh> KeepMesh(Mesh);
    TStrongObjectPtr<UAILipSyncRigMap> KeepMap(Map);

    FString Error;
    if (!AILipSync::ValidateRig(*Mesh, Map, Error))
    {
        FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
        return;
    }

    IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
    if (!Desktop)
    {
        FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("NoFilePicker", "The desktop file picker is unavailable."));
        return;
    }
    TArray<FString> Files;
    if (!Desktop->OpenFileDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
        bInfer ? TEXT("Select audio for AI Lip Sync") : TEXT("Select ARKit 52 curves"),
        FPaths::ProjectDir(), TEXT(""), bInfer ? TEXT("WAV audio (*.wav)|*.wav") : TEXT("ARKit 52 JSON (*.json)|*.json"),
        EFileDialogFlags::None, Files) || Files.IsEmpty())
    {
        return;
    }

    AILipSync::FClip Clip;
    const bool bLoaded = bInfer ? AILipSync::RunBackend(Files[0], Clip, Error) : AILipSync::LoadClip(Files[0], Clip, Error);
    if (bLoaded)
    {
        if (UAnimSequence* Sequence = AILipSync::BakeAsset(*Mesh, Map, Clip, Files[0], Error))
        {
            TArray<UObject*> Assets{Sequence};
            GEditor->SyncBrowserToObjects(Assets);
            return;
        }
    }
    FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
}
}

void AILipSync::PopulateAssetMenu(UToolMenu* Menu)
{
    const UContentBrowserAssetContextMenuContext* Context =
        UContentBrowserAssetContextMenuContext::FindContextWithAssets(*Menu);
    if (!Context || Context->SelectedAssets.Num() != 1)
    {
        return;
    }
    const FAssetData Asset = Context->SelectedAssets[0];
    const UClass* Class = Asset.GetClass();
    if (!Class)
    {
        return;
    }
    if (Class->IsChildOf(UBlueprint::StaticClass()))
    {
        FToolMenuSection& Section = Menu->FindOrAddSection(TEXT("AILipSync"), LOCTEXT("Section", "AI Lip Sync"));
        Section.AddMenuEntry(TEXT("AILipSyncSetupDemo"), LOCTEXT("SetupDemo", "Create MetaHuman Lip Sync Demo…"),
            LOCTEXT("SetupDemoTip", "Set up the demo with a migrated UE 5.5 MetaHuman character Blueprint."), FSlateIcon(),
            FUIAction(FExecuteAction::CreateLambda([Asset]()
            {
                if (auto* Blueprint = Cast<UBlueprint>(Asset.GetAsset()))
                {
                    AILipSync::CreateDemoFromBlueprint(*Blueprint);
                }
            })));
        return;
    }
    if (!Class->IsChildOf(USkeletalMesh::StaticClass()) && !Class->IsChildOf(UAILipSyncRigMap::StaticClass()))
    {
        return;
    }
    FToolMenuSection& Section = Menu->FindOrAddSection(TEXT("AILipSync"), LOCTEXT("Section", "AI Lip Sync"));
    Section.AddMenuEntry(TEXT("AILipSyncOpen"), LOCTEXT("Open", "Open AI Lip Sync…"),
        LOCTEXT("OpenTip", "Open the generation panel with this character mesh or rig map selected."), FSlateIcon(),
        FUIAction(FExecuteAction::CreateLambda([Asset]() { AILipSync::OpenInferencePanel(&Asset); })));
    Section.AddMenuEntry(TEXT("AILipSyncGenerate"), LOCTEXT("Generate", "Quick Generate from WAV (Defaults)…"),
        LOCTEXT("GenerateTip", "Bake an Animation Sequence with the configured backend defaults, without opening the panel."), FSlateIcon(),
        FUIAction(FExecuteAction::CreateLambda([Asset]() { ProcessSelection(Asset, true); })));
    Section.AddMenuEntry(TEXT("AILipSyncImport"), LOCTEXT("Import", "Import ARKit 52 Curves…"),
        LOCTEXT("ImportTip", "Bake an existing ARKit 52 JSON clip into an Animation Sequence."), FSlateIcon(),
        FUIAction(FExecuteAction::CreateLambda([Asset]() { ProcessSelection(Asset, false); })));
}

class FAILipSyncEditorModule final : public IModuleInterface
{
public:
    virtual void StartupModule() override
    {
        UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FAILipSyncEditorModule::RegisterMenus));
        SetupCommand = IConsoleManager::Get().RegisterConsoleCommand(TEXT("AILipSync.SetupDemo"),
            TEXT("Create the demo from a migrated 5.5 MetaHuman Blueprint. Pass the Blueprint's object path."),
            FConsoleCommandWithArgsDelegate::CreateStatic(&FAILipSyncEditorModule::SetupDemoCommand));
        PreviewCommand = IConsoleManager::Get().RegisterConsoleCommand(TEXT("AILipSync.PreviewWav"),
            TEXT("Generate a preview in the open demo level. Pass the absolute path to a mono 16 kHz PCM16 WAV."),
            FConsoleCommandWithArgsDelegate::CreateStatic(&FAILipSyncEditorModule::PreviewWavCommand));
        MapOpened = FEditorDelegates::OnMapOpened.AddRaw(this, &FAILipSyncEditorModule::OnMapOpened);
        PreviewTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
        {
            AILipSync::RefreshDemoFaceForSequencer();
            return true;
        }));
    }

    virtual void ShutdownModule() override
    {
        AILipSync::CloseInferencePanel();
        UToolMenus::UnRegisterStartupCallback(this);
        UToolMenus::UnregisterOwner(this);
        FEditorDelegates::OnMapOpened.Remove(MapOpened);
        FTSTicker::GetCoreTicker().RemoveTicker(PreviewTicker);
        if (CameraTicker.IsValid())
        {
            FTSTicker::GetCoreTicker().RemoveTicker(CameraTicker);
        }
        if (SetupCommand)
        {
            IConsoleManager::Get().UnregisterConsoleObject(SetupCommand);
        }
        if (PreviewCommand)
        {
            IConsoleManager::Get().UnregisterConsoleObject(PreviewCommand);
        }
    }

private:
    IConsoleObject* SetupCommand = nullptr;
    IConsoleObject* PreviewCommand = nullptr;
    FDelegateHandle MapOpened;
    FTSTicker::FDelegateHandle CameraTicker;
    FTSTicker::FDelegateHandle PreviewTicker;

    void OnMapOpened(const FString&, bool)
    {
        if (CameraTicker.IsValid())
        {
            FTSTicker::GetCoreTicker().RemoveTicker(CameraTicker);
        }
        // The map notification can precede the level viewport's restoration of its view.
        CameraTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float)
        {
            CameraTicker.Reset();
            AILipSync::FocusDemoCamera();
            return false;
        }), 0.5f);
    }

    static void PreviewWavCommand(const TArray<FString>& Args)
    {
        if (Args.Num() != 1 || FPaths::IsRelative(Args[0]))
        {
            UE_LOG(LogTemp, Warning, TEXT("Usage: AILipSync.PreviewWav <absolute WAV path>"));
            return;
        }
        AILipSync::GenerateDemoPreviewFromWav(Args[0]);
    }

    static void SetupDemoCommand(const TArray<FString>& Args)
    {
        if (Args.Num() != 1)
        {
            UE_LOG(LogTemp, Warning, TEXT("Usage: AILipSync.SetupDemo /Game/MetaHumans/Name/BP_Name.BP_Name"));
            return;
        }
        auto* Blueprint = LoadObject<UBlueprint>(nullptr, *Args[0]);
        if (!Blueprint)
        {
            UE_LOG(LogTemp, Warning, TEXT("Could not load MetaHuman Blueprint: %s"), *Args[0]);
            return;
        }
        FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().SearchAllAssets(true);
        AILipSync::CreateDemoFromBlueprint(*Blueprint);
    }

    void RegisterMenus()
    {
        FToolMenuOwnerScoped OwnerScoped(this);
        UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(TEXT("ContentBrowser.AssetContextMenu"));
        Menu->AddDynamicSection(TEXT("AILipSyncDynamic"), FNewToolMenuDelegate::CreateStatic(&AILipSync::PopulateAssetMenu));
        UToolMenu* WindowMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Window"));
        WindowMenu->FindOrAddSection(TEXT("AILipSync"), LOCTEXT("Section", "AI Lip Sync"))
            .AddMenuEntry(TEXT("AILipSyncOpenPanel"), LOCTEXT("Panel", "AI Lip Sync"),
                LOCTEXT("PanelTip", "Select a character and audio, adjust emotion, then generate and preview lip sync."),
                FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([] { AILipSync::OpenInferencePanel(); })));
        UToolMenu* Toolbar = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.LevelEditorToolBar.User"));
        FToolMenuSection& Tools = Toolbar->FindOrAddSection(TEXT("AILipSyncDemo"), LOCTEXT("Section", "AI Lip Sync"));
        FToolMenuEntry Sample = FToolMenuEntry::InitToolBarButton(TEXT("AILipSyncPlaySample"),
            FUIAction(FExecuteAction::CreateStatic(&AILipSync::PlayDemoSample),
                FCanExecuteAction::CreateStatic(&AILipSync::CanPlayDemoSample)),
            LOCTEXT("PlaySample", "Play Lip Sync Sample"), LOCTEXT("PlaySampleTip", "Play the baked sample in the AI Lip Sync demo."),
            FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Play"));
        Sample.StyleNameOverride = "CalloutToolbar";
        Tools.AddEntry(Sample);
        FToolMenuEntry Generate = FToolMenuEntry::InitToolBarButton(TEXT("AILipSyncGeneratePreview"),
            FUIAction(FExecuteAction::CreateLambda([] { AILipSync::OpenInferencePanel(nullptr, true); }),
                FCanExecuteAction::CreateStatic(&AILipSync::CanPlayDemoSample)),
            LOCTEXT("GeneratePreview", "Generate & Preview"), LOCTEXT("GeneratePreviewTip", "Generate lip sync from a WAV and play it in this demo."),
            FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.OpenContentBrowser"));
        Generate.StyleNameOverride = "CalloutToolbar";
        Tools.AddEntry(Generate);
    }
};

IMPLEMENT_MODULE(FAILipSyncEditorModule, AILipSyncEditor)
#undef LOCTEXT_NAMESPACE
