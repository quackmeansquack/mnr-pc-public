// Lines marked "PORT:" are where file names had to become case-sensitive for Linux (PORTING_LAUNCHER.md 1.1).
using System.IO.Compression;
using System.Text.Json;

namespace MNRLauncher.Core;

/// <summary>mod.json at the top of a mod.</summary>
public class ModInfo
{
    public string Name { get; set; } = "";
    public string Version { get; set; } = "1.0";
    public string Author { get; set; } = "";
    public string Description { get; set; } = "";
}

/// <summary>A mod is a folder in MNR\mods:
///   mod.json      name, version, author, description
///   files\        replacement game files, laid out like the game's USRDIR (files\DATA\WORLD\THEMEDEFS.XML ...)
///   patches.txt   optional data patches (same format as MNR\patches\patches_v111.txt)
///   preview.png   optional picture for the launcher
/// A .mnrmod file is the same thing zipped, for sharing.</summary>
public class Mod
{
    public string Folder { get; init; } = "";
    public string Id => Path.GetFileName(Folder);
    public ModInfo Info { get; init; } = new();
    public bool Enabled { get; set; }
    public int FileCount { get; init; }
    /// <summary>What makes this mod change how the game plays: a file (as "DATA/..."), or "patches.txt"; null when it only changes
    /// looks and sound. Worked out from the mod's contents, whatever its mod.json says.</summary>
    public string? GameplayReason => ModManager.GameplayReason(this);
    /// <summary>True when the mod changes how the game plays: it is left out while Play online is on.</summary>
    public bool ChangesGameplay => GameplayReason != null;
    /// <summary>The label shown for the mod.</summary>
    public string KindLabel => ChangesGameplay ? "Changes gameplay" : "Looks only";
    // PORT: mods are made on Windows too: "Patches.txt", "Files" and "Preview.PNG" are found as they are spelled (the game finds
    // files/ ignoring case itself; patches.txt is opened by the exact path MNR_MOD_PATCHES gives, hence the resolved spelling)
    public bool HasPatches => File.Exists(PatchFile);
    public string PatchFile => PathCase.Child(Folder, "patches.txt");
    public string FilesDir => PathCase.Child(Folder, "files");
    public string? Preview { get { var p = PathCase.Child(Folder, "preview.png"); return File.Exists(p) ? p : null; } }
    public string DisplayName => string.IsNullOrWhiteSpace(Info.Name) ? Id : Info.Name;
    /// <summary>
    /// Formatted summary string combining author, version, file count, and patch availability.
    /// Used in the launcher's mod list UI.
    /// </summary>
    public string Summary
    {
        get
        {
            var parts = new List<string>();
            if (!string.IsNullOrWhiteSpace(Info.Author)) parts.Add("by " + Info.Author);
            parts.Add("v" + Info.Version);
            parts.Add(FileCount == 1 ? "1 file" : $"{FileCount} files");
            if (HasPatches) parts.Add("patches");
            return string.Join("  ·  ", parts);
        }
    }
}

/// <summary>Scans the mods folder, resolves load order and conflicts, and builds the game's mod environment.</summary>
public static class ModManager
{
    /// <summary>
    /// Scans MNR\mods for mod folders, loading each mod.json and counting files.
    /// Returns mods sorted with enabled mods first (in load order), then disabled mods alphabetically.
    /// </summary>
    public static List<Mod> Scan(Settings settings)
    {
        Directory.CreateDirectory(Paths.ModsDir);
        var mods = new List<Mod>();
        foreach (var dir in Directory.GetDirectories(Paths.ModsDir)) mods.Add(Read(dir, settings.EnabledMods.Contains(Path.GetFileName(dir))));
        // enabled mods first, in load order; the rest by name
        return mods.OrderBy(m => m.Enabled ? settings.EnabledMods.IndexOf(m.Id) : int.MaxValue).ThenBy(m => m.DisplayName).ToList();
    }

