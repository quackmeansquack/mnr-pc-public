namespace MNRLauncher.Core;

/// <summary>Which launcher this is. The public edition (dotnet build -p:Edition=Public, PUBLIC_EDITION) builds the
/// game from the player's own disc; the private one installs a prebuilt game from a private repository. Linux is
/// public-edition only for now (PORTING_LAUNCHER.md, open questions).</summary>
public static class Edition
{
#if PUBLIC_EDITION
    public const bool IsPublic = true;
    /// <summary>The per-user configuration folder's name (its own: the private launcher on the same PC keeps its
    /// repository, token and install folder).</summary>
    public const string ConfigDirName = "MNRLauncher Public";
#else
    public const bool IsPublic = false;
    public const string ConfigDirName = "MNRLauncher";
#endif
}
