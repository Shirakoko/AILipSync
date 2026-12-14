#include "AILipSyncBackend.h"
#include "AILipSyncBake.h"
#include "AILipSyncInferencePanel.h"
#include "AILipSyncMenus.h"
#include "AILipSyncPreview.h"
#include "AILipSyncRigMapCustomization.h"
#include "Animation/AnimSequence.h"
#include "ContentBrowserMenuContexts.h"
#include "Containers/Ticker.h"
#include "DesktopPlatformModule.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "IDesktopPlatform.h"
#include "HAL/IConsoleManager.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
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
    FString OutputFolder;
    if (!AILipSync::ResolveAnimationOutputFolder(OutputFolder, Error))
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
        if (UAnimSequence* Sequence = AILipSync::BakeAsset(*Mesh, Map, Clip, Files[0], Error, OutputFolder))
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
    if (!Class || (!Class->IsChildOf(USkeletalMesh::StaticClass()) && !Class->IsChildOf(UAILipSyncRigMap::StaticClass())))
    {
        return;
    }
    FToolMenuSection& Section = Menu->FindOrAddSection(TEXT("AILipSync"), LOCTEXT("Section", "AI Lip Sync"));
    Section.AddMenuEntry(TEXT("AILipSyncOpen"), LOCTEXT("Open", "Open AI Lip Sync…"),
        LOCTEXT("OpenTip", "Open the generation panel with this character mesh or rig map selected."), FSlateIcon(),
        FUIAction(FExecuteAction::CreateLambda([Asset]() { AILipSync::OpenInferencePanel(&Asset); })));
    Section.AddMenuEntry(TEXT("AILipSyncGenerate"), LOCTEXT("Generate", "Quick Generate from WAV (Defaults)…"),
        LOCTEXT("GenerateTip", "Bake an Animation Sequence into the configured folder, using backend defaults, without opening the panel."), FSlateIcon(),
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
        AILipSync::RegisterInferencePanel();
        AILipSync::RegisterRigMapCustomization();
        UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FAILipSyncEditorModule::RegisterMenus));
        OpenPanelCommand = IConsoleManager::Get().RegisterConsoleCommand(TEXT("AILipSync.OpenPanel"),
            TEXT("Open the AI Lip Sync generation panel."),
            FConsoleCommandWithArgsDelegate::CreateStatic(&FAILipSyncEditorModule::OpenPanelCommandHandler));
        PreviewTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
        {
            AILipSync::RefreshPreviewFace();
            return true;
        }));
    }

    virtual void ShutdownModule() override
    {
        AILipSync::UnregisterRigMapCustomization();
        AILipSync::UnregisterInferencePanel();
        UToolMenus::UnRegisterStartupCallback(this);
        UToolMenus::UnregisterOwner(this);
        FTSTicker::GetCoreTicker().RemoveTicker(PreviewTicker);
        if (OpenPanelCommand)
        {
            IConsoleManager::Get().UnregisterConsoleObject(OpenPanelCommand);
        }
    }

private:
    IConsoleObject* OpenPanelCommand = nullptr;
    FTSTicker::FDelegateHandle PreviewTicker;

    static void OpenPanelCommandHandler(const TArray<FString>&)
    {
        AILipSync::OpenInferencePanel();
    }

    void RegisterMenus()
    {
        FToolMenuOwnerScoped OwnerScoped(this);
        UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(TEXT("ContentBrowser.AssetContextMenu"));
        Menu->AddDynamicSection(TEXT("AILipSyncDynamic"), FNewToolMenuDelegate::CreateStatic(&AILipSync::PopulateAssetMenu));
        UToolMenu* WindowMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Window"));
        WindowMenu->FindOrAddSection(TEXT("AILipSync"), LOCTEXT("Section", "AI Lip Sync"))
            .AddMenuEntry(TEXT("AILipSyncOpenPanel"), LOCTEXT("Panel", "AI Lip Sync"),
                LOCTEXT("PanelTip", "Choose a character and audio, then generate lip sync and preview it in Sequencer."),
                FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([] { AILipSync::OpenInferencePanel(); })));
        UToolMenu* Toolbar = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.LevelEditorToolBar.User"));
        FToolMenuSection& Tools = Toolbar->FindOrAddSection(TEXT("AILipSync"), LOCTEXT("Section", "AI Lip Sync"));
        FToolMenuEntry Open = FToolMenuEntry::InitToolBarButton(TEXT("AILipSyncOpenToolbar"),
            FUIAction(FExecuteAction::CreateLambda([] { AILipSync::OpenInferencePanel(); })),
            LOCTEXT("OpenToolbar", "AI Lip Sync"),
            LOCTEXT("OpenToolbarTip", "Open the lip sync toolkit."),
            FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.OpenContentBrowser"));
        Open.StyleNameOverride = "CalloutToolbar";
        Tools.AddEntry(Open);
    }
};

IMPLEMENT_MODULE(FAILipSyncEditorModule, AILipSyncEditor)
#undef LOCTEXT_NAMESPACE