    static Mod Read(string dir, bool enabled)
    {
        var info = new ModInfo();
        var json = PathCase.Child(dir, "mod.json");   // PORT
        try { if (File.Exists(json)) info = JsonSerializer.Deserialize<ModInfo>(File.ReadAllText(json), JsonOpts) ?? info; } catch (Exception) { }
        var files = PathCase.Child(dir, "files");   // PORT
        int count = Directory.Exists(files) ? Directory.EnumerateFiles(files, "*", SearchOption.AllDirectories).Count() : 0;
        return new Mod { Folder = dir, Info = info, FileCount = count, Enabled = enabled };
    }

    static readonly JsonSerializerOptions JsonOpts = new() { PropertyNameCaseInsensitive = true, WriteIndented = true };

    /// <summary>
    /// Unpacks a .mnrmod zip archive into MNR\mods, stripping any common top-level folder.
    /// Prevents path traversal (../) escapes. Returns the new mod's folder path.
    /// </summary>
    public static string Import(string archive)
    {
        var name = SafeName(Path.GetFileNameWithoutExtension(archive));
        var dest = Unique(Path.Combine(Paths.ModsDir, name));
        using var zip = ZipFile.OpenRead(archive);
        // archives made by hand often wrap everything in one top folder: strip it
        string prefix = "";
        var tops = zip.Entries.Select(e => e.FullName.Replace('\\', '/').Split('/')[0]).Distinct().ToList();
        if (tops.Count == 1 && zip.Entries.All(e => e.FullName.Replace('\\', '/').Contains('/'))) prefix = tops[0] + "/";
        foreach (var e in zip.Entries)
        {
            var rel = e.FullName.Replace('\\', '/');
            if (prefix.Length > 0) rel = rel.Substring(prefix.Length);
            if (rel.Length == 0 || rel.EndsWith("/")) continue;
            var target = Path.GetFullPath(Path.Combine(dest, rel));
            if (!PathCase.IsInside(target, dest)) continue;   // no ../ escapes (PORT: the file system's own comparison)
            target = PathCase.Resolve(target);   // PORT: "Files/a" and "files/b" in one archive are one folder, as to the game
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            e.ExtractToFile(target, true);
        }
        return dest;
    }

    /// <summary>Zips a mod folder into a .mnrmod file for sharing.</summary>
    public static void Export(Mod mod, string archive)
    {
        if (File.Exists(archive)) File.Delete(archive);
        ZipFile.CreateFromDirectory(mod.Folder, archive, CompressionLevel.Optimal, false);
    }

    /// <summary>
    /// Creates an empty mod skeleton with mod.json, patches.txt template, and files\ directory.
    /// Intended for mod makers as a starting point.
    /// </summary>
    public static string CreateEmpty(string name, string author)
    {
        var dest = Unique(Path.Combine(Paths.ModsDir, SafeName(name)));
        Directory.CreateDirectory(Path.Combine(dest, "files"));
        File.WriteAllText(Path.Combine(dest, "mod.json"), JsonSerializer.Serialize(new ModInfo { Name = name, Author = author, Description = "" }, JsonOpts));
        File.WriteAllText(Path.Combine(dest, "patches.txt"),
            "# Data patches, one per line: <byte|be16|be32|bef32> <hex address> <value>\n# (addresses in the 1.11 EBOOT's data, as in MNR/patches/patches_v111.txt)\n");   // PORT: display text
        return dest;
    }

    // Looks and sound: pictures, menus and HUD, the game's texts, movies and their subtitles, sound banks, shaders, texture packs. Everything not known to be harmless
    // (tuning, physics, scripts, models, world files, tracks, file types nobody has looked at) counts as gameplay.
    static readonly HashSet<string> LooksOnly = new(StringComparer.OrdinalIgnoreCase) { ".PNG", ".GFX", ".BIK", ".BNK", ".PCK", ".CGV", ".CGF" };

