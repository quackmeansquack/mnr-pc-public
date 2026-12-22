using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

/// <summary>Centralised filesystem layout. All launcher paths flow through this class so the rest of the code
/// never concatenates strings with magic folder names.</summary>
/// <remarks>
/// <para>Discovery algorithm (FindRoot):</para>
/// <list type="bullet">
///   <item><description>1. Check MNR_ROOT environment variable (for portable/alternative installs).</description></item>
///   <item><description>2. Walk up from the launcher's own directory looking for re/recomp (compiled game) or
///   extracted/PS3_GAME (extracted ISO). This supports the embedded launcher sitting inside the game folder.</description></item>
///   <item><description>3. Read root.txt from the launcher's user config folder (%APPDATA%\MNRLauncher, ~/.config/MNRLauncher;
///   user-chosen install location for a standalone launcher).</description></item>
///   <item><description>4. Fall back to ~/Games/MNR (%UserProfile%\Games\MNR on Windows: a fresh standalone launcher in Downloads, etc.).</description></item>
/// </list>
/// </remarks>
public static class Paths
{
    public static string Root { get; } = FindRoot();

    static string FindRoot()
    {
        var env = Environment.GetEnvironmentVariable("MNR_ROOT");
        if (!string.IsNullOrEmpty(env) && Directory.Exists(env)) return Path.GetFullPath(env);
        return FindRoot(AppContext.BaseDirectory);
    }

    /// <summary>The install folder for a launcher in baseDir (steps 2 to 4 of the discovery).</summary>
    public static string FindRoot(string baseDir)
    {
        var dir = new DirectoryInfo(baseDir);
        while (dir != null)
        {
            if (Directory.Exists(Path.Combine(dir.FullName, "re", "recomp")) || PathCase.DirExists(Path.Combine(dir.FullName, "extracted", "PS3_GAME")))
                return Replaces(dir.FullName) ? ChosenRoot() ?? dir.FullName : dir.FullName;
            dir = dir.Parent;
        }
        var chosen = ChosenRoot();   // a standalone launcher: the folder picked for the install
        if (chosen != null) return chosen;
        // a fresh standalone launcher (e.g. in Downloads): a default install folder, changeable in Install & updates
        return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Games", "MNR");
    }

    /// <summary>The launcher's per-user configuration folder for this edition (root.txt, github.json, and on Linux secret.key).</summary>
    public static string ConfigDir => Plat.Current.UserConfigDir(Edition.ConfigDirName);

    /// <summary>Pointer file (root.txt in the launcher's user config folder: %APPDATA%\MNRLauncher or ~/.config/MNRLauncher) used when the launcher is portable/standalone and does
    /// not live inside the game folder. Set by SetupPage during installation.</summary>
    public static string RootPointerFile => Path.Combine(ConfigDir, "root.txt");

    /// <summary>Reads the user-chosen install folder from RootPointerFile. Returns null if the file is missing or empty.</summary>
    public static string? ChosenRoot()
    {
        try
        {
            if (!File.Exists(RootPointerFile)) return null;
            var p = File.ReadAllText(RootPointerFile).Trim();
            return p.Length > 0 ? Path.GetFullPath(p) : null;
        }
        catch (Exception) { return null; }
    }

    /// <summary>The game folder the player moved away from (root_from.txt beside root.txt). A launcher inside a game folder
    /// uses that folder; without this file it would keep doing so after the player picked another one.</summary>
    static string RootFromFile => Path.Combine(ConfigDir, "root_from.txt");
    static bool Replaces(string gameFolder)
    {
        try { return File.Exists(RootFromFile) && string.Equals(File.ReadAllText(RootFromFile).Trim(), Path.TrimEndingDirectorySeparator(gameFolder), Plat.Current.PathComparison); }
        catch (Exception) { return false; }
    }

