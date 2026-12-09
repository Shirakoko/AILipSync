using UnrealBuildTool;

public class AILipSyncEditor : ModuleRules
{
    public AILipSyncEditor(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine" });
        PrivateDependencyModuleNames.AddRange(new[] {
            "AssetRegistry", "AssetTools", "AudioEditor", "AudioPlatformConfiguration", "ContentBrowser", "DesktopPlatform",
            "DeveloperSettings", "EngineSettings", "InputCore", "Json", "LevelEditor", "LevelSequence",
            "LevelSequenceEditor", "MovieScene", "MovieSceneTracks", "PropertyEditor", "Settings",
            "Slate", "SlateCore", "ToolMenus", "UnrealEd"
        });
    }
}