    static bool OnlyLooks(string rel)
    {
        var p = rel.Replace('\\', '/').ToUpperInvariant();
        if (LooksOnly.Contains(Path.GetExtension(p))) return true;
        if (p.StartsWith("DATA/VEHICLES/KART/TEXTURES/") || p.StartsWith("DATA/LOCALIZATION/") || p.StartsWith("DATA/MOVIES/")) return true;
        // a pack's pictures, and the index beside it that says where each one is
        if (!Path.GetFileName(p).Contains("TEXTUREPACK") || Path.GetExtension(p) is not (".BIN" or ".IDX" or ".PCIDX")) return false;
        // these two hold the pictures the game shapes a track's ground with (TERRAINBLEND, NOISEMAP)
        return Path.GetDirectoryName(p)!.Replace('\\', '/') is not ("DATA/GLOBAL" or "DATA/GLOBAL-KART");
    }

    /// <summary>The first thing in the mod that changes how the game plays, or null (see Mod.GameplayReason).</summary>
    public static string? GameplayReason(Mod m)
    {
        try
        {
            // a patch line is "<type> <address> <value>"; New mod's patches.txt has only comments
            if (m.HasPatches && File.ReadLines(m.PatchFile).Any(l => l.Split('#')[0].Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).Length >= 3)) return "patches.txt";
            if (!Directory.Exists(m.FilesDir)) return null;
            return Directory.EnumerateFiles(m.FilesDir, "*", PathCase.Any(true)).Select(f => Path.GetRelativePath(m.FilesDir, f).Replace('\\', '/')).FirstOrDefault(f => !OnlyLooks(f));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return "files that can't be read"; }
    }

    /// <summary>The enabled mods the game gets: with Play online on, those that change gameplay are left out (they would be unfair
    /// in online races and on the Hot Lap boards). They stay enabled, for playing offline.</summary>
    public static List<Mod> ForPlay(Settings s, IEnumerable<Mod> enabledInOrder) => enabledInOrder.Where(m => !s.OnlineEnabled || !m.ChangesGameplay).ToList();

    /// <summary>The enabled mods ForPlay leaves out.</summary>
    public static List<Mod> LeftOut(Settings s, IEnumerable<Mod> enabledInOrder) => enabledInOrder.Where(m => s.OnlineEnabled && m.ChangesGameplay).ToList();

    /// <summary>
    /// Returns the MNR_MODS and MNR_MOD_PATCHES environment variables needed by the game to load enabled mods.
    /// Mods are semicolon-separated paths; patches are semicolon-separated patch file paths.
    /// </summary>
    public static (string mods, string patches) Environment(IEnumerable<Mod> enabledInOrder)
    {
        var list = enabledInOrder.ToList();
        return (string.Join(";", list.Select(m => m.Folder)), string.Join(";", list.Where(m => m.HasPatches).Select(m => m.PatchFile)));
    }

    /// <summary>
    /// Detects file conflicts: paths replaced by more than one enabled mod. Reports the first mod (in load order)
    /// that wins for each conflicting path.
    /// </summary>
    public static List<string> Conflicts(IEnumerable<Mod> enabledInOrder)
    {
        var seen = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var conflicts = new List<string>();
        foreach (var m in enabledInOrder)
        {
            if (!Directory.Exists(m.FilesDir)) continue;
            foreach (var f in Directory.EnumerateFiles(m.FilesDir, "*", SearchOption.AllDirectories))
            {
                var rel = Path.GetRelativePath(m.FilesDir, f);
                if (seen.TryGetValue(rel, out var first)) conflicts.Add($"{rel}: {first} wins over {m.DisplayName}");
                else seen[rel] = m.DisplayName;
            }
        }
        return conflicts;
    }

    /// <summary>For each mod, the others that replace a file it replaces too.
    /// The mod higher in the load order wins; pass the enabled mods in that order.</summary>
    public static Dictionary<string, List<(Mod other, bool wins, int files)>> Overlaps(IReadOnlyList<Mod> enabledInOrder)
    {
        var files = enabledInOrder.Select(m => PathCase.Files(m.FilesDir, "*", true).Select(f => Path.GetRelativePath(m.FilesDir, f)).ToHashSet(StringComparer.OrdinalIgnoreCase)).ToList();
        var all = new Dictionary<string, List<(Mod, bool, int)>>();
        for (int i = 0; i < files.Count; i++)
            for (int j = i + 1; j < files.Count; j++)
            {
                int n = files[i].Count(files[j].Contains);
                if (n == 0) continue;
                foreach (var (a, b, wins) in new[] { (i, j, true), (j, i, false) })
                {
                    if (!all.TryGetValue(enabledInOrder[a].Id, out var l)) all[enabledInOrder[a].Id] = l = new();
                    l.Add((enabledInOrder[b], wins, n));
                }
            }
        return all;
    }

    static string BinDir => Path.Combine(Paths.LauncherData, "mods_deleted");

    /// <summary>Moves a mod to Recently deleted (a folder of its own in launcher/data/mods_deleted) and takes it off the load order.</summary>
    public static void Delete(Mod m, Settings s)
    {
        Directory.CreateDirectory(BinDir);
        MoveDir(m.Folder, Unique(Path.Combine(BinDir, DateTime.Now.ToString("yyyyMMdd-HHmmss-fff", System.Globalization.CultureInfo.InvariantCulture) + " " + m.Id)));
        s.EnabledMods.Remove(m.Id);
    }

    /// <summary>The mods in Recently deleted, the latest first.</summary>
    public static List<Mod> Deleted() =>
        Directory.Exists(BinDir) ? Directory.GetDirectories(BinDir).OrderByDescending(d => d, StringComparer.Ordinal).Select(d => Read(d, false)).ToList() : new();
    /// <summary>When a mod in Recently deleted went there.</summary>
    public static DateTime DeletedOn(Mod m) =>
        DateTime.TryParseExact(m.Id.Split(' ')[0], "yyyyMMdd-HHmmss-fff", System.Globalization.CultureInfo.InvariantCulture, System.Globalization.DateTimeStyles.None, out var t) ? t : Directory.GetCreationTime(m.Folder);

    /// <summary>Puts a deleted mod back (turned off); returns its folder.</summary>
    public static string Restore(Mod m)
    {
        var name = m.Id; var sp = name.IndexOf(' '); if (sp > 0 && sp + 1 < name.Length) name = name[(sp + 1)..];
        Directory.CreateDirectory(Paths.ModsDir);
        var to = Unique(Path.Combine(Paths.ModsDir, name));
        MoveDir(m.Folder, to);
        return to;
    }
    public static void DeleteForGood(Mod m)
    {
        if (!PathCase.IsInside(m.Folder, BinDir)) throw new InvalidOperationException("Only a mod in Recently deleted can be deleted for good.");
        Directory.Delete(m.Folder, true);
    }

    /// <summary>Directory.Move, also to another drive (the mods folder can be a link to one).</summary>
    static void MoveDir(string from, string to)
    {
        try { Directory.Move(from, to); return; }
        catch (IOException) when (Directory.Exists(from) && !Directory.Exists(to)) { }
        try
        {
            foreach (var d in Directory.GetDirectories(from, "*", SearchOption.AllDirectories).Prepend(from)) Directory.CreateDirectory(Path.Combine(to, Path.GetRelativePath(from, d)));
            foreach (var f in Directory.GetFiles(from, "*", SearchOption.AllDirectories)) File.Copy(f, Path.Combine(to, Path.GetRelativePath(from, f)));
        }
        catch (Exception) { try { Directory.Delete(to, true); } catch (Exception) { } throw; }   // (what was there stays as it was)
        Directory.Delete(from, true);
    }

    /// <summary>Sanitises a string for use as a folder name, replacing invalid characters with underscores.</summary>
    public static string SafeName(string s)
    {
        foreach (var c in PathCase.InvalidFileNameChars) s = s.Replace(c, '_');   // PORT: Windows' set on every OS, so a folder made here can be used on the other
        s = s.Trim();
        return s.Length == 0 ? "mod" : s;
    }

    /// <summary>Appends (2), (3), etc. to a path until an unused directory name is found.</summary>
    public static string Unique(string path)
    {
        if (!Directory.Exists(path) && !File.Exists(path)) return path;
        for (int i = 2; ; i++) { var p = $"{path} ({i})"; if (!Directory.Exists(p) && !File.Exists(p)) return p; }
    }
}
