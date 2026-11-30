// =====================================================================================================================
// TEMPORARY - DELETE THIS FILE (and the "TEMP: linked Core files" ItemGroup in MNRLauncher.Avalonia.csproj) WHEN
// 5.2c's MNRLauncher.Core/Core/ is merged.
//
// Work item 5.3a (app shell) needs Core types that 5.2c ports in parallel. These stubs have the WPF launcher's names and
// signatures (namespace MNRLauncher.Core), only as much of each type as the shell, TestModes and the placeholder pages
// use, so the shell compiles today and compiles unchanged against the real classes (5.2c keeps the public names).
// They do not do real work: Settings keeps its values in memory and in settings.json, Paths is a minimal layout,
// everything else throws NotSupportedException or returns "nothing there".
// If the real Core is referenced the same type names exist twice; the compiler then prefers the stub with a CS0436
// warning, which is the signal to delete this file.
// =====================================================================================================================
using System.Diagnostics;
using System.Text.Json;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Core;

public static class Paths
{
    public static string Root { get; } = Environment.GetEnvironmentVariable("MNR_ROOT") is { Length: > 0 } e
        ? Path.GetFullPath(e)
        : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Games", "MNR");
    public static string ReDir => Path.Combine(Root, "re");
    public static string GameExe => Path.Combine(ReDir, "recomp", Platform.Platform.Current.GameExeRelative.Replace('/', Path.DirectorySeparatorChar));
    public static string GameData => Path.Combine(Root, "extracted", "PS3_GAME");
    public static bool Installed => File.Exists(GameExe) && Directory.Exists(GameData);
    public static string Hdd0 => Path.Combine(Root, "hdd0");
    public static string InstalledUsrdir => Path.Combine(Hdd0, "game", "BCUS98167", "USRDIR");
    public static string ModsDir => Path.Combine(Root, "mods");
    public static string LogsDir => Path.Combine(Root, "logs");
    public static string LauncherData => Path.Combine(Root, "launcher", "data");
    public static string SettingsFile => Path.Combine(LauncherData, "settings.json");
    public static void EnsureFolders() { foreach (var d in new[] { ModsDir, LogsDir, LauncherData }) Directory.CreateDirectory(d); }
}

public class Settings
{
    public string Theme { get; set; } = Themes.Default;
    public string LatestRelease { get; set; } = "";
    public string LatestNotes { get; set; } = "";
    public int CompositeCacheReset { get; set; }
    public bool KeepConsole { get; set; } = true;
    public List<string> EnabledMods { get; set; } = new();
    public string RpcnHost { get; set; } = "np.rpcs3.net:31313";
    public string RpcnUser { get; set; } = "";
    public string RpcnPassword { get; set; } = "";
    public string RpcnToken { get; set; } = "";

    public static Settings Load()
    {
        try { if (File.Exists(Paths.SettingsFile)) return JsonSerializer.Deserialize<Settings>(File.ReadAllText(Paths.SettingsFile)) ?? new Settings(); }
        catch (Exception) { }
        return new Settings();
    }
    public void Save()
    {
        Directory.CreateDirectory(Paths.LauncherData);
        File.WriteAllText(Paths.SettingsFile, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
    }
}

public static class Accounts { public static void Migrate(Settings s) { } }

public static class CreationInstaller
{
    public static int FixSmallThumbnails() => 0;
    public static int FixCutNames() => 0;
    public static List<string> Check() => new() { "(stub)" };
}

public static class Updater
{
    public sealed class Account { public bool Ready => false; }
    public sealed class Manifest { public string Version { get; set; } = ""; public string Notes { get; set; } = ""; }
    public sealed class Pack { }
    public sealed record Plan(Manifest Manifest, List<Pack> Packs, bool LauncherUpdate);

    public static Account LoadAccount() => new();
    public static Task<Manifest> FetchManifest(Account a, CancellationToken ct = default) => throw new NotSupportedException("Updater stub");
    public static string? InstalledRelease(string root) => null;
    public static bool LauncherOutdated(Manifest m) => false;
    public static Plan Compare(string root, Manifest m, Action<string>? status = null) => new(m, new(), false);
    public static void CleanUpOldLauncher() { }
}

public static class GameSetup
{
    public delegate void Report(string text, double fraction);
    public static bool Complete => Paths.Installed;
    public static bool RuntimePresent => false;
    public static Task FetchRuntime(Report report, CancellationToken ct) => throw new NotSupportedException("GameSetup stub");
    public static Task InstallDisc(string source, Report report, CancellationToken ct) => throw new NotSupportedException("GameSetup stub");
    public static Task InstallUpdate(string pkg, Report report, CancellationToken ct) => throw new NotSupportedException("GameSetup stub");
    public static Task EnsureTools(Report report, CancellationToken ct) => throw new NotSupportedException("GameSetup stub");
    public static Task Build(Report report, Action<string> log, CancellationToken ct) => throw new NotSupportedException("GameSetup stub");
}


public static class GameRunner { public static Process Start(Settings s, IEnumerable<Mod> enabledMods) => throw new NotSupportedException("GameRunner stub"); }

public static class CreationSync { public static Task<List<string>> Prepare(Settings s, Action<string>? status = null) => Task.FromResult(new List<string>()); }
public static class CreationDownload { public static Task<string> Install(Settings s, int id, Action<string>? status = null) => throw new NotSupportedException("CreationDownload stub"); }

public static class BugReport
{
    public static string Make() => throw new NotSupportedException("BugReport stub");
    public static (string file, DateTime when)? LastCrash() => null;
}
public class Profile { }
public static class Profiles { public static Profile Active(Settings s) => new(); }
public static class SaveBackup { public static string? Make(Profile p, string reason) => null; }
public static class PcSettings
{
    public static List<string> Microphones() => new();
    public static (string state, string detail) VoiceCodec() => ("unknown", "(stub)");
}
