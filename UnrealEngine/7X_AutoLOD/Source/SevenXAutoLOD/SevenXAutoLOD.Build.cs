using UnrealBuildTool;
public class SevenXAutoLOD : ModuleRules
{
    public SevenXAutoLOD(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PrivateDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine", "UnrealEd",
            "AssetRegistry", "AssetTools", "MeshDescription", "StaticMeshDescription",
            "MeshUtilitiesCommon", "MeshReductionInterface", "ToolMenus", "Slate", "SlateCore",
            "InputCore", "ContentBrowser", "LevelEditor" });
    }
}
