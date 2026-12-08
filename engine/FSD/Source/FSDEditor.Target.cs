// Build the Blueprint authoring tool in the stock script namespace.
using UnrealBuildTool;

public class FSDEditorTarget : TargetRules
{
    // Compile only the editor target.
    public FSDEditorTarget(TargetInfo target) : base(target)
    {
        Type = TargetType.Editor;
        DefaultBuildSettings = BuildSettingsVersion.V2;
        ExtraModuleNames.Add("FSD");
    }
}
