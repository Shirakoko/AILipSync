using UnrealBuildTool;

public class AILipSyncEditor : ModuleRules
{
    public AILipSyncEditor(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine" });
        PrivateDependencyModuleNames.AddRange(new[] {
            "AssetRegistry", "AssetTools", "AudioEditor", "AudioPlatformConfiguration", "ContentBrowser", "DesktopPlatform",
            "DeveloperSettings", "InputCore", "Json", "LevelEditor", "LevelSequence", "Projects",
            "LevelSequenceEditor", "MovieScene", "MovieSceneTracks", "PropertyEditor", "Settings",
            "Slate", "SlateCore", "ToolMenus", "ToolWidgets", "UnrealEd"
        });
    }
}
