// Link the editor modules needed to generate and cook the mission initializer.
using UnrealBuildTool;

public class FSD : ModuleRules
{
    // Keep native code in the authoring tool.
    public FSD(ReadOnlyTargetRules target) : base(target)
    {
        PrivateDependencyModuleNames.AddRange(new[] {
            "Core", "CoreUObject", "Engine", "UnrealEd", "BlueprintGraph", "KismetCompiler", "AssetRegistry"
        });
    }
}
