namespace MNRLauncher.Core;

// PkgInstaller.ExtractMod (the launcher's Mods page) refers to ModManager and ModInfo, which drag in the launcher's
// settings and accounts. The setup CLI never imports mods, so these inert stand-ins only let PkgInstaller compile.
public class ModInfo
{
    public string Name { get; set; } = "";
    public string Version { get; set; } = "";
    public string Description { get; set; } = "";
}

public static class ModManager
{
    public static string Unique(string path) => throw new NotSupportedException("Mod import is not part of the setup CLI.");
    public static string SafeName(string name) => throw new NotSupportedException("Mod import is not part of the setup CLI.");
}
