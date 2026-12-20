namespace MNRLauncher.Core;

/// <summary>
/// The game's text languages: the game has no language menu, it follows the PS3 system language, which the runtime
/// reports from <c>[game] language</c> in pc_settings.ini (host.c game_language_id). Only languages whose text the
/// installed game has (DATA/LOCALIZATION/&lt;NAME&gt;.XML on the disc or in the update) are offered: the US disc has
/// English, French and Spanish, the European discs more.
/// </summary>
public static class GameLanguages
{
    /// <summary>The setting values the runtime knows (lower case, the file name's), with their display names.</summary>
    public static readonly (string Value, string Name)[] Known =
    {
        ("french", "French"), ("spanish", "Spanish"), ("german", "German"), ("italian", "Italian"), ("dutch", "Dutch"),
        ("portuguese", "Portuguese"), ("russian", "Russian"), ("polish", "Polish"), ("swedish", "Swedish"),
        ("danish", "Danish"), ("norwegian", "Norwegian"), ("finnish", "Finnish"), ("japanese", "Japanese"),
        ("korean", "Korean"), ("chinese", "Chinese"),
    };

    /// <summary>The languages (besides English) with a text file in any of these LOCALIZATION folders, in <see cref="Known"/> order.</summary>
    public static List<(string Value, string Name)> Find(params string[] localizationDirs)
    {
        var have = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var d in localizationDirs)
            if (Directory.Exists(d))
                foreach (var f in Directory.EnumerateFiles(d))
                    if (Path.GetExtension(f).Equals(".xml", StringComparison.OrdinalIgnoreCase)) have.Add(Path.GetFileNameWithoutExtension(f));
        return Known.Where(k => have.Contains(k.Value)).ToList();
    }

    /// <summary>The installed game's languages besides English.</summary>
    public static List<(string Value, string Name)> Installed() =>
        Find(PathCase.Resolve(Path.Combine(Paths.GameData, "USRDIR", "DATA", "LOCALIZATION")),
             PathCase.Resolve(Path.Combine(Paths.InstalledUsrdir, "DATA", "LOCALIZATION")));
}