    /// <summary>Writes the user-chosen install folder to RootPointerFile for future launcher sessions; from: the folder in use
    /// until now, which a launcher inside it then no longer picks by itself.</summary>
    public static void SetChosenRoot(string folder, string? from = null)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(RootPointerFile)!);
        File.WriteAllText(RootPointerFile, Path.GetFullPath(folder));
        if (from != null) File.WriteAllText(RootFromFile, Path.TrimEndingDirectorySeparator(Path.GetFullPath(from)));
    }

    /// <summary>Quick check: both the compiled executable and the extracted game data directory must exist.</summary>
    public static bool Installed => File.Exists(GameExe) && Directory.Exists(GameData);

    /// <summary>Root of the recompiled build tree (re/recomp contains the native build; re/bin_v111 contains EBOOT.elf).</summary>
    public static string ReDir => Path.Combine(Root, "re");

    /// <summary>The compiled game produced by the recompilation pipeline: re/recomp/out_v111/mnr.exe on Windows (llvm-mingw
    /// + Python), re/recomp/out_v111_linux/mnr on Linux (the downloaded build kit + the system's python3, build.py --target linux).</summary>
    public static string GameExe => Path.Combine(ReDir, "recomp", Plat.Current.GameExeRelative);

    /// <summary>CPU instruction set baseline the native build was compiled for. Read from march.txt beside the game.
    /// "haswell" = AVX2/FMA/BMI1/2/LZCNT/MOVBE (Intel 4th gen+ / AMD Ryzen+). Without the file a Windows build is an old
    /// Haswell-only one; a Linux build never was (build.py only ever made x86-64-v2 for it), so it counts as x86-64-v2.</summary>
    public static string GameExeMarch
    {
        get
        {
            var def = Plat.Current.Os == Platform.OsKind.Windows ? "haswell" : "x86-64-v2";
            try { var f = Path.Combine(Path.GetDirectoryName(GameExe)!, "march.txt"); return File.Exists(f) ? File.ReadAllText(f).Trim() : def; } catch (Exception) { return def; }
        }
    }

    /// <summary>Decrypted EBOOT.elf (1.11) extracted from the PS3 ISO, used as the boot parameter for the game.</summary>
    public static string Eboot => Path.Combine(ReDir, "bin_v111", "EBOOT.elf");

    /// <summary>Extracted PS3 game data directory (the ISO contents under extracted/PS3_GAME; on Linux the folder as it is
    /// spelled on disk, in case a disc dump kept it lower case).</summary>
    public static string GameData => PathCase.Resolve(Path.Combine(Root, "extracted", "PS3_GAME"));

    /// <summary>Virtual hdd0 partition (PS3 filesystem layout: hdd0/game/BCUS98167/USRDIR holds the native code assets).</summary>
    public static string Hdd0 => Path.Combine(Root, "hdd0");

    /// <summary>USRDIR of the installed game (BCUS98167) on hdd0 — contains the PS3 native binaries and data.</summary>
    public static string InstalledUsrdir => PathCase.Resolve(Path.Combine(Hdd0, "game", "BCUS98167", "USRDIR"));

    /// <summary>USRDIR of the user-created content partition (BCUS98167_UCC) — stores player creations and avatars.</summary>
    public static string CreationsDir => PathCase.Resolve(Path.Combine(Hdd0, "game", "BCUS98167_UCC", "USRDIR"));

    /// <summary>USRDIR/1/DATA of the creations partition: the folders LOCAL, UPLOAD and DOWNLOAD (each with CHARACTER, VEHICLE
    /// and TRACK) hold the creations the game loads. Spelled as on disk (the game may have made "Data/Local").</summary>
    public static string CreationsData => PathCase.Resolve(Path.Combine(CreationsDir, "1", "DATA"));

    /// <summary>Folder where user-placed mods live. Each subfolder is a mod package.</summary>
    public static string ModsDir => Path.Combine(Root, "mods");

    /// <summary>Directory for game logs (last_run.txt, etc.).</summary>
    public static string LogsDir => Path.Combine(Root, "logs");

    /// <summary>Pictures from the game: Photo Mode's photos (MODNATION.JPG ...) and F12 pictures (PNG).</summary>
    public static string PhotosDir => Path.Combine(Root, "photos");

    /// <summary>Launcher-specific data directory (settings, downloads, etc.).</summary>
    public static string LauncherData => Path.Combine(Root, "launcher", "data");

    /// <summary>JSON settings file path.</summary>
    public static string SettingsFile => Path.Combine(LauncherData, "settings.json");

    /// <summary>Directory for temporary downloads (ISO, PKG, patches, etc.).</summary>
    public static string DownloadsDir => Path.Combine(LauncherData, "downloads");

    /// <summary>Creates the launcher's working directories if they don't already exist.</summary>
    public static void EnsureFolders()
    {
        foreach (var d in new[] { ModsDir, LogsDir, LauncherData, DownloadsDir })
            Directory.CreateDirectory(d);
    }
}
