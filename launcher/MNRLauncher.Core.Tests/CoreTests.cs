using System.IO.Compression;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;
using SkiaSharp;

// Tests of the ported Core files (work item 5.2c): Paths, Settings, PcSettings, ControlMap, GameRunner, GameSetup,
// BugReport, CreationInstaller, CreationStore, the case-sensitivity audit (PathCase, ModManager, CreationSync,
// CreationDownload) and the interim Updater. They run against a throw-away MNR folder (MNR_ROOT, set by Program.cs
// before anything touches Paths) and a throw-away config folder, never the player's.

/// <summary>The real platform with a few members changed, for testing per-platform behaviour on whatever OS runs the tests.</summary>
sealed class TestPlatform(IPlatform inner, string configRoot) : IPlatform
{
    public OsKind Os { get; init; } = inner.Os;
    public string Rid => inner.Rid;
    public string BuildTarget => inner.BuildTarget;
    public string GameExeRelative { get; init; } = inner.GameExeRelative;
    public string LauncherFileName => inner.LauncherFileName;
    public IToolchain Toolchain => inner.Toolchain;
    public bool HasGameConsoleWindow { get; init; } = inner.HasGameConsoleWindow;
    public Func<int, string?>? Explain { get; init; }
    public string? ExplainExitCode(int code) => Explain != null ? Explain(code) : inner.ExplainExitCode(code);
    public void MakeExecutable(string path) => inner.MakeExecutable(path);
    public void OpenFolder(string path) { }
    public void RevealFile(string path) { }
    public void OpenUrl(string url) { }
    public string UserConfigDir(string appName) => Path.Combine(configRoot, appName);
    public long FreeBytes(string path) => inner.FreeBytes(path);
    public IReadOnlyList<GraphicsAdapter> Adapters { get; init; } = [];
    public IReadOnlyList<GraphicsAdapter> GraphicsAdapters() => Adapters;
    public PowerState Power() => PowerState.Normal;
    public System.Text.Encoding IniEncoding => inner.IniEncoding;
    public StringComparison PathComparison { get; init; } = inner.PathComparison;
    public ISecretStore Secrets => inner.Secrets;
    public IJoysticks Joysticks => inner.Joysticks;
    public IMicrophones Microphones => inner.Microphones;
}

sealed class CoreTests(string tmp)
{
    public int Passed, Failed;
    readonly string root = Paths.Root;
    readonly string cfg = Path.Combine(tmp, "cfg");
    readonly IPlatform real = Platform.Current;

    void Check(bool ok, string what) { if (ok) Passed++; else { Failed++; Console.WriteLine("FAIL " + what); } }
    void Eq<T>(T got, T want, string what) => Check(EqualityComparer<T>.Default.Equals(got, want), $"{what}: got «{Show(got)}», want «{Show(want)}»");
    void Eq<T>(T[] got, T[] want, string what) => Check(got.SequenceEqual(want), $"{what}: got «{Show(got)}», want «{Show(want)}»");
    static string Show(object? o) => o is IEnumerable<string> l ? "[" + string.Join(", ", l) + "]" : o?.ToString()?.Replace("\r", "\\r").Replace("\n", "\\n") ?? "null";

    /// <summary>An empty MNR folder (the same path every time: Paths.Root is fixed for the process).</summary>
    void Reset()
    {
        foreach (var e in Directory.GetFileSystemEntries(root))
            if (Directory.Exists(e)) Directory.Delete(e, true); else File.Delete(e);
    }

    static string Mk(params string[] parts) { var p = Path.Combine(parts); Directory.CreateDirectory(Path.GetDirectoryName(p)!); return p; }
    static string Write(string path, string text = "x") { Directory.CreateDirectory(Path.GetDirectoryName(path)!); File.WriteAllText(path, text); return path; }
    static string[] Names(string dir) => Directory.Exists(dir) ? Directory.GetFileSystemEntries(dir).Select(Path.GetFileName).OfType<string>().OrderBy(x => x, StringComparer.Ordinal).ToArray() : [];

    public void RunAll()
    {
        Platform.Use(new TestPlatform(real, cfg));
        try
        {
            PathsTests(); Reset();
            PathCaseTests(); Reset();
            SettingsTests(); Reset();
            PcSettingsTests(); Reset();
            ControlMapTests(); Reset();
            SaveImportTests(); Reset();
            GameRunnerTests(); Reset();
            GraphicsAutoTests(); Reset();
            PowerTests(); Reset();
            GameSetupTests(); Reset();
            BuildOutdatedTests(); Reset();
            ThumbnailAndInstallerTests(); Reset();
            CreationStoreTests(); Reset();
            CreationLibraryTests(); DlcListTests(); Reset();
            VitaImportTests(); Reset();
            RoadTripTests(); Reset();
            HubTests(); Reset();
            RepairTests(); Reset();
            ModTests(); Reset();
            CreationSyncTests(); Reset();
            BugReportTests(); Reset();
            LinkedFileTests(); Reset();
            UpdaterTests(); Reset();
            UpdaterManifestTests(); Reset();
            GameStatusTests(); Reset();
            DiscordPresenceTests(); Reset();
            DiscordJoinTests(); Reset();
            OnlinePlayersTests(); Reset();
            TrackEditorTests(); Reset();
            ReplayTests(); Reset();
        }
        finally { Platform.Use(real); }
    }

    // ------------------------------------------------------------------------------------------------------------ Paths
    void PathsTests()
    {
        Eq(Paths.Root, root, "paths: MNR_ROOT is the root");
        Eq(Paths.ReDir, Path.Combine(root, "re"), "paths: re");
        Eq(Paths.LauncherData, Path.Combine(root, "launcher", "data"), "paths: launcher data");
        Eq(Paths.SettingsFile, Path.Combine(root, "launcher", "data", "settings.json"), "paths: settings file");
        Eq(Paths.Eboot, Path.Combine(root, "re", "bin_v111", "EBOOT.elf"), "paths: eboot");
        Eq(Paths.Hdd0, Path.Combine(root, "hdd0"), "paths: hdd0");
        Eq(Paths.CreationsDir, Path.Combine(root, "hdd0", "game", "BCUS98167_UCC", "USRDIR"), "paths: creations dir");
        Eq(Paths.CreationsData, Path.Combine(root, "hdd0", "game", "BCUS98167_UCC", "USRDIR", "1", "DATA"), "paths: creations data");
        Eq(Paths.ModsDir, Path.Combine(root, "mods"), "paths: mods");

        // the game executable per platform
        Platform.Use(new TestPlatform(real, cfg) { Os = OsKind.Windows, GameExeRelative = Path.Combine("out_v111", "mnr.exe") });
        Eq(Paths.GameExe, Path.Combine(root, "re", "recomp", "out_v111", "mnr.exe"), "paths: Windows game exe");
        Eq(Paths.GameExeMarch, "haswell", "paths: a Windows build without march.txt is an old Haswell one");
        Platform.Use(new TestPlatform(real, cfg) { Os = OsKind.Linux, GameExeRelative = Path.Combine("out_v111_linux", "mnr") });
        Eq(Paths.GameExe, Path.Combine(root, "re", "recomp", "out_v111_linux", "mnr"), "paths: Linux game exe");
        Eq(Paths.GameExeMarch, "x86-64-v2", "paths: a Linux build without march.txt is x86-64-v2");
        Write(Path.Combine(root, "re", "recomp", "out_v111_linux", "march.txt"), "x86-64-v2 linux O2 pgo-use\n");
        Eq(Paths.GameExeMarch, "x86-64-v2 linux O2 pgo-use", "paths: march.txt beside the game");
        Platform.Use(new TestPlatform(real, cfg));
        Check(Paths.GameExe.EndsWith(real.GameExeRelative), "paths: the real platform's game exe");

        // the install pointer lives in the launcher's config folder for the edition
        var cfgDir = Path.Combine(cfg, Edition.ConfigDirName);
        Eq(Paths.ConfigDir, cfgDir, "paths: config dir");
        Eq(Paths.RootPointerFile, Path.Combine(cfgDir, "root.txt"), "paths: root.txt in the config dir");
        Eq(Paths.ChosenRoot(), null, "paths: no chosen root yet");
        var chosen = Path.Combine(tmp, "chosen");
        Paths.SetChosenRoot(chosen);
        Eq(Paths.ChosenRoot(), chosen, "paths: chosen root round trip");
        // a launcher inside a game folder uses that folder, until the player picks another one in its place
        var inside = Path.Combine(tmp, "inside"); var insideApp = Path.Combine(inside, "launcher", "app");
        Directory.CreateDirectory(Path.Combine(inside, "re", "recomp")); Directory.CreateDirectory(insideApp);
        Eq(Paths.FindRoot(insideApp), inside, "paths: a launcher in a game folder uses it");
        Paths.SetChosenRoot(chosen, inside + Path.DirectorySeparatorChar);
        Eq(Paths.FindRoot(insideApp), chosen, "paths: the folder picked instead of it wins");
        Paths.SetChosenRoot(chosen, Path.Combine(tmp, "elsewhere"));
        Eq(Paths.FindRoot(insideApp), inside, "paths: a pick made elsewhere does not");
        File.Delete(Path.Combine(cfgDir, "root_from.txt"));
        Write(Paths.RootPointerFile, "  \n");
        Eq(Paths.ChosenRoot(), null, "paths: an empty root.txt means none");
        File.Delete(Paths.RootPointerFile);

        // Installed needs the exe and the game data
        Check(!Paths.Installed, "paths: not installed");
        Write(Paths.GameExe);
        Check(!Paths.Installed, "paths: exe alone isn't installed");
        Directory.CreateDirectory(Paths.GameData);
        Check(Paths.Installed, "paths: installed");
        Paths.EnsureFolders();
        Check(Directory.Exists(Paths.ModsDir) && Directory.Exists(Paths.LogsDir) && Directory.Exists(Paths.LauncherData) && Directory.Exists(Paths.DownloadsDir), "paths: EnsureFolders");
        if (PathCase.CaseSensitive)
        {   // a disc dump kept in lower case is found as it's spelled
            Directory.Delete(Paths.GameData, true);
            Directory.CreateDirectory(Path.Combine(root, "extracted", "ps3_game"));
            Eq(Paths.GameData, Path.Combine(root, "extracted", "ps3_game"), "paths: game data found in lower case");
            Check(Paths.Installed, "paths: installed with a lower-case disc folder");
        }
    }

    // ------------------------------------------------------------------------------------------------------------ PathCase
    void PathCaseTests()
    {
        var d = Path.Combine(root, "Data", "Local");
        Directory.CreateDirectory(d);
        Write(Path.Combine(d, "a.cmd")); Write(Path.Combine(d, "B.Cmd")); Write(Path.Combine(d, "c.sav"));
        Eq(PathCase.Files(d, "*.CMD").Select(Path.GetFileName).Order().ToArray(), new[] { "B.Cmd", "a.cmd" }.Order().ToArray(), "pathcase: *.CMD finds any case");
        Eq(PathCase.Files(Path.Combine(root, "DATA", "LOCAL"), "*.cmd").Length, 2, "pathcase: the folder in any case");
        Eq(PathCase.Files(Path.Combine(root, "nothing"), "*").Length, 0, "pathcase: missing folder");
        Write(Path.Combine(d, "sub", "deep.CMD"));
        Eq(PathCase.Files(Path.Combine(root, "data"), "*.cmd", true).Length, 3, "pathcase: recursive");
        Check(PathCase.FileExists(Path.Combine(root, "DATA", "LOCAL", "A.CMD")), "pathcase: file exists in any case");
        Check(!PathCase.FileExists(Path.Combine(root, "DATA", "LOCAL", "zz.CMD")), "pathcase: missing file");
        Check(PathCase.DirExists(Path.Combine(root, "dAtA")), "pathcase: dir exists in any case");
        Eq(PathCase.Resolve(Path.Combine(root, "DATA", "LOCAL", "A.CMD")), PathCase.CaseSensitive ? Path.Combine(root, "Data", "Local", "a.cmd") : Path.Combine(root, "DATA", "LOCAL", "A.CMD"), "pathcase: resolve to the spelling on disk");
        Eq(PathCase.Resolve(Path.Combine(root, "DATA", "LOCAL", "New", "x.SAV")), PathCase.CaseSensitive ? Path.Combine(root, "Data", "Local", "New", "x.SAV") : Path.Combine(root, "DATA", "LOCAL", "New", "x.SAV"), "pathcase: resolve keeps what doesn't exist");
        var made = PathCase.CreateDir(Path.Combine(root, "DATA", "LOCAL", "CHARACTER"));
        Check(Directory.Exists(made), "pathcase: create dir");
        Eq(Names(Path.Combine(root)).Count(n => n.Equals("data", StringComparison.OrdinalIgnoreCase)), 1, "pathcase: no second DATA folder");
        PathCase.DeleteFile(Path.Combine(root, "DATA", "LOCAL", "C.SAV"));
        Check(!File.Exists(Path.Combine(d, "c.sav")), "pathcase: delete in any case");
        PathCase.DeleteFile(Path.Combine(root, "DATA", "LOCAL", "nothing.SAV"));   // no throw
        // "inside" follows the file system
        var mods = Path.Combine(root, "mods", "x");
        Check(PathCase.IsInside(Path.Combine(mods, "files", "a.bin"), mods), "pathcase: inside");
        Check(!PathCase.IsInside(Path.Combine(mods, "..", "y", "a.bin"), mods), "pathcase: outside");
        Check(!PathCase.IsInside(mods + "2", mods), "pathcase: a sibling with the same prefix is outside");
        Check(!PathCase.IsInside(mods, mods), "pathcase: the folder itself isn't inside it");
        Eq(PathCase.IsInside(Path.Combine(root, "MODS", "X", "f"), mods), !PathCase.CaseSensitive, "pathcase: MODS/X is inside mods/x only on a case-insensitive file system");
        Eq(ModManager.SafeName("a:b/c*d?"), "a_b_c_d_", "pathcase: portable folder names");
        Eq(ModManager.SafeName("  "), "mod", "pathcase: empty name");
    }

    // ------------------------------------------------------------------------------------------------------------ Settings
    void SettingsTests()
    {
        var s = new Settings();
        Eq(s.FpsCap, 30, "settings: defaults"); Check(s.ShowFps && s.UseController && s.KeepConsole && s.AllowRemix, "settings: default flags");
        Eq(s.Theme, Themes.Default, "settings: theme");
        Eq(s.Resolution, 720, "settings: resolution"); Eq(s.RacePort, 3658, "settings: race port");

        // the password never reaches the file in plain text
        s.FpsCap = 60; s.PlayerName = "Quäck"; s.RpcnUser = "quack"; s.RpcnPassword = "hunter2 ✓"; s.EnabledMods.Add("mod-a");
        s.Accounts.Add(new Account { RpcnUser = "second", RpcnPasswordProtected = Settings.Protect("pw2"), SaveProfile = "p1" });
        s.Save();
        var text = File.ReadAllText(Paths.SettingsFile);
        Check(!text.Contains("hunter2") && !text.Contains("pw2"), "settings: no plain password in settings.json");
        var j = JsonNode.Parse(text)!.AsObject();
        Check(j.ContainsKey("RpcnPasswordProtected") && !j.ContainsKey("RpcnPassword"), "settings: json has the protected field only");
        Check(((string)j["RpcnPasswordProtected"]!).Length > 0, "settings: protected password written");
        var l = Settings.Load();
        Eq(l.FpsCap, 60, "settings: round trip fps"); Eq(l.PlayerName, "Quäck", "settings: round trip unicode");
        Eq(l.RpcnPassword, "hunter2 ✓", "settings: password round trip");
        Eq(l.EnabledMods.ToArray(), new[] { "mod-a" }, "settings: mods round trip");
        Eq(l.Accounts.Count, 1, "settings: accounts round trip");
        Eq(Accounts.Password(l.Accounts[0]), "pw2", "settings: account password round trip (Accounts uses Settings.Unprotect)");
        Eq(Settings.Protect(""), "", "settings: empty protects to empty"); Eq(Settings.Unprotect(""), "", "settings: empty unprotects to empty");
        Eq(Settings.Unprotect("not a protected value at all"), "", "settings: garbage opens as empty, no throw");
        // a value the WPF launcher's DPAPI made (copied from Windows) opens as "": the player signs in again
        const string dpapi = "AQAAANCMnd8BFdERjHoAwE/Cl+sBAAAAkF2YtRQEx0eRabzStvVcrAAAAAACAAAAAAAQZgAAAAEAACAAAAD3FbZqW0ZfZ8vMYcnXAsJmM7wU6IK1p6/ZWYSXL4mbkAAAAAAOgAAAAAIAACAAAABN5vUXl3aF7+j4sXLB2YxYbV4wYjcQ6v6u3rQ5sSVg6wAAAA";
        Eq(Settings.Unprotect(dpapi), OperatingSystem.IsWindows() ? Settings.Unprotect(dpapi) : "", "settings: a Windows DPAPI value from another PC/OS opens as empty");

        // a settings.json as the WPF launcher wrote it (version 0: the old server address, graphics flags in the extra environment)
        File.WriteAllText(Paths.SettingsFile, """
            {
              "FpsCap": 60,
              "ShowFps": false,
              "Mute": true,
              "UseController": false,
              "KeepConsole": false,
              "ExtraEnvironment": "MNR_RESOLUTION=1440\r\nMNR_ANISO=8\r\nMNR_FXAA=1\r\nFOO=bar",
              "Theme": "Boost",
              "ServerAddress": "45.32.179.33",
              "RpcnUser": "quack",
              "RpcnPasswordProtected": "AQAAANCMnd8BFdERjHoAwE/Cl+sBAAAA",
              "Accounts": [ { "Id": "abc", "RpcnUser": "quack", "RpcnPasswordProtected": "AQAAANCMnd8B", "RpcnToken": "", "RpcnHost": "np.rpcs3.net:31313", "PlayerName": "", "SaveProfile": null } ],
              "ActiveAccount": "abc",
              "SomethingNewerLaunchersWrote": 1
            }
            """);
        l = Settings.Load();
        Eq(l.FpsCap, 60, "settings: old json fps"); Check(!l.ShowFps && l.Mute && !l.UseController && !l.KeepConsole, "settings: old json flags");
        Eq(l.Theme, "Boost", "settings: old json theme");
        Eq(l.ServerAddress, "mnr.quackcraft.net", "settings: migration v0 to v1 moves the old server address");
        Eq(l.Resolution, 1440, "settings: migration v1 to v2 resolution"); Eq(l.Anisotropy, 8, "settings: migration aniso"); Check(l.Fxaa, "settings: migration fxaa");
        Eq(l.ExtraEnvironment, "FOO=bar", "settings: migration keeps the other lines");
        Eq(l.SettingsVersion, 2, "settings: migrated to version 2");
        Eq(l.RpcnPassword, "", "settings: an old DPAPI password opens as empty here (no throw)");
        Eq(l.Accounts.Single().RpcnUser, "quack", "settings: old accounts kept"); Eq(l.ActiveAccount, "abc", "settings: active account kept");
        File.WriteAllText(Paths.SettingsFile, "{ this is not json");
        Eq(Settings.Load().FpsCap, 30, "settings: a corrupt file falls back to defaults");
    }

    // ------------------------------------------------------------------------------------------------------------ PcSettings
    void PcSettingsTests()
    {
        Eq(PcSettings.File, Path.Combine(root, "pc_settings.ini"), "pcsettings: file");
        Eq(PcSettings.Get("voice", "mic", "dflt"), "dflt", "pcsettings: missing file gives the default");
        Eq(PcSettings.GetInt("audio", "volume", 100), 100, "pcsettings: missing int");
        PcSettings.Set("voice", "mic", "Blue Yeti");
        PcSettings.Set("audio", "volume", "80");
        Eq(PcSettings.Get("voice", "mic", ""), "Blue Yeti", "pcsettings: round trip"); Eq(PcSettings.GetInt("audio", "volume", 100), 80, "pcsettings: int round trip");
        File.WriteAllText(PcSettings.File, "; the game wrote this\n[voice]\npush_to_talk=1\n  mic = \"Mic One\"  \n[audio]\nvolume=12abc\n");
        Eq(PcSettings.Get("VOICE", "MIC", ""), "Mic One", "pcsettings: the game's reader rules (case, blanks, quotes)");
        Eq(PcSettings.GetInt("audio", "volume", 100), 12, "pcsettings: strtol like the game");
        PcSettings.Set("voice", "mic_boost", "150");
        Eq(File.ReadAllText(PcSettings.File), "; the game wrote this\n[voice]\npush_to_talk=1\n  mic = \"Mic One\"  \nmic_boost=150\n[audio]\nvolume=12abc\n", "pcsettings: only the new key's line is added");
        PcSettings.Set("voice", "mic", null);
        Check(!File.ReadAllText(PcSettings.File).Contains("Mic One"), "pcsettings: null deletes");
        if (!OperatingSystem.IsWindows()) Check(!File.ReadAllBytes(PcSettings.File).Take(3).SequenceEqual(new byte[] { 0xEF, 0xBB, 0xBF }), "pcsettings: no BOM");
        PcSettings.Set("voice", "mic", "Ünïcode Mic");
        Eq(PcSettings.Get("voice", "mic", ""), "Ünïcode Mic", "pcsettings: non-ASCII round trip in the platform's encoding");
        Check(PcSettings.Microphones() != null, "pcsettings: microphones list (no throw)");

        Eq(PcSettings.VoiceCodec().state, "missing", "pcsettings: codec missing");
        Write(Path.Combine(root, "PS3UPDAT.PUP"));
        Eq(PcSettings.VoiceCodec().state, "found", "pcsettings: update file found");
        Write(Path.Combine(root, "firmware", "libcelpenc.prx")); Write(Path.Combine(root, "firmware", "LIBCELPDEC.PRX"));
        Eq(PcSettings.VoiceCodec().state, "ready", "pcsettings: codec ready (found in any case)");
        Check(PcSettings.UpdateFileCandidates().Any(c => c.EndsWith(Path.Combine("Downloads", "PS3UPDAT.PUP"))), "pcsettings: Downloads candidate");
    }

    // ------------------------------------------------------------------------------------------------------------ ControlMap
    void ControlMapTests()
    {
        Eq(ControlMap.File, Path.Combine(root, "launcher", "data", "controls.cfg"), "controlmap: file");
        Check(!ControlMap.Saved, "controlmap: not saved yet");
        var keys = ControlMap.Load();
        Eq(keys.Count, ControlMap.KeyControls.Sum(c => c.Keys.Length), "controlmap: no file gives the default keyboard");
        Check(keys.All(b => b.IsKey && b.Device == "keyboard"), "controlmap: defaults are keys");
        Eq(ControlMap.LoadOptions().WheelDegrees, 900.0, "controlmap: default wheel degrees");

        // a controls.cfg as the launcher wrote it (CRLF from Windows, comments, options)
        File.WriteAllText(Mk(ControlMap.File), string.Join("\r\n",
            "# control | device | kind | index | invert | deadzone | low | high   (written by the launcher; see re\\recomp\\input.c)",
            "lx | 046D:C262 | axis | 0 | 0 | 0.05 | 0 | 65535",
            "r2 | 046D:C262 | axis | 1 | 1 | 0 | 65535 | 0   # pedals",
            "cross | 046D:C262 | button | 4 | 0 | 0 | 0 | 65535",
            "up | 046D:C262 | pov | 0 | 0 | 0 | 0 | 65535",
            "left | keyboard | key | 37",
            "option | keys | 1", "option | wheel_degrees | 540", "option | steer_lock | 0", "option | steer_boost | 12.5",
            "option | ffb | 1", "option | ffb_spring | 40", "option | ffb_damper | 10", ""));
        Check(ControlMap.Saved, "controlmap: saved");
        var b = ControlMap.Load();
        int camDefaults = ControlMap.KeyControls.Where(c => c.Id.StartsWith("cam_") || c.Id.StartsWith("photo_")).Sum(c => c.Keys.Length);
        Eq(b.Count, 5 + camDefaults, "controlmap: parsed bindings (a layout saved before the free camera and photo keys gets their default keys)");
        Check(b.Skip(5).All(x => x.IsKey && (x.Control.StartsWith("cam_") || x.Control.StartsWith("photo_"))), "controlmap: the added keys are the free camera's and photo mode's");
        Eq(b[0].Control, "lx", "controlmap: control"); Eq(b[0].Deadzone, 0.05, "controlmap: deadzone"); Eq(b[1].Invert, true, "controlmap: invert");
        Eq(b[1].Low, 65535.0, "controlmap: low"); Eq(b[1].High, 0.0, "controlmap: high"); Eq(b[2].Index, 4, "controlmap: button index");
        Eq(b[3].Kind, "pov", "controlmap: pov"); Check(b[4].IsKey && b[4].Index == 37, "controlmap: key binding");
        var o = ControlMap.LoadOptions();
        Eq(o.WheelDegrees, 540.0, "controlmap: wheel degrees"); Eq(o.SteerLock, 270.0, "controlmap: steer lock 0 means 270"); Eq(o.SteerBoost, 12.5, "controlmap: boost");
        Check(o.ForceFeedback, "controlmap: ffb"); Eq(o.Spring, 40.0, "controlmap: spring"); Eq(o.Damper, 10.0, "controlmap: damper");

        // saving writes what loading reads, in the invariant culture
        var saved = File.ReadAllText(ControlMap.File);
        ControlMap.Save(b, o);
        var again = ControlMap.Load(); var o2 = ControlMap.LoadOptions();
        Eq(again.Count, b.Count, "controlmap: save/load count");
        for (int i = 0; i < b.Count; i++)
            Eq($"{again[i].Control}|{again[i].Device}|{again[i].Kind}|{again[i].Index}|{again[i].Invert}|{again[i].Deadzone}|{again[i].Low}|{again[i].High}",
               $"{b[i].Control}|{b[i].Device}|{b[i].Kind}|{b[i].Index}|{b[i].Invert}|{b[i].Deadzone}|{b[i].Low}|{b[i].High}", $"controlmap: binding {i} round trip");
        Eq($"{o2.WheelDegrees} {o2.SteerLock} {o2.SteerBoost} {o2.ForceFeedback} {o2.Spring} {o2.Damper}", $"{o.WheelDegrees} {o.SteerLock} {o.SteerBoost} {o.ForceFeedback} {o.Spring} {o.Damper}", "controlmap: options round trip");
        var text = File.ReadAllText(ControlMap.File);
        Check(text.Contains("option | keys | 1") && text.Contains("lx | 046D:C262 | axis | 0 | 0 | 0.05 | 0 | 65535") && text.Contains("option | steer_boost | 12.5"), "controlmap: file format");
        Check(text.Contains("re/recomp/input.c") && !text.Contains("\\recomp"), "controlmap: header without Windows paths");
        Check(saved.Contains("046D:C262"), "controlmap: sanity");
        ControlMap.Save(b);   // keeps the options
        Eq(ControlMap.LoadOptions().WheelDegrees, 540.0, "controlmap: Save(list) keeps the options");

        // a file from before the keyboard page has no keyboard layout: the built-in one is added
        File.WriteAllText(ControlMap.File, "lx | 046D:C262 | axis | 0 | 0 | 0 | 0 | 65535\n");
        var old = ControlMap.Load();
        Eq(old.Count(x => !x.IsKey), 1, "controlmap: old file keeps its wheel binding"); Eq(old.Count(x => x.IsKey), ControlMap.KeyControls.Sum(c => c.Keys.Length), "controlmap: old file gets the default keys");

        // describing bindings
        var devs = new[] { new JoystickInfo(0, 0x046D, 0xC262, "Logitech G920", 6, 25, 1) };
        Eq(new Binding { Kind = "key", Index = 0x25 }.Describe(devs), "Left arrow", "controlmap: key description");
        Eq(new Binding { Device = "046d:c262", Kind = "axis", Index = 2 }.Describe(devs, i => "AX" + i), "axis AX2  ·  Logitech G920", "controlmap: axis description with an axis namer");
        Eq(new Binding { Device = "046D:C262", Kind = "axis", Index = 0, Invert = true, Low = 65535, High = 0 }.Describe(devs, i => "X"), "axis X (reversed) inverted  ·  Logitech G920", "controlmap: reversed and inverted");
        Eq(new Binding { Device = "046D:C262", Kind = "button", Index = 4 }.Describe(devs), "button 5  ·  Logitech G920", "controlmap: button description");
        Eq(new Binding { Device = "046D:C262", Kind = "pov", Index = 1 }.Describe(devs), "hat right  ·  Logitech G920", "controlmap: hat description");
        Eq(new Binding { Device = "1234:5678", Kind = "button", Index = 0 }.Describe(devs), "button 1  ·  1234:5678 (not connected)", "controlmap: device not connected");
        Check(new Binding { Device = "046D:C262", Kind = "axis", Index = 9 }.Describe(devs, i => $"#{i}").Contains("#9"), "controlmap: axis numbers beyond 5 aren't clamped");
        Eq(ControlMap.KeyName(0x41), "A", "controlmap: key name"); Eq(ControlMap.KeyName(0x70), "F1", "controlmap: F1 (was a WPF Key name)");

        // split screen: bindings and pad sources per player, two identical controllers
        Reset();
        File.WriteAllText(Mk(ControlMap.File), string.Join("\n",
            "cross | 054C:09CC | button | 1", "p2:cross | 054C:09CC/2 | button | 1", "p3:left | keyboard | key | 65", "p4:r2 | 046D:C262 | axis | 1 | 0 | 0.05 | 30000 | 0",
            "option | keys | 1", "option | player2 | xpad3", "option | player3 | own", "option | player4 | off", "option | player1 | bogus", ""));
        var pb = ControlMap.Load();
        Eq(string.Join(",", pb.Where(x => x.Control is "cross" or "r2" || (x.Control == "left" && x.Player == 3)).Select(x => $"{x.Player}{x.Control}")), "1cross,2cross,3left,4r2", "controlmap: players from the p<n>: prefix");
        Check(!pb.Any(x => x.Player > 1 && (x.Control.StartsWith("cam_") || x.Control.StartsWith("photo_"))), "controlmap: players 2-4 get no free camera keys");
        var po = ControlMap.LoadOptions();
        Eq(string.Join(",", po.PlayerSource), "auto,xpad3,own,off", "controlmap: pad sources (an unknown one is auto)");
        ControlMap.Save(pb, po);
        var ptext = File.ReadAllText(ControlMap.File);
        Check(ptext.Contains("p2:cross | 054C:09CC/2 | button | 1") && ptext.Contains("p3:left | keyboard | key | 65") && ptext.Contains("option | player2 | xpad3") && ptext.Contains("option | player1 | auto"), "controlmap: players written back");
        Eq(string.Join(",", ControlMap.Load().Select(x => $"{x.Player}{x.Control}{x.Device}").OrderBy(x => x)), string.Join(",", pb.Select(x => $"{x.Player}{x.Control}{x.Device}").OrderBy(x => x)), "controlmap: players round trip");
        Eq(ControlMap.KeyControlsFor(2).Count(c => c.Id.StartsWith("cam_")), 0, "controlmap: player 2's key rows have no free camera");
        var twin = new[] { new JoystickInfo(3, 0x054C, 0x09CC, "Wireless Controller", 6, 14, 1), new JoystickInfo(1, 0x054C, 0x09CC, "Wireless Controller", 6, 14, 1) };
        Eq(ControlMap.DeviceKey(twin[1], twin), "054C:09CC", "controlmap: first of two identical pads (lower index)");
        Eq(ControlMap.DeviceKey(twin[0], twin), "054C:09CC/2", "controlmap: second of two identical pads");
        Eq(ControlMap.DeviceFor("054C:09CC/2", twin)?.Index, 3, "controlmap: /2 finds the second");
        Eq(new Binding { Device = "054C:09CC/2", Kind = "button", Index = 0 }.Describe(twin), "button 1  ·  Wireless Controller #2", "controlmap: second pad described");
        Eq(ControlMap.DeviceFor("054C:09CC/3", twin), null, "controlmap: a third one isn't connected");
    }

    // ------------------------------------------------------------------------------------------------------------ SaveImport
    /// <summary>A PS3 save's PARAM.SFO (keys: strings and u32s).</summary>
    static byte[] Sfo(params (string key, object value)[] items)
    {
        var keys = new MemoryStream(); var data = new MemoryStream(); var table = new List<byte[]>();
        foreach (var (k, v) in items)
        {
            var e = new byte[16];
            BitConverter.TryWriteBytes(e.AsSpan(0), (ushort)keys.Position);
            keys.Write(Encoding.ASCII.GetBytes(k + "\0"));
            byte[] d = v is uint u ? BitConverter.GetBytes(u) : Encoding.UTF8.GetBytes((string)v + "\0");
            BitConverter.TryWriteBytes(e.AsSpan(2), (ushort)(v is uint ? 0x0404 : 0x0204));
            BitConverter.TryWriteBytes(e.AsSpan(4), d.Length); BitConverter.TryWriteBytes(e.AsSpan(8), d.Length);
            BitConverter.TryWriteBytes(e.AsSpan(12), (int)data.Position);
            data.Write(d); table.Add(e);
        }
        int kt = 20 + table.Count * 16, dt = kt + (int)keys.Length;
        var o = new MemoryStream();
        o.Write(new byte[] { 0, (byte)'P', (byte)'S', (byte)'F', 1, 1, 0, 0 });
        o.Write(BitConverter.GetBytes(kt)); o.Write(BitConverter.GetBytes(dt)); o.Write(BitConverter.GetBytes(table.Count));
        foreach (var e in table) o.Write(e);
        o.Write(keys.ToArray()); o.Write(data.ToArray());
        return o.ToArray();
    }
    /// <summary>A PARAM.PFD (version 3) listing these files, each in its own hash bucket.</summary>
    static byte[] Pfd(params (string name, long size)[] files)
    {
        const int cap = 57, res = 114;
        var b = new byte[0x78 + cap * 8 + res * 272 + cap * 20];
        void Be(int at, ulong v) => System.Buffers.Binary.BinaryPrimitives.WriteUInt64BigEndian(b.AsSpan(at), v);
        Be(0, 0x50464442); Be(8, 3); Be(0x60, cap); Be(0x68, res); Be(0x70, (ulong)files.Length);
        for (int h = 0; h < cap; h++) Be(0x78 + h * 8, res);
        int et = 0x78 + cap * 8;
        for (int i = 0; i < files.Length; i++)
        {
            Be(0x78 + i * 8, (ulong)i);
            Be(et + i * 272, res);
            Encoding.ASCII.GetBytes(files[i].name).CopyTo(b, et + i * 272 + 8);
            Be(et + i * 272 + 264, (ulong)files[i].size);
        }
        return b;
    }
    static Dictionary<string, byte[]> GoodSave() => new(StringComparer.OrdinalIgnoreCase)
    {
        ["PARAM.SFO"] = Sfo(("CATEGORY", "SD"), ("SAVEDATA_DIRECTORY", "BCUS98167"), ("TITLE", "ModNation™ Racers"), ("SUB_TITLE", "Saved Data"),
                            ("DETAIL", "Requires Game Version 1.10"), ("SAVEDATA_LIST_PARAM", "CONFIG"), ("ATTRIBUTE", 0u)),
        ["PARAM.PFD"] = Pfd(("PARAM.SFO", 300), ("UP-SAVE", 8257), ("UP-SYS", 4)),
        ["UP-SAVE"] = new byte[8272], ["UP-SYS"] = new byte[16],
        ["ICON0.PNG"] = new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0 },
    };
    void SaveImportTests()
    {
        var s = SaveImport.Check(GoodSave());
        Eq(s.Title, "ModNation™ Racers", "saveimport: title"); Eq(s.Detail, "Requires Game Version 1.10", "saveimport: detail");
        Eq(string.Join(",", s.Protected), "UP-SAVE,UP-SYS", "saveimport: protected files (PARAM.SFO left out)");

        string Refused(Action<Dictionary<string, byte[]>> change)
        {
            var f = GoodSave(); change(f);
            try { SaveImport.Check(f); return "accepted"; } catch (InvalidDataException e) { return e.Message; }
        }
        Check(Refused(f => f["EVIL.EXE"] = new byte[] { (byte)'M', (byte)'Z' }).Contains("isn't one of the save's files"), "saveimport: a file the PFD doesn't list is refused");
        Check(Refused(f => f["run me.bat"] = new byte[1]).Contains("doesn't belong"), "saveimport: a strange file name is refused");
        Check(Refused(f => f.Remove("PARAM.PFD")).Contains("PARAM.PFD is missing"), "saveimport: no PARAM.PFD");
        Check(Refused(f => f["ICON0.PNG"] = new byte[] { (byte)'M', (byte)'Z', 0, 0, 0, 0, 0, 0, 0 }).Contains("isn't a PNG"), "saveimport: a fake icon is refused");
        Check(Refused(f => f["UP-SYS"] = new byte[5]).Contains("isn't an encrypted"), "saveimport: a file that isn't whole blocks is refused");
        Check(Refused(f => f.Remove("UP-SYS")).Contains("missing"), "saveimport: a listed file missing");
        Check(Refused(f => f["PARAM.SFO"] = Sfo(("CATEGORY", "SD"), ("SAVEDATA_DIRECTORY", "BLUS30001"), ("TITLE", "Other"))).Contains("not ModNation Racers"), "saveimport: another game's save");
        Eq(Refused(f => f["PARAM.SFO"] = Sfo(("CATEGORY", "SD"), ("SAVEDATA_DIRECTORY", "BCES00701"), ("TITLE", "ModNation Racers"))), "accepted", "saveimport: a European save");
        Check(Refused(f => f["PARAM.SFO"] = new byte[] { 1, 2, 3 }).Contains("damaged"), "saveimport: damaged PARAM.SFO");
        Check(Refused(f => f["PARAM.PFD"] = Pfd(("PARAM.SFO", 1), ("..\\X", 4))).Contains("strange file name"), "saveimport: PFD with a path");

        // a zip: the save's folder inside it; files outside that folder are refused
        var dir = Path.Combine(root, "import-test"); Directory.CreateDirectory(dir);
        string Zip(string name, Dictionary<string, byte[]> files, string folder, params (string path, byte[] data)[] extra)
        {
            var z = Path.Combine(dir, name);
            using (var a = ZipFile.Open(z, ZipArchiveMode.Create))
            {
                foreach (var (n, d) in files) using (var w = a.CreateEntry(folder + n).Open()) w.Write(d);
                foreach (var (p, d) in extra) using (var w = a.CreateEntry(p).Open()) w.Write(d);
            }
            return z;
        }
        Eq(SaveImport.Read(Zip("good.zip", GoodSave(), "compressed-mnr-ps3-saves/")).Files.Count, 5, "saveimport: zip with the save in a folder");
        Eq(SaveImport.Read(Zip("flat.zip", GoodSave(), "")).Files.Count, 5, "saveimport: zip with the save at the root");
        try { SaveImport.Read(Zip("evil.zip", GoodSave(), "s/", ("evil/../../x.exe", new byte[1]))); Check(false, "saveimport: zip traversal refused"); }
        catch (InvalidDataException e) { Check(e.Message.Contains("outside"), "saveimport: zip traversal refused"); }
        try { SaveImport.Read(Zip("sub.zip", GoodSave(), "s/", ("s/sub/UP-SAVE", new byte[16]))); Check(false, "saveimport: sub-folder refused"); }
        catch (InvalidDataException e) { Check(e.Message.Contains("outside"), "saveimport: sub-folder refused"); }

        // a folder, then the install
        var src = Path.Combine(dir, "folder", "BCUS98167"); Directory.CreateDirectory(src);
        foreach (var (n, d) in GoodSave()) File.WriteAllBytes(Path.Combine(src, n), d);
        var save = SaveImport.Read(Path.Combine(dir, "folder"));   // the folder holding the save's folder
        var profile = Path.Combine(dir, "profile");
        var installed = SaveImport.Install(save, profile);
        Eq(installed, Path.Combine(profile, "BCUS98167"), "saveimport: installed folder");
        Eq(string.Join(",", Directory.GetFiles(installed).Select(Path.GetFileName).OrderBy(x => x)), "ICON0.PNG,PARAM.BIN,UP-SAVE,UP-SYS", "saveimport: the game's files and PARAM.BIN");
        Eq(string.Join(",", Directory.GetFiles(Path.Combine(installed, "PS3IMPORT")).Select(Path.GetFileName).OrderBy(x => x)), "PARAM.PFD,PARAM.SFO", "saveimport: PFD and SFO kept for the game");
        Check(SaveImport.Pending(profile), "saveimport: pending until the game decrypts it");
        var pbin = File.ReadAllBytes(Path.Combine(installed, "PARAM.BIN"));
        Eq(pbin.Length, 1552, "saveimport: PARAM.BIN size");
        Eq(Encoding.UTF8.GetString(pbin, 0, 128).TrimEnd('\0'), "ModNation™ Racers", "saveimport: PARAM.BIN title");
        Eq(Encoding.UTF8.GetString(pbin, 256, 1024).TrimEnd('\0'), "Requires Game Version 1.10", "saveimport: PARAM.BIN detail");
        Eq(Encoding.ASCII.GetString(pbin, 1288, 8).TrimEnd('\0'), "CONFIG", "saveimport: PARAM.BIN list param");
        try { SaveImport.Install(save, profile); Check(false, "saveimport: won't overwrite a save"); }
        catch (IOException) { Check(true, "saveimport: won't overwrite a save"); }
        Check(!Directory.Exists(installed + ".importing"), "saveimport: no leftovers");
        Eq(SaveImport.Install(save, profile, "BCES00764"), Path.Combine(profile, "BCES00764"), "saveimport: into the European game's folder");
    }

    // ------------------------------------------------------------------------------------------------------------ first-run graphics
    void GraphicsAutoTests()
    {
        const long MB = 1 << 20, GB = 1 << 30;
        const GraphicsAuto.Kind Slow = GraphicsAuto.Kind.Integrated, Fast = GraphicsAuto.Kind.IntegratedFast, Card = GraphicsAuto.Kind.Dedicated, Unknown = GraphicsAuto.Kind.Unknown;
        // names as Windows gives them, with the memory DXGI reports
        foreach (var (name, vendor, device, memory, want) in new (string, int, int, long, GraphicsAuto.Kind)[]
        {
            ("Intel(R) HD Graphics 520", 0x8086, 0x1916, 128 * MB, Slow), ("Intel(R) UHD Graphics 620", 0x8086, 0x5917, 128 * MB, Slow), ("Intel(R) UHD Graphics", 0x8086, 0x9BC4, 128 * MB, Slow),
            ("Intel(R) Iris(R) Xe Graphics", 0x8086, 0x9A49, 128 * MB, Slow), ("Intel(R) Iris(R) Plus Graphics", 0x8086, 0x8A52, 1 * GB, Slow), ("Intel(R) Graphics", 0x8086, 0x7D45, 128 * MB, Slow),
            ("Intel(R) Arc(TM) Graphics", 0x8086, 0x7D55, 128 * MB, Fast), ("Intel(R) Arc(TM) 140V GPU (16GB)", 0x8086, 0x64A0, 128 * MB, Fast), ("Intel(R) Arc(TM) 130T GPU (8GB)", 0x8086, 0x7D51, 128 * MB, Fast), ("Intel(R) Arc(TM) B390 GPU", 0x8086, 0, 128 * MB, Fast),
            ("Intel(R) Arc(TM) A370M Graphics", 0x8086, 0x5693, 4 * GB, Card), ("Intel(R) Arc(TM) A770 Graphics", 0x8086, 0x56A0, 16 * GB, Card), ("Intel(R) Arc(TM) B580 Graphics", 0x8086, 0xE20B, 12 * GB, Card), ("Intel(R) Arc(TM) Pro B50 Graphics", 0x8086, 0, 16 * GB, Card),
            ("AMD Radeon(TM) Graphics", 0x1002, 0x1638, 512 * MB, Slow), ("AMD Radeon(TM) Graphics", 0x1002, 0x1681, 4 * GB, Fast), ("AMD Radeon(TM) Graphics", 0x1002, 0x9999, 512 * MB, Slow), ("AMD Radeon(TM) Vega 8 Graphics", 0x1002, 0x15DD, 2 * GB, Slow),
            ("AMD Radeon(TM) RX Vega 10 Graphics", 0x1002, 0, 1 * GB, Slow), ("AMD Radeon(TM) R7 Graphics", 0x1002, 0, 1 * GB, Slow), ("AMD Radeon 780M Graphics", 0x1002, 0, 4 * GB, Fast), ("AMD Radeon(TM) 8060S Graphics", 0x1002, 0, 16 * GB, Fast), ("AMD Radeon(TM) 610M", 0x1002, 0, 512 * MB, Slow), ("AMD Custom GPU 0405", 0x1002, 0, 1 * GB, Fast),
            ("AMD Radeon RX 6600", 0x1002, 0x73FF, 8 * GB, Card), ("AMD Radeon RX 7600M XT", 0x1002, 0x7480, 8 * GB, Card), ("Radeon RX Vega 56", 0x1002, 0x687F, 8 * GB, Card), ("Radeon RX 580 Series", 0x1002, 0x67DF, 8 * GB, Card), ("AMD Radeon R9 200 Series", 0x1002, 0, 4 * GB, Card),
            ("NVIDIA GeForce RTX 4060 Laptop GPU", 0x10DE, 0x28E0, 8 * GB, Card), ("NVIDIA GeForce GTX 1660 Ti", 0x10DE, 0x2182, 6 * GB, Card),
            ("Qualcomm(R) Adreno(TM) X1-85 GPU", 0x4D4F4351, 0, 0, Slow),
            ("Microsoft Basic Display Adapter", 0x1414, 0x8C, 0, Unknown), ("VMware SVGA 3D", 0x15AD, 0x405, 1 * GB, Unknown), ("Parsec Virtual Display Adapter", 0, 0, 0, Unknown), ("", 0, 0, -1, Unknown),
        })
            Eq(GraphicsAuto.Classify(new GraphicsAdapter(name, vendor, device, memory)), want, $"graphics: {name} {device:X4}");
        // Arc by name alone (no memory size known), and names alone without ids
        foreach (var (name, want) in new[] { ("Intel Arc Graphics", Fast), ("Intel Arc 140T", Fast), ("Intel Arc A770", Card), ("Intel Arc Pro A40", Card), ("Intel Arc B580", Card), ("Intel Iris Plus Graphics 655", Slow), ("AMD Radeon Pro 5500M", Card), ("NVIDIA GeForce GT 750M", Card), ("Apple Silicon", Fast) })
            Eq(GraphicsAuto.Classify(new GraphicsAdapter(name)), want, $"graphics: {name} by name");

        // the preset, and laptops with two chips: Direct3D takes the system's first, Vulkan the dedicated one
        var arc = new GraphicsAdapter("Intel(R) Arc(TM) Graphics", 0x8086, 0x7D55, 128 * MB); var uhd = new GraphicsAdapter("Intel(R) UHD Graphics", 0x8086, 0x9BC4, 128 * MB);
        var rtx = new GraphicsAdapter("NVIDIA GeForce RTX 4060 Laptop GPU", 0x10DE, 0x28E0, 8 * GB); var basic = new GraphicsAdapter("Microsoft Basic Display Adapter", 0x1414);
        string? Pick(OsKind os, params GraphicsAdapter[] a) => GraphicsAuto.Choose(a, os)?.Preset.Name;
        Eq(Pick(OsKind.Windows, arc), "Medium", "graphics: Arc in the processor"); Eq(Pick(OsKind.Windows, uhd), "Low", "graphics: UHD"); Eq(Pick(OsKind.Windows, rtx), "High", "graphics: a card");
        Eq(Pick(OsKind.Windows, rtx, uhd), "High", "graphics: the card first on Windows"); Eq(Pick(OsKind.Windows, uhd, rtx), "Low", "graphics: the built-in chip first on Windows");
        Eq(Pick(OsKind.Linux, uhd, rtx), "High", "graphics: Linux uses the card"); Eq(Pick(OsKind.MacOS, new GraphicsAdapter("Apple Silicon", GraphicsAuto.Apple)), "Medium", "graphics: Apple Silicon");
        Eq(Pick(OsKind.Windows), null, "graphics: none found"); Eq(Pick(OsKind.Windows, basic, rtx), null, "graphics: an unknown first chip picks nothing");
        Eq(GraphicsAuto.Reason(GraphicsAuto.Choose([uhd, rtx], OsKind.Windows)!), "This PC's graphics chip (Intel UHD Graphics) is built into the processor. It also has a graphics card (NVIDIA GeForce RTX 4060 Laptop GPU): if the game runs on that, try High.", "graphics: the reason names both chips");

        // a first run gets the preset once; saved settings are never changed
        Platform.Use(new TestPlatform(real, cfg) { Os = OsKind.Windows, Adapters = [arc] });
        var s = GraphicsAuto.LoadSettings();
        Eq(GraphicsPresets.Current(s)?.Name, "Medium", "first run: preset"); Eq(s.AutoPreset, "Medium", "first run: remembered"); Check(s.AutoPresetReason.Contains("Intel Arc Graphics"), "first run: reason");
        Check(File.Exists(Paths.SettingsFile), "first run: saved");
        Platform.Use(new TestPlatform(real, cfg) { Os = OsKind.Windows, Adapters = [rtx] });
        Eq(GraphicsPresets.Current(GraphicsAuto.LoadSettings())?.Name, "Medium", "second run: another chip changes nothing");
        foreach (var old in new[] { "{}", """{"SettingsVersion":2,"Resolution":1440,"FpsCap":60,"Anisotropy":8}""", """{"SettingsVersion":2,"Resolution":540,"Detail":1,"FpsCap":30}""", "not json" })
        {
            Write(Paths.SettingsFile, old);
            var l = GraphicsAuto.LoadSettings(); var plain = Settings.Load();
            Eq(File.ReadAllText(Paths.SettingsFile), old, $"existing settings: the file is untouched ({old})");
            Eq(System.Text.Json.JsonSerializer.Serialize(l), System.Text.Json.JsonSerializer.Serialize(plain), $"existing settings: loaded as they are ({old})");
            Check(l.AutoPreset == "" && !l.Upscale && l.Rumble && l.UpscaleSharpness == 50 && l.RumbleStrength == 100, $"existing settings: the new options are at their defaults ({old})");
        }
        Write(Paths.SettingsFile, """{"SettingsVersion":2,"Resolution":540,"Detail":1,"FpsCap":30}""");
        Eq(GraphicsPresets.Current(GraphicsAuto.LoadSettings())?.Name, "Low", "existing settings: Low from before the upscaling still reads as Low");
        File.Delete(Paths.SettingsFile);
        Platform.Use(new TestPlatform(real, cfg) { Os = OsKind.Windows, Adapters = [basic] });
        s = GraphicsAuto.LoadSettings();
        Eq(System.Text.Json.JsonSerializer.Serialize(s), System.Text.Json.JsonSerializer.Serialize(new Settings()), "first run: an unknown chip leaves the defaults");
        Platform.Use(new TestPlatform(real, cfg));
        GraphicsPresets.Apply(s, GraphicsPresets.All[0]); GraphicsPresets.Reset(s);
        Eq(System.Text.Json.JsonSerializer.Serialize(s), System.Text.Json.JsonSerializer.Serialize(new Settings()), "presets: reset gives the defaults");

        // Linux: /sys/class/drm (plain folders stand in for its links), names from pci.ids
        var drm = Path.Combine(tmp, "drm");
        void Dev(string card, string file, string text) => Write(Path.Combine(drm, card, "device", file), text + "\n");
        Dev("card0", "vendor", "0x8086"); Dev("card0", "device", "0x7d55"); Dev("card0", "uevent", "DRIVER=i915\nPCI_SLOT_NAME=0000:00:02.0");
        Dev("card1", "vendor", "0x8086"); Dev("card1", "device", "0x56a0"); Dev("card1", "uevent", "DRIVER=xe\nPCI_SLOT_NAME=0000:03:00.0");
        Dev("card2", "vendor", "0x1002"); Dev("card2", "device", "0xabcd"); Dev("card2", "mem_info_vram_total", "536870912"); File.WriteAllBytes(Path.Combine(drm, "card2", "device", "gpu_metrics"), [0x80, 0, 2, 1, 0]);
        Dev("card3", "vendor", "0x1002"); Dev("card3", "device", "0x73ff"); File.WriteAllBytes(Path.Combine(drm, "card3", "device", "gpu_metrics"), [0x80, 0, 1, 3, 0]);
        Dev("card4", "uevent", "DRIVER=msm_dpu"); Dev("card5", "vendor", "0x1af4"); Dev("card0-eDP-1", "vendor", "0x10de");
        var ids = Write(Path.Combine(tmp, "pci.ids"), "# list\n1002  Advanced Micro Devices, Inc. [AMD/ATI]\n\t73ff  Navi 23 [Radeon RX 6600/6600 XT/6600M]\n\t\t1002 0001  A board\n8086  Intel Corporation\n\t56a0  DG2 [Arc A770]\n\t7d55  Meteor Lake-P [Intel Arc Graphics]\n");
        var found = GraphicsAuto.FromSysfs(drm, Path.Combine(tmp, "none.ids"), ids);
        Eq(string.Join(", ", found.Select(GraphicsAuto.DisplayName)), "Intel Arc Graphics, Intel Arc A770, AMD graphics, AMD Radeon RX 6600/6600 XT/6600M, Qualcomm Adreno, unnamed", "linux: names");
        Eq(string.Join(", ", found.Select(GraphicsAuto.Classify)), "IntegratedFast, Dedicated, Integrated, Dedicated, Integrated, Unknown", "linux: kinds");
        Eq(GraphicsAuto.FromSysfs(Path.Combine(tmp, "nothing")).Count, 0, "linux: no /sys/class/drm");
        var mac = GraphicsAuto.FromSystemProfiler("Graphics/Displays:\n\n    Intel UHD Graphics 630:\n\n      Chipset Model: Intel UHD Graphics 630\n      Bus: Built-In\n\n    Radeon Pro 5300M:\n\n      Chipset Model: AMD Radeon Pro 5300M\n");
        Eq(GraphicsAuto.Choose(mac, OsKind.MacOS)?.Chip, "AMD Radeon Pro 5300M", "mac: an Intel Mac's card");
        try { Check(real.GraphicsAdapters() != null, "graphics: this PC's chips can be read"); } catch (Exception e) { Check(false, "graphics: this PC's chips can be read: " + e.Message); }
    }

    // ------------------------------------------------------------------------------------------------------------ battery and power saving
    void PowerTests()
    {
        Check(PowerState.Normal.Note(OsKind.Windows) == null, "power: nothing to say normally");
        Check(new PowerState(true, false).Note(OsKind.Windows)!.Value.title.Contains("battery"), "power: battery note");
        Check(new PowerState(false, true).Note(OsKind.Windows)!.Value.title.Contains("Windows is saving power"), "power: saving note");
        var dir = Path.Combine(tmp, "power"); var none = Path.Combine(tmp, "no-profile");
        void Sup(string name, string file, string text) => Write(Path.Combine(dir, name, file), text + "\n");
        Eq(PowerState.FromSysfs(dir, none), PowerState.Normal, "power: a desktop");
        Sup("hidpp_battery_0", "type", "Battery"); Sup("hidpp_battery_0", "scope", "Device"); Sup("hidpp_battery_0", "status", "Discharging");
        Eq(PowerState.FromSysfs(dir, none), PowerState.Normal, "power: a mouse's battery doesn't count");
        Sup("BAT0", "type", "Battery"); Sup("BAT0", "status", "Discharging"); Sup("AC", "type", "Mains"); Sup("AC", "online", "0");
        Eq(PowerState.FromSysfs(dir, none), new PowerState(true, false), "power: on battery");
        Sup("AC", "online", "1");
        Eq(PowerState.FromSysfs(dir, Write(Path.Combine(tmp, "profile"), "low-power\n")), new PowerState(false, true), "power: plugged in, low-power profile");
        Eq(PowerState.FromPmset("Now drawing from 'Battery Power'\n", " lowpowermode         1\n sleep 1\n"), new PowerState(true, true), "power: a Mac on battery in low power mode");
        Eq(PowerState.FromPmset("Now drawing from 'AC Power'\n", " lowpowermode         0\n"), PowerState.Normal, "power: a Mac plugged in");
        try { Check(real.Power() != null, "power: this PC's state can be read"); } catch (Exception e) { Check(false, "power: this PC's state can be read: " + e.Message); }
    }

    // ------------------------------------------------------------------------------------------------------------ GameRunner
    void GameRunnerTests()
    {
        var s = new Settings { ServerAddress = "" };
        var env = GameRunner.Environment(s, []);
        Eq(env.Keys.OrderBy(k => k).ToArray(), new[] { "MNR_ALLOW_REMIX", "MNR_JOIN_FILE", "MNR_REPLAYS", "MNR_STATUS_FILE", "MNR_TEST_FILE" }, "runner: default environment");
        Eq(env["MNR_STATUS_FILE"], Path.Combine(root, "launcher", "data", "status.json"), "runner: status file for the Discord status");
        s = new Settings { ServerAddress = "", FpsCap = 60, ShowFps = false, Mute = true, DetailedLog = true, UseController = false, Resolution = 1080, Anisotropy = 16, Fxaa = true,
                           UnlockAllTracks = true, AllowRemix = false, ExtraEnvironment = "# comment\r\nMNR_LOW_DETAIL=1\r\n FOO = bar baz \r\n\r\nnoequals" };
        env = GameRunner.Environment(s, []);
        Eq(env["MNR_FPS_CAP"], "60", "runner: fps cap"); Eq(GameRunner.Environment(new Settings { FpsCap = 0 }, [])["MNR_FPS_CAP"], "0", "runner: unlocked fps"); Eq(env["MNR_NO_FPS"], "1", "runner: no fps"); Eq(env["MNR_MUTE"], "1", "runner: mute");
        Eq(env["MNR_GAME_LOG"], "1", "runner: game log"); Eq(env["MNR_SAVEDATA_LOG"], "1", "runner: savedata log");
        Eq(env["MNR_NO_XINPUT"], "1", "runner: controller off");
        Eq(env["MNR_RESOLUTION"], "1080", "runner: resolution"); Eq(env["MNR_ANISO"], "16", "runner: aniso"); Eq(env["MNR_FXAA"], "1", "runner: fxaa");
        Eq(env["MNR_UNLOCK_TRACKS"], "1", "runner: unlock"); Check(!env.ContainsKey("MNR_ALLOW_REMIX"), "runner: remix off");
        Eq(env["MNR_LOW_DETAIL"], "1", "runner: extra environment"); Eq(env["FOO"], "bar baz", "runner: extra environment trimmed");
        Check(!env.ContainsKey("noequals") && !env.ContainsKey("# comment"), "runner: bad extra lines skipped");
        // graphics presets: applying one sets every value it covers, the page reads it back, a change by hand reads as Custom
        foreach (var gp in GraphicsPresets.All)
        {
            var ps = new Settings { ServerAddress = "" }; GraphicsPresets.Apply(ps, gp);
            Eq(GraphicsPresets.Current(ps)?.Name, gp.Name, $"presets: {gp.Name} reads back");
            var pe = GameRunner.Environment(ps, []);
            Eq(pe.GetValueOrDefault("MNR_RESOLUTION"), gp.Resolution == 720 ? null : gp.Resolution.ToString(), $"presets: {gp.Name} resolution");
            Eq(pe.GetValueOrDefault("MNR_LOW_DETAIL"), gp.Detail == 0 ? null : gp.Detail.ToString(), $"presets: {gp.Name} detail");
            Eq(pe.GetValueOrDefault("MNR_GAME_AA"), gp.GameAa ? null : "0", $"presets: {gp.Name} game anti-aliasing");
            Eq(pe.GetValueOrDefault("MNR_UPSCALE"), gp.Upscale ? "1" : null, $"presets: {gp.Name} upscaling");
            ps.Upscale = !ps.Upscale; Eq(GraphicsPresets.Current(ps)?.Name, gp.Name, $"presets: {gp.Name} reads back with the upscaling switched");
            ps.Anisotropy = ps.Anisotropy == 2 ? 4 : 2; Check(GraphicsPresets.Current(ps) == null, $"presets: {gp.Name} changed by hand is Custom");
        }
        // release notes: GitHub's Markdown as runs of text
        string Runs(string n) => string.Concat(ReleaseNotes.Parse(n).Select(r => (r.NewLine ? "/" : "") + (r.Bold ? $"<{r.Text}>" : r.Text)));
        Eq(Runs("Hi.\r\n\r\n**Faster**\n- a **b** c\n"), "Hi.//<Faster>/• a <b> c", "notes: headings, lists and bold");
        Eq(Runs("## Head\n2 ** 3\n[site](https://x.y)"), "<Head>/2 ** 3/site", "notes: # headings, a lone ** and links");
        Eq(Runs(""), "", "notes: none");
        Eq(System.Text.Json.JsonSerializer.Deserialize<Updater.Manifest>("{\"notes\":\"a\"}")!.AllNotes, "a", "manifest: only short notes"); Eq(System.Text.Json.JsonSerializer.Deserialize<Updater.Manifest>("{\"notes\":\"a\",\"notesFull\":\"b\"}")!.AllNotes, "b", "manifest: full notes win");
        Check(GraphicsPresets.Current(new Settings()) == null, "presets: the defaults (30 fps, 720p, full detail) are Custom");
        Eq(GameRunner.Environment(new Settings { Resolution = 540, Detail = 2 }, [])["MNR_LOW_DETAIL"], "2", "runner: detail setting");
        Check(!GameRunner.Environment(new Settings { Resolution = 100 }, []).ContainsKey("MNR_RESOLUTION"), "runner: no resolution below 360");
        Check(!env.ContainsKey("MNR_DYNRES"), "runner: fixed resolution by default"); Eq(GameRunner.Environment(new Settings { DynamicResolution = true }, [])["MNR_DYNRES"], "1", "runner: resolution that adjusts");
        Check(!env.ContainsKey("MNR_ASPECT"), "runner: 16:9 by default"); Eq(GameRunner.Environment(new Settings { ScreenShape = "64:27" }, [])["MNR_ASPECT"], "64:27", "runner: screen shape");
        // sharper upscaling and vibration: only what isn't at its default (the default environment above has none of them)
        string Added(Settings x) => string.Join(" ", GameRunner.Environment(x, []).Where(k => k.Key.StartsWith("MNR_UPSCALE") || k.Key.StartsWith("MNR_RUMBLE")).Select(k => k.Key + "=" + k.Value));
        Eq(Added(new Settings { ServerAddress = "", Upscale = true }), "MNR_UPSCALE=1", "runner: upscaling");
        Eq(Added(new Settings { ServerAddress = "", Upscale = true, UpscaleSharpness = 0 }), "MNR_UPSCALE=1 MNR_UPSCALE_SHARP=0", "runner: upscaling sharpness");
        Eq(Added(new Settings { ServerAddress = "", UpscaleSharpness = 80 }), "", "runner: options of features that are off aren't set");
        Eq(Added(new Settings { ServerAddress = "", Rumble = false, RumbleStrength = 150 }), "MNR_RUMBLE=0", "runner: vibration off");
        Eq(Added(new Settings { ServerAddress = "", RumbleStrength = 900 }), "MNR_RUMBLE_GAIN=200", "runner: vibration strength, at most 200");
        Check(!env.ContainsKey("MNR_INPUT_CONFIG"), "runner: no input config before the Controls page saved one");
        ControlMap.Save(ControlMap.DefaultKeys());
        Eq(GameRunner.Environment(s, [])["MNR_INPUT_CONFIG"], ControlMap.File, "runner: input config once saved");
        s.ServerAddress = "127.0.0.1"; s.ServerHost = " my.host ";
        Eq(GameRunner.Environment(s, [])["MNR_HOSTS"], "my.host=127.0.0.1", "runner: hosts override");
        s.OnlineEnabled = true; s.RacePort = 4000;
        env = GameRunner.Environment(s, []);
        Eq(env["MNR_NET"], "1", "runner: net"); Eq(env["MNR_P2P_PORT"], "4000", "runner: race port"); Eq(env["MNR_NET_LOG"], "1", "runner: net log"); Check(!env.ContainsKey("MNR_NP_ID"), "runner: no sign-in without a user");
        // mods: folders and their patches, in load order
        var m1 = Mk(root, "mods", "one", "x"); Directory.CreateDirectory(Path.Combine(root, "mods", "one")); Write(Path.Combine(root, "mods", "one", "patches.txt"));
        Directory.CreateDirectory(Path.Combine(root, "mods", "two"));
        var mods = new[] { new Mod { Folder = Path.Combine(root, "mods", "one") }, new Mod { Folder = Path.Combine(root, "mods", "two") } };
        env = GameRunner.Environment(s, mods);
        Eq(env["MNR_MODS"], Path.Combine(root, "mods", "one") + ";" + Path.Combine(root, "mods", "two"), "runner: mods, ';' separated on every OS (the game splits on ';')");
        Eq(env["MNR_MOD_PATCHES"], Path.Combine(root, "mods", "one", "patches.txt"), "runner: mod patches");
        _ = m1;

        // exit codes
        Platform.Use(new TestPlatform(real, cfg) { Os = OsKind.Windows, Explain = c => c == 3 ? "Direct3D 11 couldn't start" : null });
        Eq(GameRunner.ExitMeaning(3), "Direct3D 11 couldn't start", "runner: platform explanation");
        Eq(GameRunner.ExitMeaning(-1073741819), "The game stopped with exit code 0xC0000005.", "runner: Windows codes in hex");
        Platform.Use(new TestPlatform(real, cfg) { Os = OsKind.Linux, Explain = c => c == 139 ? "segfault" : null });
        Eq(GameRunner.ExitMeaning(139), "segfault", "runner: Linux explanation"); Eq(GameRunner.ExitMeaning(2), "The game stopped with exit code 2.", "runner: Linux codes in decimal");
        Platform.Use(new TestPlatform(real, cfg));
        if (OperatingSystem.IsLinux()) Check(GameRunner.ExitMeaning(127).Contains("library"), "runner: real Linux platform explains 127");

        // pre-flight
        Check(GameRunner.Problem()!.Contains("isn't installed"), "runner: not installed");
        Write(Paths.GameExe); Check(GameRunner.Problem()!.Contains("EBOOT"), "runner: eboot missing");
        Write(Paths.Eboot); Check(GameRunner.Problem()!.Contains("game files are missing"), "runner: game data missing");
        Directory.CreateDirectory(Paths.GameData);
        Write(Path.Combine(Path.GetDirectoryName(Paths.GameExe)!, "march.txt"), "x86-64-v2 linux O2");
        Eq(GameRunner.Problem(), GameRunner.NotX64Problem(), "runner: a universal build only needs x86-64 (no AVX2 check)");
        Write(Path.Combine(Path.GetDirectoryName(Paths.GameExe)!, "march.txt"), "haswell");
        var cpu = GameRunner.CpuProblem();
        Eq(GameRunner.Problem() is null, cpu is null && GameRunner.NotX64Problem() is null, "runner: an old haswell build checks the CPU");

        if (!OperatingSystem.IsLinux()) return;
        // start a stand-in game (a shell script that isn't executable yet): +x is set, the log goes to logs/last_run.txt, an early exit is explained
        Reset();
        var exe = Write(Paths.GameExe, "#!/bin/sh\necho \"args: $@\"\necho \"cwd: $(pwd)\"\necho \"status: $MNR_STATUS_FILE\"\necho \"boom\" >&2\nexit 127\n");
        File.SetUnixFileMode(exe, UnixFileMode.UserRead | UnixFileMode.UserWrite);
        Write(Paths.Eboot, "elf");
        var early = new ManualResetEventSlim(); string? msg = null;
        void On(string m) { msg = m; early.Set(); }
        GameRunner.EarlyExit += On;
        try
        {
            var p = GameRunner.Start(new Settings { ServerAddress = "" }, []);
            Check(p.WaitForExit(10000), "runner: the stand-in game ran");
            Check(early.Wait(10000), "runner: early exit raised; log: " + (File.Exists(Path.Combine(Paths.LogsDir, "last_run.txt")) ? File.ReadAllText(Path.Combine(Paths.LogsDir, "last_run.txt")) : "none") + " exited " + p.HasExited);
            Check((File.GetUnixFileMode(exe) & UnixFileMode.UserExecute) != 0, "runner: made the game executable");
            Eq(p.ExitCode, 127, "runner: exit code");
            var log = File.ReadAllText(Path.Combine(Paths.LogsDir, "last_run.txt"));
            Check(log.Contains($"args: {Paths.Eboot} --boot"), "runner: arguments (EBOOT path, --boot): " + log.Replace("\n", "|"));
            Check(log.Contains("cwd: " + Paths.ReDir), "runner: working directory is re/"); Check(log.Contains("status: " + GameStatus.File), "runner: environment passed");
            Check(log.Contains("boom"), "runner: stderr in the log too");
            Check(msg != null && msg.Contains("library") && msg.Contains("Last lines of") && msg.Contains("args:"), "runner: early exit message explains and shows the log: " + msg);
        }
        finally { GameRunner.EarlyExit -= On; }
    }

    // ------------------------------------------------------------------------------------------------------------ GameSetup
    static byte[] Sfo(string titleId)
    {
        var key = "TITLE_ID\0"u8.ToArray(); var val = Encoding.UTF8.GetBytes(titleId + "\0");
        var b = new List<byte> { 0, (byte)'P', (byte)'S', (byte)'F', 1, 1, 0, 0 };
        int keys = 0x14 + 16;
        b.AddRange(BitConverter.GetBytes(keys)); b.AddRange(BitConverter.GetBytes(keys + key.Length)); b.AddRange(BitConverter.GetBytes(1));
        b.AddRange(BitConverter.GetBytes((ushort)0)); b.AddRange(BitConverter.GetBytes((ushort)0x0204));
        b.AddRange(BitConverter.GetBytes(val.Length)); b.AddRange(BitConverter.GetBytes(val.Length)); b.AddRange(BitConverter.GetBytes(0));
        b.AddRange(key); b.AddRange(val);
        return b.ToArray();
    }

    /// <summary>GameSetup.BuildOutdated: the game is older than the source installed now (an update that wasn't rebuilt).</summary>
    void BuildOutdatedTests()
    {
        var rec = Path.Combine(root, "re", "recomp");
        Write(Path.Combine(rec, "build.py")); Write(Path.Combine(rec, "ppu2c.py")); var host = Write(Path.Combine(rec, "host.c"), "old");
        Check(!GameSetup.BuildOutdated(), "outdated: not built yet");
        var exe = Write(Paths.GameExe);
        var stamp = Path.Combine(Path.GetDirectoryName(Paths.GameExe)!, "built_from.sha256");
        var t0 = DateTime.UtcNow.AddHours(-1);
        foreach (var f in Directory.GetFiles(rec)) File.SetLastWriteTimeUtc(f, t0);
        File.SetLastWriteTimeUtc(exe, t0.AddMinutes(5));
        Check(!GameSetup.BuildOutdated(), "outdated: built after its source (no record)");
        Check(File.Exists(stamp), "outdated: the record is made for a build from before records");
        File.WriteAllText(host, "new");
        Check(GameSetup.BuildOutdated(), "outdated: source changed since the recorded build");
        File.WriteAllText(stamp, GameSetup.SourceFingerprint());
        Check(!GameSetup.BuildOutdated(), "outdated: record matches");
        File.Delete(stamp);
        File.SetLastWriteTimeUtc(host, t0.AddMinutes(10));
        Check(GameSetup.BuildOutdated(), "outdated: no record, source newer than the exe");
        Check(!File.Exists(stamp), "outdated: no record written for an outdated build");
    }

    void GameSetupTests()
    {
        Eq(GameSetup.ToolsDir, Path.Combine(root, "tools"), "setup: tools dir");
        Check(!GameSetup.DiscDone && !GameSetup.UpdateDone && !GameSetup.BuildDone && !GameSetup.Complete, "setup: nothing done");
        Check(GameSetup.FreeBytes() > 0, "setup: free bytes");
        Check(GameSetup.CheckTools().Items.Count > 0, "setup: tools report");
        // a disc dump folder in lower case (as a tool that lower-cases names leaves it)
        var dump = Path.Combine(tmp, "dump");
        Write(Path.Combine(dump, "ps3_game", "param.sfo")); File.WriteAllBytes(Path.Combine(dump, "ps3_game", "param.sfo"), Sfo("BCUS98167"));
        File.WriteAllBytes(Mk(dump, "ps3_game", "usrdir", "eboot.bin"), "SCEx"u8.ToArray());
        Write(Path.Combine(dump, "ps3_game", "usrdir", "data", "rom", "x.bin"), "data");
        Write(Path.Combine(dump, "other", "ignored.txt"));
        var lines = new List<string>();
        GameSetup.InstallDisc(dump, (t, f) => lines.Add(t), CancellationToken.None).GetAwaiter().GetResult();
        Check(GameSetup.DiscDone, "setup: a lower-case disc folder is installed and found");
        Check(PathCase.FileExists(Path.Combine(Paths.GameData, "USRDIR", "DATA", "ROM", "X.BIN")), "setup: its files copied");
        Check(!Directory.Exists(Path.Combine(root, "extracted", "other")), "setup: only the disc's folders copied");
        Check(lines.Last().Contains("copied") || lines.Last().Contains("already"), "setup: reports");
        // the folder given as the PS3_GAME folder itself
        Reset();
        var dump2 = Path.Combine(tmp, "dump2");
        File.WriteAllBytes(Mk(dump2, "PS3_GAME", "PARAM.SFO"), Sfo("BCES00000"));
        File.WriteAllBytes(Mk(dump2, "PS3_GAME", "USRDIR", "EBOOT.BIN"), "SCEx"u8.ToArray());
        try { GameSetup.InstallDisc(Path.Combine(dump2, "PS3_GAME"), (_, _) => { }, CancellationToken.None).GetAwaiter().GetResult(); Check(false, "setup: wrong game should throw"); }
        catch (InvalidDataException e) { Check(e.Message.Contains("BCES00000"), "setup: wrong disc named: " + e.Message); }
        Eq(GameSetup.EditionOf("BCES00701")?.UpdatePrefix, "EP9000-BCES00701_00-MODNATIONKART002", "setup: the second European disc");
        Eq(GameSetup.EditionList, "the US disc (BCUS98167) or a European disc (BCES00764 or BCES00701)", "setup: the disc list for messages");
        // the game language list: text files on the disc or in the update, any case, in the runtime's order
        var loc1 = Path.Combine(tmp, "lang", "disc"); var loc2 = Path.Combine(tmp, "lang", "upd");
        foreach (var n in new[] { "ENGLISH.XML", "FONTDEFINITION.XML", "SPANISH.XML", "French.xml", "GERMAN.TXT" }) File.WriteAllText(Mk(loc1, n), "");
        File.WriteAllText(Mk(loc2, "PORTUGUESE.XML"), "");
        Eq(GameLanguages.Find(loc1, loc2, Path.Combine(tmp, "lang", "none")).Select(l => l.Value).ToArray(), new[] { "french", "spanish", "portuguese" }, "languages: found");
        try { GameSetup.InstallDisc(Path.Combine(tmp, "nope"), (_, _) => { }, CancellationToken.None).GetAwaiter().GetResult(); Check(false, "setup: missing source should throw"); }
        catch (FileNotFoundException) { Check(true, "setup: missing source"); }
        // update / build / voice
        Write(Paths.Eboot); Write(Path.Combine(Paths.InstalledUsrdir, "eboot.bin"));
        Check(GameSetup.UpdateDone, "setup: update found (any case)");
        Write(Paths.GameExe); Check(GameSetup.BuildDone, "setup: build done");
        Check(!GameSetup.VoiceReady, "setup: voice not ready");
        var pup = Path.Combine(tmp, "PS3UPDAT.PUP"); File.WriteAllBytes(pup, "SCEUFxxxx"u8.ToArray());
        GameSetup.UseSystemUpdate(pup);
        Check(GameSetup.VoiceReady && File.Exists(Path.Combine(root, "firmware", "PS3UPDAT.PUP")), "setup: system update copied");
        File.WriteAllBytes(pup, "NOTAPUPFILE"u8.ToArray());
        try { GameSetup.UseSystemUpdate(pup); Check(false, "setup: not a PUP should throw"); } catch (InvalidDataException) { Check(true, "setup: not a PUP"); }
        if (OperatingSystem.IsLinux())
        {   // with everything present EnsureTools is silent (with something missing it downloads the build kit or throws the
            // report: not run in a test, which would download)
            var rep = GameSetup.CheckTools();
            if (rep.ReadyToBuild)
            try { GameSetup.EnsureTools((_, _) => { }, CancellationToken.None).GetAwaiter().GetResult(); Check(rep.ReadyToBuild, "setup: EnsureTools passes only when the toolchain is ready"); }
            catch (ToolchainMissingException e) { Check(!rep.ReadyToBuild && e.Report.Missing.Any(), "setup: EnsureTools throws the report when something is missing"); }
        }
    }

    // ------------------------------------------------------------------------------------------------------------ thumbnails, installer
    static byte[] Png(int w, int h, SKColor c, SKEncodedImageFormat fmt = SKEncodedImageFormat.Png)
    {
        using var bmp = new SKBitmap(w, h); bmp.Erase(c);
        using var img = SKImage.FromBitmap(bmp); using var d = img.Encode(fmt, 90);
        return d.ToArray();
    }
    static (int w, int h) Decoded(string file) { using var b = SKBitmap.Decode(file); return (b.Width, b.Height); }

    static byte[] Cmd(uint id, string name, uint type = 2)
    {
        var c = new byte[0xB8];
        c[0] = 0xBF; c[1] = 0xDB; c[2] = 0x1A; c[3] = 0xCD;
        Encoding.Latin1.GetBytes(name).CopyTo(c, 0x2C);
        for (int i = 0; i < 4; i++) { c[0x60 + i] = (byte)(id >> (24 - 8 * i)); c[0x84 + i] = (byte)(type >> (24 - 8 * i)); }
        return c;
    }
    static byte[] Cth(byte[] cmd)
    {
        var body = Encoding.ASCII.GetBytes("QCMPxxxxxxxxxxxxxxxx");
        var d = new List<byte> { (byte)'C', (byte)'T', (byte)'H', 1 };
        foreach (var n in new[] { body.Length, cmd.Length }) d.AddRange(new[] { (byte)(n >> 24), (byte)(n >> 16), (byte)(n >> 8), (byte)n });
        d.AddRange(body); d.AddRange(cmd);
        return d.ToArray();
    }

    void ThumbnailAndInstallerTests()
    {
        // 128x128 PNG out, whatever came in
        var big = Path.Combine(tmp, "big.png"); File.WriteAllBytes(big, Png(300, 200, SKColors.Orange));
        var small = Path.Combine(tmp, "small.png");
        CreationInstaller.WriteSmallFrom(big, small);
        Eq(CreationInstaller.PngSize(small), (128, 128), "thumb: 300x200 becomes 128x128 (PNG header)"); Eq(Decoded(small), (128, 128), "thumb: decodes as 128x128");
        using (var b = SKBitmap.Decode(small)) { var px = b.GetPixel(64, 64); Check(px.Red > 200 && px.Green > 100 && px.Green < 200 && px.Blue < 60 && px.Alpha == 255, $"thumb: colours kept ({px})"); }
        File.WriteAllBytes(big, Png(64, 64, SKColors.Blue)); CreationInstaller.WriteSmallFrom(big, small);
        Eq(CreationInstaller.PngSize(small), (128, 128), "thumb: 64x64 is enlarged to 128x128");
        File.WriteAllBytes(big, Png(128, 128, SKColors.Green)); CreationInstaller.WriteSmallFrom(big, small);
        Eq(CreationInstaller.PngSize(small), (128, 128), "thumb: 128x128 stays");
        File.WriteAllBytes(big, Png(200, 100, SKColors.Red, SKEncodedImageFormat.Jpeg)); CreationInstaller.WriteSmallFrom(big, small);
        Eq(CreationInstaller.PngSize(small), (128, 128), "thumb: a JPEG is read too");
        File.WriteAllText(big, "not a picture");
        try { CreationInstaller.WriteSmallFrom(big, small); Check(false, "thumb: garbage should throw"); } catch (InvalidDataException) { Check(true, "thumb: garbage throws"); }
        Eq(CreationInstaller.PngSize(big), (0, 0), "thumb: PngSize of a non-PNG"); Eq(CreationInstaller.PngSize(Path.Combine(tmp, "missing.png")), (0, 0), "thumb: PngSize of a missing file");

        // own tracks: a preview larger than the server takes is cut to the game's size, everything else is left alone
        var tracks = Path.Combine(Paths.CreationsData, "LOCAL", "TRACK"); Directory.CreateDirectory(tracks);
        string wide = Path.Combine(tracks, "00001580_WIDE.PNG"), right = Path.Combine(tracks, "00001581_RIGHT.png"), bad = Path.Combine(tracks, "00001582_BAD.PNG"), little = Path.Combine(tracks, "00001580_WIDE_SMALL.PNG");
        using (var b = new SKBitmap(640, 360))
        {   // red, the middle square blue
            b.Erase(SKColors.Red); b.Erase(SKColors.Blue, SKRectI.Create(140, 0, 360, 360));
            using var i = SKImage.FromBitmap(b); using var d = i.Encode(SKEncodedImageFormat.Png, 100); File.WriteAllBytes(wide, d.ToArray());
        }
        File.WriteAllBytes(right, Png(256, 256, SKColors.Green)); File.WriteAllBytes(little, Png(128, 128, SKColors.Green)); File.WriteAllText(bad, "not a picture");
        var before = File.ReadAllBytes(right);
        Eq(CreationInstaller.FixLargePreviews(), 1, "preview: the 640x360 one is fixed"); Eq(Decoded(wide), (256, 256), "preview: now 256x256");
        using (var b = SKBitmap.Decode(wide)) Check(b.GetPixel(3, 128).Blue > 200 && b.GetPixel(252, 128).Blue > 200 && b.GetPixel(3, 128).Red < 60, "preview: cut from the middle, not squeezed");
        Check(File.ReadAllBytes(right).SequenceEqual(before) && File.ReadAllText(bad) == "not a picture" && Decoded(little) == (128, 128), "preview: the others are left as they were");
        Eq(CreationInstaller.FixLargePreviews(), 0, "preview: nothing left to fix"); Eq(Directory.GetFiles(tracks, "*.new").Length, 0, "preview: no leftovers");
        foreach (var f in new[] { wide, right, bad, little }) File.Delete(f);

        // parsing
        var cmd = Cmd(0x1661, "WildDuck");
        var p = CreationInstaller.Parse(Cth(cmd));
        Eq(p.LocalId, 0x1661u, "installer: id"); Eq(p.Name, "WildDuck", "installer: name");
        try { CreationInstaller.Parse([1, 2, 3]); Check(false, "installer: junk should throw"); } catch (InvalidDataException) { Check(true, "installer: junk throws"); }
        Eq(CreationInstaller.Folder("KART"), "VEHICLE", "installer: kart folder");

        // install a download: the game's files appear, the small picture is 128x128
        var dl = Path.Combine(tmp, "dl"); Directory.CreateDirectory(dl);
        File.WriteAllBytes(Path.Combine(dl, "data.bin"), Cth(cmd)); File.WriteAllBytes(Path.Combine(dl, "preview.png"), Png(300, 200, SKColors.Purple));
        File.WriteAllBytes(Path.Combine(dl, "preview_small.png"), Png(64, 64, SKColors.Purple));
        var rc = new RemoteCreation { Id = 1234, Type = "CHARACTER", Name = "Wild: Duck" };
        var stem = CreationInstaller.Install(rc, dl);
        var dir = Path.Combine(Paths.CreationsData, "LOCAL", "CHARACTER");
        Eq(stem, Path.Combine(dir, "00001661_WildDuck"), "installer: stem named by the .CMD's id and name");
        Eq(Names(dir), new[] { "00001661_WildDuck.CMD", "00001661_WildDuck.PNG", "00001661_WildDuck.SAV", "00001661_WildDuck_SMALL.PNG" }, "installer: files written");
        Eq(CreationInstaller.PngSize(stem + "_SMALL.PNG"), (128, 128), "installer: _SMALL.PNG is 128x128"); Eq(Decoded(stem + ".PNG"), (300, 200), "installer: the big picture is kept");
        Eq(CreationInstaller.Installed(rc), stem, "installer: installed");
        // the game renames creations in lower case: still found, checked, replaced and removed
        foreach (var f in Directory.GetFiles(dir)) File.Move(f, Path.Combine(dir, Path.GetFileName(f).Replace("00001661_WildDuck", "00001661_wildduck").Replace(".CMD", ".cmd").Replace(".SAV", ".sav").Replace(".PNG", ".png")));
        Eq(CreationInstaller.Installed(rc), stem, "installer: installed in other case");
        var report = CreationInstaller.Check();
        Check(report[0].Contains("Checked 1 creation") && report[0].Contains("Everything is in order") || !PathCase.CaseSensitive, "installer: check finds lower-case files: " + string.Join(" | ", report));
        stem = CreationInstaller.Install(rc, dl);
        Eq(Names(dir).Length, 4, "installer: re-install replaces the lower-case files instead of doubling them: " + string.Join(",", Names(dir)));
        CreationInstaller.Remove(rc);
        Eq(Names(dir).Length, 0, "installer: remove deletes every file"); Eq(CreationInstaller.Installed(rc), null, "installer: not installed after remove");
        // another creation with the same id
        Write(Path.Combine(dir, "00001661_Other.cmd"));
        try { CreationInstaller.Install(rc, dl); Check(false, "installer: same id should throw"); } catch (IOException e) { Check(e.Message.Contains("already uses"), "installer: same id refused (found in lower case)"); }
        File.Delete(Path.Combine(dir, "00001661_Other.cmd"));

        // 64x64 thumbnails from old launchers are redone; a cut name is renamed
        stem = CreationInstaller.Install(rc, dl);
        File.WriteAllBytes(stem + "_SMALL.PNG", Png(64, 64, SKColors.Gray));
        Eq(CreationInstaller.FixSmallThumbnails(), 1, "installer: old 64x64 thumbnail redone"); Eq(CreationInstaller.PngSize(stem + "_SMALL.PNG"), (128, 128), "installer: now 128x128");
        Eq(CreationInstaller.FixSmallThumbnails(), 0, "installer: nothing left to fix");
        Eq(CreationInstaller.FixCutNames(), 0, "installer: no cut names");
        File.WriteAllBytes(Path.Combine(dl, "data.bin"), Cth(Cmd(0x1661, "WildDuckLonger")));
        // (an index entry whose files carry a shorter name than the .CMD says)
        foreach (var f in Directory.GetFiles(dir)) File.Move(f, f.Replace("WildDuck", "WildDu"));
        var ixFile = Path.Combine(Paths.LauncherData, "installed.json"); File.WriteAllText(ixFile, File.ReadAllText(ixFile).Replace("WildDuck", "WildDu"));
        File.WriteAllBytes(Path.Combine(dir, "00001661_WildDu.CMD"), Cmd(0x1661, "WildDuckLonger"));
        Eq(CreationInstaller.FixCutNames(), 1, "installer: a cut name is renamed"); Check(File.Exists(Path.Combine(dir, "00001661_WildDuckLonger.SAV")), "installer: renamed files");
        File.Delete(Path.Combine(dir, "00001661_WildDuckLonger.CMD"));
        Check(CreationInstaller.Check().Any(n => n.Contains("the creation's info") || n.Contains("missing") || n.Contains("Checked")), "installer: check runs on damaged files");
        Eq(CreationInstaller.UndoRemixPatches(), 0, "installer: no remix patches");
        Eq(CreationInstaller.OldInstalls().Count, 0, "installer: no old installs (their .CMD is gone)");
    }

    // ------------------------------------------------------------------------------------------------------------ CreationStore
    void CreationStoreTests()
    {
        var dir = Path.Combine(Paths.CreationsData, "LOCAL", "CHARACTER");
        Directory.CreateDirectory(dir);
        File.WriteAllBytes(Path.Combine(dir, "00001661_WildDuck.sav"), new byte[100]); File.WriteAllBytes(Path.Combine(dir, "00001661_WildDuck.cmd"), Cmd(0x1661, "WildDuck"));
        File.WriteAllBytes(Path.Combine(dir, "00001661_WildDuck.png"), Png(20, 20, SKColors.Red)); File.WriteAllBytes(Path.Combine(dir, "00001661_WildDuck_SMALL.PNG"), Png(10, 10, SKColors.Red));
        Write(Path.Combine(Paths.CreationsData, "DOWNLOAD", "VEHICLE", "00002000_Kart.SAV"));
        var list = CreationStore.Scan();
        Eq(list.Count, 2, "store: two creations");
        var c = list.Single(x => x.Name == "00001661_WildDuck");
        Eq(c.Source, "Mine", "store: source"); Eq(c.Kind, "Character", "store: kind"); Eq(c.Files.Count, 4, "store: files grouped (lower and upper case together)");
        Check(c.Thumbnail != null && c.Thumbnail.EndsWith(".png"), "store: thumbnail is the biggest PNG"); Check(c.Summary.Contains("Mine Character"), "store: summary");
        Eq(list.Single(x => x.Name == "00002000_Kart").Source, "Downloaded", "store: downloaded source (path classification)");
        // export, collisions, import (including a folder spelled differently and an escape attempt)
        var arch = Path.Combine(tmp, "wild.mnrcreation");
        CreationStore.Export(c, arch, "me", "a duck");
        var man = CreationStore.ReadManifest(arch);
        Eq(man.Name, "00001661_WildDuck", "store: manifest name"); Eq(man.Author, "me", "store: manifest author"); Check(man.Files.All(f => !f.Contains('\\')), "store: manifest files use /");
        Eq(CreationStore.Collisions(arch).Count, 4, "store: every file collides with the installed ones");
        Directory.Delete(Path.Combine(Paths.CreationsData, "LOCAL"), true);
        Eq(CreationStore.Collisions(arch).Count, 0, "store: no collisions once removed");
        CreationStore.Import(arch);
        Eq(Names(dir).Length, 4, "store: imported");
        using (var z = ZipFile.Open(arch, ZipArchiveMode.Update))
        {
            void Add(string name) { using var w = new StreamWriter(z.CreateEntry(name).Open()); w.Write("x"); }
            Add("files/../../../evil.txt");
            Add("files/1/data/local/character/Other.SAV");   // another spelling of the same folders
        }
        CreationStore.Import(arch);
        Check(!File.Exists(Path.Combine(tmp, "evil.txt")) && !File.Exists(Path.Combine(root, "evil.txt")) && !File.Exists(Path.Combine(root, "hdd0", "evil.txt")), "store: no ../ escape");
        Check(File.Exists(Path.Combine(dir, "Other.SAV")) || !PathCase.CaseSensitive, "store: files go into the folders that exist, whatever their case");
        Check(!PathCase.CaseSensitive || !Directory.Exists(Path.Combine(Paths.CreationsDir, "1", "data")), "store: no second 'data' folder");   // (Windows: 'data' is 'DATA')
        File.WriteAllText(arch + ".bad", "x");
        try { CreationStore.ReadManifest(arch + ".bad"); Check(false, "store: not a zip should throw"); } catch (Exception) { Check(true, "store: not an archive throws"); }
    }

    // ------------------------------------------------------------------------------------------------------------ CreationLibrary
    /// <summary>A whole .CMD as the game writes one: the strings, the data's checksum and its own.</summary>
    static byte[] FullCmd(uint id, string name, string creator, uint type, uint state, byte[] data)
    {
        var c = new byte[0xB8]; Cmd(id, name, type).CopyTo(c, 0); c[0x8B] = (byte)state;
        var crc = CreationDownload.Crc64(data); for (int i = 0; i < 8; i++) c[0x50 + i] = (byte)(crc >> (56 - 8 * i));
        return CreationDownload.Rebuild(c.Concat(Encoding.Latin1.GetBytes(name + "\0")).Select((b, i) => i == 0x9B ? (byte)(0xB8 - 0x98) : b).ToArray(),
            new Dictionary<string, string> { ["id"] = id.ToString(), ["username"] = creator }, state);
    }
    void DlcListTests()
    {
        var usr = Path.Combine(Paths.Root, "dlctest"); var data = Path.Combine(usr, "DATA"); var disc = Path.Combine(Paths.Root, "dlcdisc");
        void Put(string root, string rel, string text) { var f = Path.Combine(root, rel); Directory.CreateDirectory(Path.GetDirectoryName(f)!); File.WriteAllText(f, text); }
        Eq(DlcList.Read(usr, [data, disc]).Licenses, 0, "no DLC folder: nothing");
        Eq(DlcList.Key("123456789"), 0x0376E6E7u, "the key is CRC-32/MPEG-2");
        Eq(DlcList.Key("drm_a"), DlcList.Key("DRM_A"), "in capitals");
        string Lic(params uint[] k) => "<DRMItem>" + string.Concat(k.Select(x => $"<DRMKey>{x}</DRMKey>")) + "</DRMItem>";
        Put(usr, "DRM-1.EDAT", Lic(DlcList.Key("DRM_KART_A"), DlcList.Key("DRM_CHAR_A"), 77)); Put(usr, "DRM-2.EDAT", Lic(0xABCD, 0x1234)); Put(usr, "DRM-3.EDAT", Lic(99)); Put(usr, "DRM-4.EDAT", "\0encrypted");
        Put(data, "FE_KART/CONFIG/KARTPREMADES.XML", "<Item name=\"KartA\" id=\"1\" DRMKey=\"DRM_KART_A\"/><Item name=\"KartB\" DRMKey=\"DRM_KART_B\"/><!--<Item name=\"Old\" DRMKey=\"DRM_KART_A\"/>-->");
        Put(disc, "FE_KART/CONFIG/CHARACTERPREMADES.XML", "<Item name=\"CharA\" DRMKey=\"DRM_CHAR_A\"/>");
        Put(disc, "FE_KART/CONFIG/KARTPREMADES.XML", "<Item name=\"Wrong\" DRMKey=\"DRM_KART_A\"/>");
        Put(data, "WORLD/THEMEDEFS.XML", "<ThemeDef Name=\"Ice World\"\n Number=\"6\"\n DrmKey=\"0000abcd\"/><ThemeDef Name=\"Pirates\" Number=\"33\" LocalizedName=\"$THEME_P\" DrmKey=\"1234\"/><ThemeDef Name=\"Not mine\" Number=\"9\" DrmKey=\"5\"/>");
        Put(data, "LOCALIZATION/ENGLISH.XML", "<entry key=\"karta\" value=\"Tom &amp; Jerry's Kart\" /><entry key=\"DLC_WINTER_TITLE\" value=\"Winter Pack\" />");
        var d = DlcList.Read(usr, [data, disc]);
        Eq(string.Join("|", d.Karts), "Tom & Jerry's Kart", "the update's file wins, names from the game's text, old lines left out");
        Eq(string.Join("|", d.Characters), "CharA", "the disc's file where the update has none; its own name without a text");
        Eq(string.Join("|", d.Packs), "Winter Pack|Pirates", "track packs");
        Eq((d.Licenses, d.Other), (4, 2), "licenses, and those that name nothing");
    }
    void CreationLibraryTests()
    {
        var data = Paths.CreationsData; var body = new byte[64];
        string Make(string area, string folder, uint id, string name, string by, uint type, uint state, bool withData = true)
        {
            var dir = Path.Combine(data, area, folder); Directory.CreateDirectory(dir);
            var stem = Path.Combine(dir, $"{id:X8}_{name.Replace(" ", "").ToUpperInvariant()}");
            File.WriteAllBytes(stem + ".CMD", FullCmd(id, name, by, type, state, body));
            if (withData) File.WriteAllBytes(stem + (type == 1 ? ".TRK" : ".SAV"), body);
            File.WriteAllBytes(stem + ".PNG", Png(20, 20, SKColors.Red)); File.WriteAllBytes(stem + "_SMALL.PNG", Png(10, 10, SKColors.Red));
            return stem;
        }
        List<LibraryItem> Scan() => CreationLibrary.Scan(["Me"]);
        LibraryItem Get(string name) => Scan().Single(c => c.Name == name);

        var duck = Make("LOCAL", "CHARACTER", 5000, "Wild Duck", "Me", 2, 0);
        Make("LOCAL", "TRACK", 5001, "My Track", "Me", 1, 0); Make("UPLOAD", "TRACK", 20000, "My Track", "Me", 1, 2, withData: false);
        Make("LOCAL", "VEHICLE", 5002, "Remix", "Someone", 0, 0); Make("DOWNLOAD", "VEHICLE", 30000, "Kart", "Other", 0, 3);
        Write(Path.Combine(data, "CACHE", "AVATARS", "PLAYER_0_PRIMARY.PNG"));
        var all = Scan();
        Eq(string.Join(",", all.Select(c => c.Name).Order(StringComparer.Ordinal)), "Kart,My Track,Remix,Wild Duck", "library: four creations, no racer pictures");
        var d = Get("Wild Duck"); Check(d is { Kind: "Character", Mine: true, On: true, Creator: "Me", Files.Count: 4 } && d.Problems.Count == 0, "library: a creation: " + string.Join(" ", d.Problems));
        Check(Get("My Track") is { Shared: true, Mine: true, Files.Count: 7, EditorTrack: "mine-5001" }, "library: a shared track and its listing are one"); Check(!Get("Remix").Mine && !Get("Kart").Mine, "library: others' creations");
        Check(CreationLibrary.Scan([]).Single(c => c.Name == "Remix").Mine, "library: without an account the local ones are the player's");
        CreationLibrary.SetMine([Get("Remix")], true); Check(Get("Remix").Mine, "library: marked as made by me");
        // off and on
        foreach (var n in new[] { "Wild Duck", "My Track", "Kart" }) CreationLibrary.SetOn(Get(n), false);
        Eq(Directory.GetFiles(Path.Combine(data, "LOCAL"), "*", SearchOption.AllDirectories).Length + Directory.GetFiles(Path.Combine(data, "UPLOAD"), "*", SearchOption.AllDirectories).Length, 4, "library: off: only the remix is left for the game");
        Check(Get("My Track") is { On: false, Shared: true, EditorTrack: null } && Get("Wild Duck") is { On: false, Mine: true }, "library: off ones are still listed");
        Eq(CreationLibrary.FreeId(), 5003u, "library: numbers of turned off creations aren't free");
        CreationLibrary.SetOn(Get("My Track"), true); Check(Get("My Track") is { On: true, Files.Count: 7 }, "library: on again, with its listing");
        // the game gave the number to a new creation meanwhile
        Make("LOCAL", "CHARACTER", 5000, "New One", "Me", 2, 0);
        CreationLibrary.SetOn(Get("Wild Duck"), true);
        var back = Get("Wild Duck"); Check(back is { On: true, Id: 5003, Files.Count: 4 } && back.Problems.Count == 0 && Get("New One").Id == 5000, "library: a taken number: back under a free one");
        Check(CreationDownload.Valid(File.ReadAllBytes(back.Stem + ".CMD"), body), "library: and signed again");
        // downloaded again while off: the live one stays, the other isn't lost
        Make("DOWNLOAD", "VEHICLE", 30000, "Kart", "Other", 0, 3);
        CreationLibrary.SetOn(Scan().Single(c => c is { Name: "Kart", On: false }), true);
        Check(Get("Kart").On, "library: one kart"); Eq(CreationLibrary.Deleted().Count, 1, "library: the other copy is in Recently deleted");
        CreationLibrary.DeleteForGood(CreationLibrary.Deleted().Single()); Eq(CreationLibrary.Deleted().Count, 0, "library: deleted for good"); Eq(Directory.GetDirectories(CreationLibrary.BinDir).Length, 0, "library: no empty folders left");
        // delete and restore, also of one that is off
        CreationLibrary.Delete(Get("My Track")); Check(!Scan().Any(c => c.Name == "My Track") && CreationLibrary.Deleted().Single() is { Name: "My Track", Files.Count: 7 }, "library: deleted with its listing");
        Check((DateTime.Now - CreationLibrary.Deleted().Single().Deleted).TotalMinutes < 1, "library: when it was deleted"); Check(CreationLibrary.SetAsideIds().Contains(5001u), "library: a deleted one keeps its number");
        CreationLibrary.Restore(CreationLibrary.Deleted().Single()); Check(Get("My Track") is { On: true, Files.Count: 7 }, "library: restored");
        CreationLibrary.SetOn(Get("Kart"), false); CreationLibrary.Delete(Get("Kart")); CreationLibrary.Restore(CreationLibrary.Deleted().Single()); Check(Get("Kart").On, "library: one that was off comes back on");
        // names that start the same
        Make("LOCAL", "TRACK", 5010, "G", "Me", 1, 0); File.Move(Path.Combine(data, "LOCAL", "TRACK", "00001392_G.TRK"), Path.Combine(data, "LOCAL", "TRACK", "00001392_GF.TRK"));
        Check(Get("G").Files.Count == 3 && Get("G").Problems.Any(p => p.Contains(".TRK")), "library: G's files aren't GF's, and its track is missing");
        CreationLibrary.Delete(Get("G")); Check(File.Exists(Path.Combine(data, "LOCAL", "TRACK", "00001392_GF.TRK")), "library: GF stays");
        // problems
        var kart = Get("Kart"); CreationLibrary.CheckContents([kart]); Eq(kart.Problems.Count, 0, "library: contents in order");
        File.WriteAllBytes(kart.Stem + ".SAV", new byte[65]); kart = Get("Kart"); CreationLibrary.CheckContents([kart]); Check(kart.Problems.Single().Contains("checksum"), "library: changed contents are found");
        // export (an off one too) and import: a taken number gets a free one
        var arch = Path.Combine(tmp, "lib.mnrcreation");
        CreationLibrary.SetOn(Get("Wild Duck"), false); CreationLibrary.Export(Get("Wild Duck"), arch, "Me", "a duck");
        var man = CreationStore.ReadManifest(arch); Check(man.Files.Count == 4 && man.Files.All(f => f.StartsWith("1/DATA/LOCAL/")), "library: exported where the game keeps it: " + man.Files[0]);
        Make("LOCAL", "CHARACTER", 5003, "Fresh", "Me", 2, 0);
        CreationStore.Import(arch); var ducks = Scan().Where(c => c.Name == "Wild Duck").ToList();
        Check(ducks.Single(c => c.On) is { Id: 5004 } && Get("Fresh").Id == 5003, "library: an import with a taken number gets a free one: " + string.Join(",", ducks.Select(c => c.Id)));
        CreationLibrary.Export(Get("My Track"), arch, "Me", ""); Eq(CreationStore.ReadManifest(arch).Files.Count, 4, "library: a shared track is exported without its listing");
        // from racing online
        foreach (var (id, name, type) in new[] { (0x10u, "Racer Kart", 0), (0x11u, "Race Track", 1), (0x12u, "Racer", 2) })
        {
            var h = new byte[1708]; Encoding.Latin1.GetBytes(name).CopyTo(h, 680); Encoding.Latin1.GetBytes("Other").CopyTo(h, 948); h[1207] = (byte)type;
            foreach (var x in new[] { "HEADERS", "CREATIONS", "THUMBNAILS" }) Directory.CreateDirectory(Path.Combine(data, "CACHE", x));
            File.WriteAllBytes(Path.Combine(data, "CACHE", "HEADERS", $"{id:X8}.CRH"), h); Write(Path.Combine(data, "CACHE", "CREATIONS", $"{id:X8}.CRB")); Write(Path.Combine(data, "CACHE", "THUMBNAILS", $"{id:X8}_SMALL.PNG"));
        }
        Make("REMOTE", "TRACK", 0x11, "Race Track", "Other", 1, 5); Make("REMOTE", "TRACK", 0x13, "Only Here", "Other", 1, 5);
        var race = CreationLibrary.FromRacing();
        Eq(string.Join(",", race.Select(c => $"{c.Kind}:{c.Name}:{c.Creator}:{c.Files.Count}").Order(StringComparer.Ordinal)), "Character:Racer:Other:3,Kart:Racer Kart:Other:3,Track:Only Here:Other:4,Track:Race Track:Other:7", "library: from racing");
        Check(!Scan().Any(c => c.Name is "Racer" or "Race Track" or "Only Here"), "library: they aren't among the player's");
        CreationLibrary.Clear(race); Eq(CreationLibrary.FromRacing().Count, 0, "library: cleared"); Check(File.Exists(Path.Combine(data, "CACHE", "AVATARS", "PLAYER_0_PRIMARY.PNG")), "library: racer pictures stay");
        CreationLibrary.UndoClear(); Eq(CreationLibrary.FromRacing().Count, 4, "library: clearing undone"); CreationLibrary.Clear(race.Take(1).ToList()); CreationLibrary.ForgetCleared(); CreationLibrary.UndoClear(); Eq(CreationLibrary.FromRacing().Count, 3, "library: cleared for good");
    }

    // ------------------------------------------------------------------------------------------------------------ mods
    void ModTests()
    {
        var s = new Settings();
        var mod = Path.Combine(root, "mods", "duckmod");
        Write(Path.Combine(mod, "Mod.json"), "{ \"name\": \"Duck Mod\", \"author\": \"me\" }");
        Write(Path.Combine(mod, "Files", "DATA", "WORLD", "THEMEDEFS.XML")); Write(Path.Combine(mod, "Files", "DATA", "x.bin"));
        Write(Path.Combine(mod, "Patches.txt")); Write(Path.Combine(mod, "Preview.PNG"));
        var m = ModManager.Scan(s).Single();
        Eq(m.DisplayName, "Duck Mod", "mods: Mod.json found in any case"); Eq(m.FileCount, 2, "mods: Files/ counted in any case"); Check(m.HasPatches, "mods: Patches.txt found");
        Eq(m.PatchFile, Path.Combine(mod, PathCase.CaseSensitive ? "Patches.txt" : "patches.txt"), "mods: the patch file in its own spelling (the game opens that exact path)");
        Eq(Path.GetFileName(m.Preview!), PathCase.CaseSensitive ? "Preview.PNG" : "preview.png", "mods: preview");
        Eq(Path.GetFileName(m.FilesDir), PathCase.CaseSensitive ? "Files" : "files", "mods: files dir");
        Eq(ModManager.Environment([m]).patches, m.PatchFile, "mods: environment uses the real spelling");
        // conflicts compare paths ignoring case, as the game does
        var mod2 = Path.Combine(root, "mods", "other");
        Write(Path.Combine(mod2, "files", "data", "world", "themedefs.xml"));
        var m2 = ModManager.Scan(s).Single(x => x.Id == "other");
        Eq(ModManager.Conflicts([m, m2]).Count, 1, "mods: conflicts ignore case");
        // looks only or gameplay, from the contents; gameplay mods are left out online
        Mod Made(string id, string? file, string? patch = null)
        {
            var d = Path.Combine(root, "modkinds", id); Directory.CreateDirectory(d);
            if (file != null) Write(Path.Combine(d, "files", file));
            if (patch != null) File.WriteAllText(Path.Combine(d, "patches.txt"), patch);
            return new Mod { Folder = d, Enabled = true };
        }
        foreach (var f in new[] { "DATA/FE_KART/HUD.GFX", "data/movies/na/intro.bik", "DATA/AUDIO/SONYKART_PROTOTYPE/X.BNK", "DATA/FX/FX_TEXTUREPACK.PERM.BIN", "DATA/VEHICLES/KART/TEXTURES/RESHI/A.IDX",
                                  "DATA/GLOBAL-KART/FE/GLOBAL/TEXTUREPACKBUTTONS_SWAPPED.TEMP.BIN", "DATA/GLOBAL-KART/FE/RACE/TEXTUREPACK_TUTORIALS.PERM.IDX", "DATA/LOCALIZATION/ENGLISH.XML", "DATA/MOVIES/NA/GT5.XML", "DATA/AUDIO/SONYKART_PROTOTYPE/SANTA.PCK" })
            Eq(Made("l" + f.Replace('/', '_'), f).KindLabel, "Looks only", "mods: looks only: " + f);
        foreach (var f in new[] { "DATA/WORLD/THEMEDEFS.XML", "DATA/PHYSICS-KART/A.XML", "DATA/LUA/A.LBIN", "DATA/GLOBAL/TEXTUREPACK.PERM.BIN", "data/global-kart/texturepack.temp.bin", "DATA/GLOBAL/TEXTUREPACK.PERM.IDX", "DATA/GLOBAL-KART/FE/TEXTUREPACKS.XML", "DATA/VEHICLES/KART/KARTMODELPACKSTREAMING.IDX", "DATA/ROM/TRACK/A.TRK", "DATA/NEW.THING" })
            Eq(Made("g" + f.Replace('/', '_'), f).GameplayReason, f, "mods: changes gameplay: " + f);
        Mod looks = Made("looks", "DATA/A.PNG", "# be32 0x100 1\n\n"), patched = Made("patched", null, "be32 0x900000 1 # faster\n");
        Check(!looks.ChangesGameplay, "mods: a patches.txt of comments changes nothing"); Eq(patched.GameplayReason, "patches.txt", "mods: patches change gameplay");
        var on = new Settings { OnlineEnabled = true, ServerAddress = "" }; var off = new Settings { ServerAddress = "" };
        Eq(GameRunner.Environment(on, [patched, looks])["MNR_MODS"], looks.Folder, "mods: online leaves gameplay mods out");
        Check(!GameRunner.Environment(on, [patched]).Keys.Any(k => k.StartsWith("MNR_MOD")), "mods: online: no mod, no patches");
        Eq(GameRunner.Environment(off, [patched, looks])["MNR_MODS"], patched.Folder + ";" + looks.Folder, "mods: offline keeps them all");
        Check(GameRunner.Environment(off, [patched])["MNR_MOD_PATCHES"] == patched.PatchFile, "mods: offline: patches");
        Eq(ModManager.LeftOut(on, [patched, looks]).Single().Id, "patched", "mods: which are left out"); Eq(ModManager.LeftOut(off, [patched, looks]).Count, 0, "mods: none left out offline");
        // import: a wrapped folder is unwrapped, folder spellings are merged, ../ is refused
        var arch = Path.Combine(tmp, "pack.mnrmod");
        using (var z = ZipFile.Open(arch, ZipArchiveMode.Create))
        {
            void Add(string name) { using var w = new StreamWriter(z.CreateEntry(name).Open()); w.Write("x"); }
            Add("pack/mod.json"); Add("pack/Files/a.bin"); Add("pack/files/b.bin"); Add("pack/../../escape.txt"); Add("pack\\win\\c.bin");
        }
        var dest = ModManager.Import(arch);
        Eq(dest, Path.Combine(root, "mods", "pack"), "mods: imported under the archive's name");
        Check(File.Exists(Path.Combine(dest, "mod.json")), "mods: top folder stripped");
        Eq(Names(dest).Count(n => n.Equals("files", StringComparison.OrdinalIgnoreCase)), 1, "mods: 'Files' and 'files' in one archive are one folder: " + string.Join(",", Names(dest)));
        Check(!File.Exists(Path.Combine(root, "mods", "escape.txt")) && !File.Exists(Path.Combine(root, "escape.txt")), "mods: no ../ escape");
        Check(File.Exists(Path.Combine(dest, "win", "c.bin")), "mods: backslashes in entry names are separators");
        Eq(ModManager.Import(arch), dest + " (2)", "mods: a second import gets a free folder");
        var created = ModManager.CreateEmpty("My Mod", "me");
        Check(File.Exists(Path.Combine(created, "mod.json")) && Directory.Exists(Path.Combine(created, "files")), "mods: create empty");
        // the same file in two mods; Recently deleted
        var over = ModManager.Overlaps([m, m2]); Check(over["duckmod"].Single() is { wins: true, files: 1 } && over["other"].Single() is { wins: false } o2 && o2.other.Id == "duckmod", "mods: which mod wins");
        s.EnabledMods = ["other", "duckmod"]; ModManager.Delete(m2, s);
        Eq(string.Join(",", s.EnabledMods), "duckmod", "mods: a deleted mod leaves the load order"); Check(!Directory.Exists(mod2) && ModManager.Deleted().Count == 1, "mods: in Recently deleted");
        Check((DateTime.Now - ModManager.DeletedOn(ModManager.Deleted()[0])).TotalMinutes < 1, "mods: when it was deleted");
        Eq(ModManager.Restore(ModManager.Deleted()[0]), mod2, "mods: restored under its own name"); Check(File.Exists(Path.Combine(mod2, "files", "data", "world", "themedefs.xml")), "mods: with its files");
        ModManager.Delete(ModManager.Scan(s).Single(x => x.Id == "other"), s); ModManager.DeleteForGood(ModManager.Deleted()[0]); Eq(ModManager.Deleted().Count, 0, "mods: deleted for good");
        try { ModManager.DeleteForGood(m); Check(false, "mods: an installed mod isn't deleted for good"); } catch (InvalidOperationException) { Check(Directory.Exists(mod), "mods: an installed mod isn't deleted for good"); }
        var exp = Path.Combine(tmp, "out.mnrmod"); ModManager.Export(ModManager.Scan(s).First(x => x.Id == "duckmod"), exp);
        using (var z = ZipFile.OpenRead(exp)) Check(z.Entries.Any(e => e.FullName.EndsWith("Mod.json")), "mods: export");
    }

    // ------------------------------------------------------------------------------------------------------------ CreationSync / CreationDownload
    void CreationSyncTests()
    {
        var data = Paths.CreationsData;
        // CreationDownload finds and removes creations in any case
        var dl = Path.Combine(data, "DOWNLOAD", "VEHICLE");
        Directory.CreateDirectory(dl);
        File.WriteAllBytes(Path.Combine(dl, "0000ABCD_Kart.cmd"), Cmd(0xABCD, "Kart", 0)); Write(Path.Combine(dl, "0000ABCD_Kart.sav")); Write(Path.Combine(dl, "0000ABCD_Kart.PNG"));
        Check(string.Equals(CreationDownload.Installed(0xABCD), Path.Combine(dl, "0000ABCD_Kart"), PathCase.CaseSensitive ? StringComparison.Ordinal : StringComparison.OrdinalIgnoreCase),
              "sync: a download is found by id (lower-case .cmd, 'VEHICLE' folder)");   // (Windows: the folder's own spelling comes back)
        Eq(CreationDownload.Installed(0xABCE), null, "sync: other id");
        CreationDownload.Remove(0xABCD);
        Eq(Names(dl).Length, 0, "sync: remove deletes every file of it");
        Eq(CreationDownload.FileName("Wild Duck-2!"), "WILDDUCK2", "sync: game file name form");

        // Prepare against a stand-in server that knows nothing: a download it doesn't know is set aside, one's own creation becomes local again
        var port = ((IPEndPoint)new Func<EndPoint>(() => { var l = new TcpListener(IPAddress.Loopback, 0); l.Start(); var e = l.LocalEndpoint; l.Stop(); return e; })()).Port;
        using var http = new HttpListener(); http.Prefixes.Add($"http://127.0.0.1:{port}/"); http.Start();
        var serving = Task.Run(async () =>
        {
            while (http.IsListening)
            {
                HttpListenerContext ctx; try { ctx = await http.GetContextAsync(); } catch (Exception) { return; }
                if (ctx.Request.Url!.AbsolutePath.StartsWith("/player_creations/"))
                {
                    var body = Encoding.UTF8.GetBytes("<ServerResponse><status><id>-1</id></status></ServerResponse>");
                    ctx.Response.OutputStream.Write(body); ctx.Response.Close();
                }
                else { ctx.Response.StatusCode = 404; ctx.Response.Close(); }
            }
        });
        Directory.CreateDirectory(Path.Combine(data, "LOCAL", "CHARACTER"));   // the spelling the game's own folders have
        File.WriteAllBytes(Path.Combine(dl, "0000ABCD_Kart.cmd"), Cmd(0xABCD, "Kart", 0)); Write(Path.Combine(dl, "0000ABCD_Kart.sav")); Write(Path.Combine(dl, "0000ABCD_Kart.PNG"));
        var up = Path.Combine(data, "UPLOAD", "CHARACTER"); Directory.CreateDirectory(up);
        File.WriteAllBytes(Path.Combine(up, "00002710_Mine.cmd"), Cmd(10000, "Mine", 2)); Write(Path.Combine(up, "00002710_Mine.sav")); Write(Path.Combine(up, "00002710_Mine.png"));
        var s = new Settings { OnlineEnabled = true, ServerAddress = "127.0.0.1", ServerPort = port };
        var notes = CreationSync.Prepare(s).GetAwaiter().GetResult();
        http.Stop();
        Eq(notes.Count, 2, "sync: two things done: " + string.Join(" | ", notes));
        Check(notes.Any(n => n.Contains("Kart") && n.Contains("isn't on this server: it's in your creations now")), "sync: the unknown download becomes the player's own (to share in the game)");
        Check(notes.Any(n => n.Contains("Mine") && n.Contains("in your creations again")), "sync: one's own creation is local again");
        Eq(Names(dl).Length, 0, "sync: the download's files are gone from DOWNLOAD");
        Check(!Directory.Exists(Path.Combine(Paths.LauncherData, "server_creations", "_unavailable")), "sync: nothing set aside");
        Eq(s.CreationsServer, "127.0.0.1", "sync: server remembered");
        var local = Path.Combine(data, "LOCAL");
        Check(Names(local).Contains("CHARACTER") && !Names(local).Contains("Character"), "sync: the existing LOCAL/CHARACTER folder is reused, no 'Character' beside it: " + string.Join(",", Names(local)));
        var mine = Names(Path.Combine(local, "CHARACTER"));
        Eq(mine.Length, 3, "sync: the character's three files are local: " + string.Join(",", mine));
        Check(mine.Any(n => n.EndsWith("_Mine.CMD")) && mine.Any(n => n.EndsWith("_Mine.png")) && mine.Any(n => n.EndsWith("_Mine.sav")), "sync: the .CMD rewritten, the other files kept as they were named");
        var kart = PathCase.Files(local, "*_Kart.CMD", true);
        Eq(kart.Length, 1, "sync: the kart is local");
        var kc = File.ReadAllBytes(kart[0]);
        uint kid = (uint)(kc[0x60] << 24 | kc[0x61] << 16 | kc[0x62] << 8 | kc[0x63]);
        Check(kid >= 5000 && kid <= 9999 && kc[0x8B] == 0, "sync: with a local id and state");
        Check(CreationDownload.CmdCheck(kc) == ((ulong)(kc[0x58] << 24 | kc[0x59] << 16 | kc[0x5A] << 8 | kc[0x5B]) << 32 | (uint)(kc[0x5C] << 24 | kc[0x5D] << 16 | kc[0x5E] << 8 | kc[0x5F])), "sync: and re-signed");
        Eq(Names(up).Length, 0, "sync: nothing left in UPLOAD");
    }

    // ------------------------------------------------------------------------------------------------------------ BugReport
    void BugReportTests()
    {
        var s = new Settings { RpcnUser = "quack", RpcnPassword = "topsecret", RpcnToken = "tok123" };
        s.Accounts.Add(new Account { RpcnUser = "a", RpcnPasswordProtected = Settings.Protect("pw-in-account"), RpcnToken = "acctok" });
        s.Save();
        Write(Path.Combine(Paths.LogsDir, "last_run.txt"), "line1\nline2\n");
        Write(Path.Combine(Paths.LogsDir, "run_2026.txt"), "older\n");
        Write(Path.Combine(Paths.LogsDir, "RPCN.log"), string.Join("\n", Enumerable.Range(0, 300)));
        PcSettings.Set("voice", "mic", "x");
        var zip = BugReport.Make();
        Check(File.Exists(zip) && Path.GetDirectoryName(zip) == Paths.LogsDir && Path.GetFileName(zip).StartsWith("bug_report_"), "bugreport: zip made in logs");
        using var z = ZipFile.OpenRead(zip);
        string T(string n) { using var r = new StreamReader(z.GetEntry(n)!.Open()); return r.ReadToEnd(); }
        var names = z.Entries.Select(e => e.FullName).ToArray();
        Check(names.Contains("last_run.txt") && names.Contains("run_2026.txt") && names.Contains("pc_settings.ini") && names.Contains("launcher_settings.json") && names.Contains("versions.txt"), "bugreport: contents: " + string.Join(",", names));
        var settings = T("launcher_settings.json");
        Check(!settings.Contains("topsecret") && !settings.Contains("tok123") && !settings.Contains("acctok") && settings.Contains("(removed)"), "bugreport: passwords and tokens blanked");
        Check(!settings.Contains(s.RpcnPasswordProtected) && !settings.Contains(s.Accounts[0].RpcnPasswordProtected), "bugreport: nor their encrypted forms");
        Check(settings.Contains("quack"), "bugreport: the rest of the settings kept");
        var v = T("versions.txt");
        Check(v.Contains("launcher ") && v.Contains(real.Rid) && v.Contains("installed release ?") && v.Contains("game exe missing") && v.Contains("logical cores"), "bugreport: versions: " + v.Replace("\n", "|"));
        Check(!OperatingSystem.IsLinux() || v.Contains("kernel"), "bugreport: names the OS");   // (os-release's name, e.g. "Ubuntu 24.04.5 LTS, kernel 6.8")
        Eq(T("rpcn.log").Split('\n').Length, 200, "bugreport: the last 200 rpcn lines");
        // crash detection reads the newest log
        Eq(BugReport.LastCrash(), null, "bugreport: no crash");
        Write(Path.Combine(Paths.LogsDir, "last_run.txt"), "started\n*** host exception 0xC0000005 at ...\n");
        File.SetLastWriteTimeUtc(Path.Combine(Paths.LogsDir, "run_2026.txt"), DateTime.UtcNow.AddDays(-1));
        Eq(BugReport.LastCrash()?.file, "last_run.txt", "bugreport: crash found in the newest log");
        Write(Path.Combine(Paths.LogsDir, "last_run.txt"), "dispatch: no recompiled function for 0x1234");
        Eq(BugReport.LastCrash()?.file, "last_run.txt", "bugreport: unrecompiled jump found");
        z.Dispose();   // (the report is in the logs folder: Windows can't delete a folder with an open file in it)
        Directory.Delete(Paths.LogsDir, true);
        Eq(BugReport.LastCrash(), null, "bugreport: no logs folder");
        Check(AppInfo.LauncherVersion.Length > 0, "appinfo: version");
    }

    // ------------------------------------------------------------------------------------------------------------ linked files
    void LinkedFileTests()
    {
        var s = new Settings();
        var list = Profiles.List(s);
        Eq(list.Count, 1, "linked: default profile only"); Check(list[0].IsDefault && list[0].Active, "linked: default is active");
        Eq(list[0].Folder, Path.Combine(root, "hdd0", "home", "00000001", "savedata"), "linked: default save folder");
        var folder = Profiles.Create("Test: 1", null);
        Eq(Path.GetFileName(folder), "Test_ 1", "linked: profile folder names are portable");
        Write(Path.Combine(folder, "SAVE", "DATA.BIN"));
        var made = SaveBackup.Make(Profiles.List(s).Single(p => !p.IsDefault), "test");
        Check(made != null && File.Exists(made) && made.StartsWith(SaveBackup.Dir), "linked: save backup zip");
        Eq(SaveBackup.Make(list[0], "t"), null, "linked: nothing to back up");
        s.ActiveProfile = "Test_ 1";
        Eq(Profiles.Active(s).Folder, folder, "linked: active profile");
        Eq(Accounts.ExportName(new Settings { PlayerName = "Duck" }), "Duck", "linked: export name");
        Check(Accounts.FindRpcs3Config() == null || File.Exists(Accounts.FindRpcs3Config()), "linked: rpcs3 config lookup");
        var y = Path.Combine(tmp, "rpcn.yml"); File.WriteAllText(y, "Host: np.example.org:31313\nNPID: \"duck\"\nPassword: abc\nToken: t\n");
        Eq(Accounts.ReadRpcs3Config(y), ("duck", "abc", "t", "np.example.org:31313"), "linked: rpcn.yml parsed");
        Eq(RpcnClient.ValidEmail("a@b.co"), true, "linked: rpcn email check");
    }

    // ------------------------------------------------------------------------------------------------------------ Updater (interim port)
    void UpdaterTests()
    {
        Eq(Updater.AppDataDir, Paths.ConfigDir, "updater: config dir");
        var a = new Updater.Account { Repo = "owner/name" };
        a.Token = "ghp_secret";
        Check(a.TokenProtected.Length > 0 && !a.TokenProtected.Contains("ghp_secret"), "updater: token stored protected");
        Eq(a.Token, "ghp_secret", "updater: token round trip");
        Updater.SaveAccount(a);
        var text = File.ReadAllText(Path.Combine(Paths.ConfigDir, "github.json"));
        Check(!text.Contains("ghp_secret") && text.Contains("TokenProtected"), "updater: github.json has no plain token");
        var l = Updater.LoadAccount();
        Eq(l.Token, "ghp_secret", "updater: account round trip");
        Eq(Edition.IsPublic ? l.Repo : "owner/name", Edition.IsPublic ? Updater.PublicRepo : l.Repo, "updater: repo");
        // Compare: a pack whose files are all there needs nothing, and the release is recorded
        Write(Path.Combine(root, "re", "x.txt"), "hello");
        var sha = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData("hello"u8)).ToLowerInvariant();
        var m = new Updater.Manifest { Version = "2026.11.30.0000", Packs = [new Updater.Pack { Name = "p", Files = [new Updater.FileEntry { Path = "re/x.txt", Size = 5, Sha256 = sha }] }] };
        var plan = Updater.Compare(root, m);
        Check(plan.UpToDate && plan.Packs.Count == 0, "updater: up to date");
        Eq(Updater.InstalledRelease(root), "2026.11.30.0000", "updater: release recorded");
        m.Packs[0].Files[0].Sha256 = "00";
        Eq(Updater.Compare(root, m).Packs.Count, 1, "updater: changed file needs its pack");
        // a manifest path outside the install is never read and never matches
        Write(Path.Combine(Path.GetDirectoryName(root)!, "outside.txt"), "hello");
        var esc = new Updater.Manifest { Version = "x", Packs = [new Updater.Pack { Name = "p", Files = [new Updater.FileEntry { Path = "../outside.txt", Size = 5, Sha256 = sha }] }] };
        Eq(Updater.Compare(root, esc).Packs.Count, 1, "updater: a path outside the install doesn't match");
        // asset names are plain file names
        Eq(Updater.SafeAssetName("game-01.zip"), "game-01.zip", "updater: plain asset name");
        foreach (var bad in new[] { "../x.zip", "a/b.zip", "..\\x.zip", "", ".." })
        {
            bool threw = false;
            try { Updater.SafeAssetName(bad); } catch (IOException) { threw = true; }
            Check(threw, $"updater: asset name «{bad}» refused");
        }
        // the ticket service answers the game's requests only (net.c net_http_get), not a browser's
        Check(TicketService.FromGame("GET /ticket?service=x&cookie= HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n"), "tickets: the game's request");
        Check(TicketService.FromGame("GET /rpcn/info HTTP/1.1\r\nHost: localhost:5000\r\n\r\n"), "tickets: localhost with a port");
        Check(!TicketService.FromGame("GET /rpcn/friendadd?npid=x HTTP/1.1\r\nHost: 127.0.0.1:5000\r\nUser-Agent: Mozilla/5.0\r\n\r\n"), "tickets: a browser (User-Agent)");
        Check(!TicketService.FromGame("GET /rpcn/friendadd?npid=x HTTP/1.1\r\nHost: evil.example:5000\r\n\r\n"), "tickets: DNS rebinding (foreign Host)");
        Check(!TicketService.FromGame("GET /rpcn/friends HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://evil.example\r\n\r\n"), "tickets: Origin");
        Check(!TicketService.FromGame("GET /rpcn/friends HTTP/1.1\r\nHost: 127.0.0.1\r\nSec-Fetch-Site: cross-site\r\n\r\n"), "tickets: Sec-Fetch");
        RpcnKeys();
        OnlineChecks();
        Check(!TicketService.FromGame("POST /rpcn/friendmsg HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"), "tickets: not a GET");
    }

    // ------------------------------------------------------------------------------------------------------------ Updater: manifest formats and platforms (5.2d)
    const string OldManifest = """
        { "version": "2026.10.01.0000", "notes": "old", "packs": [ { "name": "game", "release": "v1", "asset": "game.zip", "size": 10, "sha256": "aa",
            "files": [ { "path": "re/x.txt", "size": 5, "sha256": "bb" } ] } ],
          "launcher": { "release": "v1", "asset": "MNRLauncher.exe", "size": 7, "sha256": "CC" } }
        """;
    const string NewManifest = """
        { "version": "2026.11.30.0000", "notes": "new", "packs": [
            { "name": "game", "platforms": ["win-x64"], "release": "v2", "asset": "game-01.zip", "size": 10, "sha256": "aa", "files": [ { "path": "re/recomp/out_v111/mnr.exe", "size": 5, "sha256": "bb" } ] },
            { "name": "runtime", "release": "v2", "asset": "runtime.zip", "size": 10, "sha256": "aa", "files": [ { "path": "re/x.txt", "size": 5, "sha256": "bb" } ] },
            { "name": "linuxonly", "platforms": ["linux-x64"], "release": "v2", "asset": "l.zip", "size": 1, "sha256": "aa", "files": [ { "path": "re/l.txt", "size": 1, "sha256": "bb" } ] } ],
          "launcher": { "release": "v2", "asset": "MNRLauncher.exe", "size": 7, "sha256": "cc" },
          "launchers": { "win-x64": { "release": "v2", "asset": "MNRLauncher.exe", "size": 7, "sha256": "cc" },
                         "linux-x64": { "release": "v2", "asset": "MNRLauncher-linux-x64.tar.gz", "size": 9, "sha256": "dd", "exeSha256": "ee", "futureField": [1, 2] } } }
        """;

    void UpdaterManifestTests()
    {
        // the old format (before the Linux port) still parses; its launcher is the Windows one
        var old = System.Text.Json.JsonSerializer.Deserialize<Updater.Manifest>(OldManifest)!;
        Check(old.Launchers == null, "manifest: old format has no launchers map");
        Eq(old.LauncherFor("win-x64")?.Asset, "MNRLauncher.exe", "manifest: old launcher entry serves win-x64");
        Check(old.LauncherFor("linux-x64") == null, "manifest: old launcher entry is not offered to Linux");
        Check(old.Packs[0].Platforms == null && old.Packs[0].AppliesTo("linux-x64") && old.Packs[0].AppliesTo("win-x64"), "manifest: a pack without platforms is for every platform");
        Eq(old.LauncherFor("win-x64")!.BinarySha256, "CC", "manifest: sha256 is the executable's when there is no exeSha256");
        Check(!old.LauncherFor("win-x64")!.IsArchive, "manifest: .exe asset is not an archive");

        // the new format: launchers map by platform, packs filtered by platform, unknown fields ignored
        var m = System.Text.Json.JsonSerializer.Deserialize<Updater.Manifest>(NewManifest)!;
        Eq(m.LauncherFor("win-x64")!.Asset, "MNRLauncher.exe", "manifest: win-x64 launcher");
        var lx = m.LauncherFor("linux-x64")!;
        Eq(lx.Asset, "MNRLauncher-linux-x64.tar.gz", "manifest: linux-x64 launcher");
        Check(lx.IsArchive, "manifest: .tar.gz asset is an archive");
        Eq(lx.BinarySha256, "ee", "manifest: an archive entry is compared by its exeSha256");
        Eq(m.LauncherFor("LINUX-X64")?.Asset, lx.Asset, "manifest: platform key is case-insensitive");
        Check(m.LauncherFor("osx-arm64") == null, "manifest: unknown platform has no launcher");
        Eq(string.Join(",", m.PacksFor("win-x64").Select(p => p.Name)), "game,runtime", "manifest: Windows packs");
        Eq(string.Join(",", m.PacksFor("linux-x64").Select(p => p.Name)), "runtime,linuxonly", "manifest: Linux skips Windows-only packs");
        // a manifest with only the launchers map (no old entry): Windows still finds its launcher
        var only = System.Text.Json.JsonSerializer.Deserialize<Updater.Manifest>("""{ "version": "1", "packs": [], "launchers": { "win-x64": { "release": "v", "asset": "MNRLauncher.exe", "size": 1, "sha256": "ab" } } }""")!;
        Eq(only.LauncherFor("win-x64")?.Sha256, "ab", "manifest: launchers map without the old entry");
        // what an old launcher reads: the old fields, unaffected by the new ones (System.Text.Json ignores unknown members)
        Eq(m.Launcher!.Asset, "MNRLauncher.exe", "manifest: the old launcher entry stays the Windows one");

        // Compare skips packs for the other OS
        Write(Path.Combine(root, "re", "x.txt"), "hello");
        var sha = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData("hello"u8)).ToLowerInvariant();
        var cm = new Updater.Manifest { Version = "2026.11.30.0001", Packs = [
            new Updater.Pack { Name = "any", Files = [new Updater.FileEntry { Path = "re/x.txt", Size = 5, Sha256 = sha }] },
            new Updater.Pack { Name = "win", Platforms = ["win-x64"], Files = [new Updater.FileEntry { Path = "re/missing_win.exe", Size = 5, Sha256 = sha }] },
            new Updater.Pack { Name = "lin", Platforms = ["linux-x64"], Files = [new Updater.FileEntry { Path = "re/missing_lin", Size = 5, Sha256 = sha }] }] };
        Eq(string.Join(",", Updater.Compare(root, cm, null, "linux-x64").Packs.Select(p => p.Name)), "lin", "compare: Linux needs its own pack only");
        Eq(string.Join(",", Updater.Compare(root, cm, null, "win-x64").Packs.Select(p => p.Name)), "win", "compare: Windows needs its own pack only");
        Check(Updater.Compare(root, cm, null, "osx-arm64").UpToDate, "compare: a platform with no packs of its own is up to date");
        Eq(Updater.InstalledRelease(root), "2026.11.30.0001", "compare: release recorded once the platform's packs match");

        // the running launcher against the entry (no hashing of this test process)
        Check(!Updater.LauncherOutdated(lx, "EE"), "outdated: same executable (case-insensitive)");
        Check(Updater.LauncherOutdated(lx, "ff"), "outdated: different executable");
        Check(!Updater.LauncherOutdated(new Updater.LauncherEntry(), "ff"), "outdated: an entry without a hash never triggers");

        // the Linux tarball: the binary is taken out of it, the rest is left alone, and the swap keeps a runnable file
        var dir = Path.Combine(tmp, "selfupdate"); Directory.CreateDirectory(dir);
        var tgz = Path.Combine(dir, "MNRLauncher-linux-x64.tar.gz");
        using (var fs = File.Create(tgz))
        using (var gz = new System.IO.Compression.GZipStream(fs, System.IO.Compression.CompressionLevel.Optimal))
        using (var tw = new System.Formats.Tar.TarWriter(gz))
        {
            void Add(string name, string content) => tw.WriteEntry(new System.Formats.Tar.PaxTarEntry(System.Formats.Tar.TarEntryType.RegularFile, name) { DataStream = new MemoryStream(System.Text.Encoding.UTF8.GetBytes(content)) });
            Add("MNRLauncher/MNRLauncher.desktop", "[Desktop Entry]");
            Add("MNRLauncher/README.txt", "hi");
            Add("MNRLauncher/MNRLauncher", "NEW BINARY");
        }
        var fresh = Path.Combine(dir, "MNRLauncher.new");
        Updater.ExtractLauncher(tgz, "MNRLauncher", fresh).GetAwaiter().GetResult();
        Eq(File.ReadAllText(fresh), "NEW BINARY", "tarball: the launcher is extracted, not the .desktop file");
        bool threw = false;
        try { Updater.ExtractLauncher(tgz, "NoSuchFile", Path.Combine(dir, "x")).GetAwaiter().GetResult(); } catch (IOException) { threw = true; }
        Check(threw, "tarball: a missing launcher is an error");
        var exe = Path.Combine(dir, "MNRLauncher"); File.WriteAllText(exe, "OLD BINARY");
        Updater.SwapLauncher(exe, fresh);
        Eq(File.ReadAllText(exe), "NEW BINARY", "swap: new launcher in place");
        Eq(File.ReadAllText(exe + ".old"), "OLD BINARY", "swap: old launcher kept as .old for the next start");
        Check(File.Exists(fresh), "swap: .new stays (it is the running program)");
        File.WriteAllText(fresh, "NEWER BINARY"); Updater.SwapLauncher(exe, fresh);
        Eq(File.ReadAllText(exe) + "/" + File.ReadAllText(exe + ".old"), "NEWER BINARY/NEW BINARY", "swap: again, over an .old left behind");
        threw = false;
        try { Updater.SwapLauncher(exe, Path.Combine(dir, "NoSuchFile")); } catch (Exception) { threw = true; }
        Check(threw && File.ReadAllText(exe) == "NEWER BINARY", "swap: a failed swap keeps the working launcher");
        if (!OperatingSystem.IsWindows())
            Check((File.GetUnixFileMode(exe) & UnixFileMode.UserExecute) != 0, "swap: new launcher is executable");
    }

    // ------------------------------------------------------------------------------------------- status / Discord / online
    /// <summary>A track .CMD as the game's own tracks have it: internal name at 0x2C, the shown name later on.</summary>
    static byte[] RomCmd(string internalName, string shown)
    {
        var b = new byte[0xB8];
        b[0] = 0xBF; b[1] = 0xDB; b[2] = 0x1A; b[3] = 0xCD;
        Encoding.ASCII.GetBytes(internalName).CopyTo(b, 0x2C);
        var tail = Encoding.ASCII.GetBytes(internalName + "\0\0UFG\0" + shown + "\0UFG\0UFG\0\0");
        return b.Concat(new byte[] { 0x4E, 0xF7, 0xA5, 0x06, 0 }).Concat(tail).ToArray();
    }

    void GameStatusTests()
    {
        const string json = "{\"v\":1,\"time\":1765600000,\"state\":\"Race\",\"mode\":\"HotSeat\",\"race_type\":\"\",\"track\":\"\"," +
                            "\"track_file\":\"/dev_hdd0/game/BCUS98167/USRDIR/Data\\\\ROM\\\\Track\\\\00000125_T4_SPEEDJUNGLE.TRK\",\"online\":true,\"karts\":8}";
        var parsed = GameStatus.Parse(json);
        Check(parsed != null, "status: parses");
        if (parsed is not GameStatus st) return;
        Eq(st.State, "Race", "status: state"); Eq(st.Online, true, "status: online"); Eq(st.Karts, 8, "status: karts"); Eq(st.Time, 1765600000L, "status: time");
        Eq(GameStatus.Parse("not json"), null, "status: bad file");
        Eq(GameStatus.HostPath(st.TrackFile, root), Path.Combine(root, "hdd0", "game", "BCUS98167", "USRDIR", "Data", "ROM", "Track", "00000125_T4_SPEEDJUNGLE.TRK"), "status: game path to host path");
        Eq(GameStatus.HostPath("/dev_hdd0/../../x", root), null, "status: no way out of the folder");
        // no .CMD yet: the file name
        Eq(st.TrackName(root), "Speedjungle", "status: track named from its file when there's no .CMD");
        var dir = Path.Combine(root, "hdd0", "game", "BCUS98167", "USRDIR", "Data", "ROM", "Track"); Directory.CreateDirectory(dir);
        File.WriteAllBytes(Path.Combine(dir, "00000125_T4_SPEEDJUNGLE.CMD"), RomCmd("T4_SpeedJungle", "Rumble Jungle"));
        Eq(st.TrackName(root), "Rumble Jungle", "status: a game track's shown name from its .CMD");
        Eq(st.Describe(root), ("Hot Lap · Rumble Jungle", "Online · 8 racers"), "status: racing text");
        // a creation's .CMD: the name at 0x2C is the name
        var c = new byte[0x100]; c[0] = 0xBF; c[1] = 0xDB; c[2] = 0x1A; c[3] = 0xCD; Encoding.ASCII.GetBytes("ModSpot(Remix Free)").CopyTo(c, 0x2C);
        Eq(GameStatus.NameFromCmd(c), "ModSpot(Remix Free)", "status: a creation's name");
        // online: the name the room sent, and the race type
        st = st with { Mode = "NoLogic", RaceType = "$KARTPARK_ACTION", Track = "Subway Mayhem", Karts = 1 };
        Eq(st.Describe(root), ("Action Race · Subway Mayhem", "Online"), "status: online race, name from the room");
        st = st with { Online = false, RaceType = "", Track = "", TrackFile = "" };
        Eq(st.Describe(root), ("In a race", "Offline"), "status: fallback text");
        Eq((st with { State = "KartPark" }).Describe(root), ("In the Modspot", "Offline"), "status: Modspot");
        Eq((st with { State = "TrackEdit" }).Describe(root), ("Building a track", "Offline"), "status: creating");
        Eq((st with { State = "OnlineGameRoom" }).Describe(root), ("In an online lobby", "Online"), "status: lobby");
        Eq((st with { State = "FE" }).Describe(root), ("In the menus", "Offline"), "status: menus");
        Eq((st with { State = "ExitKartPark" }).Describe(root), null, "status: a passing state leaves the last text");
        Eq((st with { Mode = "LastKartStanding" }).ModeName(), "Last Kart Standing", "status: mode names");
        Eq((st with { Mode = "ScoreAttack" }).ModeName(), "Score Attack", "status: other modes split into words");
    }

    /// <summary>A fake Discord on a loopback socket: answers the handshake with READY and every command with its echo,
    /// recording the frames it got.</summary>
    sealed class FakeDiscord : IDisposable
    {
        readonly TcpListener listener = new(IPAddress.Loopback, 0);
        public readonly List<JsonNode> Frames = new();
        public FakeDiscord() { listener.Start(); _ = Task.Run(Serve); }
        public Stream Connect() { var t = new TcpClient(); t.Connect(IPAddress.Loopback, ((IPEndPoint)listener.LocalEndpoint).Port); return t.GetStream(); }
        async Task Serve()
        {
            try
            {
                while (true)
                {
                    using var client = await listener.AcceptTcpClientAsync();
                    var s = client.GetStream(); current = s;
                    try
                    {
                        while (true)
                        {
                            var head = new byte[8]; await s.ReadExactlyAsync(head);
                            var body = new byte[BitConverter.ToInt32(head, 4)]; await s.ReadExactlyAsync(body);
                            var j = JsonNode.Parse(body)!; lock (Frames) Frames.Add(j);
                            var reply = BitConverter.ToInt32(head, 0) == 0
                                ? new JsonObject { ["cmd"] = "DISPATCH", ["evt"] = "READY", ["data"] = new JsonObject { ["v"] = 1 } }
                                : new JsonObject { ["cmd"] = "SET_ACTIVITY", ["data"] = j["args"]?["activity"]?.DeepClone(), ["nonce"] = j["nonce"]?.DeepClone() };
                            var data = Encoding.UTF8.GetBytes(reply.ToJsonString());
                            await s.WriteAsync(BitConverter.GetBytes(1).Concat(BitConverter.GetBytes(data.Length)).Concat(data).ToArray());
                        }
                    }
                    catch (Exception) { }
                }
            }
            catch (Exception) { }
        }
        NetworkStream? current;
        /// <summary>Sends an event to the connected launcher, as Discord does (DISPATCH, no nonce).</summary>
        public void Push(string evt, JsonObject data)
        {
            var b = Encoding.UTF8.GetBytes(new JsonObject { ["cmd"] = "DISPATCH", ["evt"] = evt, ["data"] = data }.ToJsonString());
            current!.Write(BitConverter.GetBytes(1).Concat(BitConverter.GetBytes(b.Length)).Concat(b).ToArray());
        }
        public void Dispose() => listener.Stop();
    }

    void DiscordPresenceTests()
    {
        var file = Path.Combine(root, "launcher", "data", "status.json");
        long now = 1765600010;
        void Status(string state, string extra = "") =>
            Write(file, $"{{\"v\":1,\"time\":{now},\"state\":\"{state}\",\"mode\":\"HotSeat\",\"race_type\":\"\",\"track\":\"Rumble Jungle\",\"track_file\":\"\",\"online\":true,\"karts\":4{extra}}}");
        using var discord = new FakeDiscord();
        bool on = true;
        // no Application ID: nothing at all
        using (var none = new DiscordPresence("", () => true, file, 1234, discord.Connect, root)) { Status("Race"); none.Tick(now); }
        Eq(discord.Frames.Count, 0, "discord: an empty Application ID does nothing");
        using var p = new DiscordPresence("123456789", () => on, file, 1234, discord.Connect, root);
        Status("Race");
        p.Tick(now);
        Check(p.Problem == null, "discord: connected (" + p.Problem + ")");
        Eq(discord.Frames.Count, 3, "discord: handshake, the join subscription and one activity");
        Eq(discord.Frames[0]["client_id"]?.GetValue<string>(), "123456789", "discord: handshake carries the Application ID");
        Eq(discord.Frames[1]["cmd"]?.GetValue<string>(), "SUBSCRIBE", "discord: subscribes");
        Eq(discord.Frames[1]["evt"]?.GetValue<string>(), "ACTIVITY_JOIN", "discord: to Join presses");
        var act = discord.Frames[2]["args"]!["activity"]!;
        Eq(discord.Frames[2]["cmd"]?.GetValue<string>(), "SET_ACTIVITY", "discord: SET_ACTIVITY");
        Eq(discord.Frames[2]["args"]!["pid"]!.GetValue<int>(), 1234, "discord: our pid");
        Eq(act["details"]?.GetValue<string>(), "Hot Lap · Rumble Jungle", "discord: details from the fake status.json");
        Eq(act["state"]?.GetValue<string>(), "Online · 4 racers", "discord: state line");
        Eq(act["timestamps"]!["start"]!.GetValue<long>(), now, "discord: elapsed time from the activity's start");
        Eq(act["buttons"]![0]!["url"]!.GetValue<string>(), "https://mnr.quackcraft.net", "discord: website button");
        Eq(act["buttons"]![1]!["url"]!.GetValue<string>(), "https://discord.gg/CkDggKNHsM", "discord: invite button");
        Check(act["secrets"] == null, "discord: no join secret without a host");
        p.Tick(now + 5);
        Eq(discord.Frames.Count, 3, "discord: nothing sent while nothing changed");
        Status("ExitRace"); p.Tick(now + 10);
        Eq(discord.Frames.Count, 3, "discord: a passing state keeps the last status");
        Status("KartPark"); p.Tick(now + 15);
        Eq(discord.Frames.Count, 4, "discord: a new activity");
        Eq(discord.Frames[3]["args"]!["activity"]!["details"]?.GetValue<string>(), "In the Modspot", "discord: Modspot");
        Eq(discord.Frames[3]["args"]!["activity"]!["timestamps"]!["start"]!.GetValue<long>(), now + 15, "discord: the time restarts with a new activity");
        on = false; p.Tick(now + 20);
        Eq(discord.Frames.Count, 5, "discord: switched off in Settings clears the status");
        Check(discord.Frames[4]["args"]!["activity"] == null, "discord: cleared with a null activity");
        on = true; p.Tick(now + 200);
        Eq(discord.Frames.Count, 5, "discord: a status file the game stopped writing shows nothing");
        p.Dispose();
    }

    void DiscordJoinTests()
    {
        // the secret and the file line
        var t = new JoinTarget("QuackMeansQuack", JoinPolicy.Friends);
        Eq(t.Secret, "mnr1 f QuackMeansQuack", "join: secret");
        Eq(t.FileLine, "f QuackMeansQuack", "join: line for the game");
        Eq(JoinTarget.FromSecret("mnr1 o Some_One-2"), new JoinTarget("Some_One-2", JoinPolicy.Open), "join: secret back");
        Eq(JoinTarget.FromSecret("mnr1 o bad name"), null, "join: a name with a space is refused");
        Eq(JoinTarget.FromSecret("mnr1 x Name"), null, "join: unknown policy refused");
        Eq(JoinTarget.FromSecret(null), null, "join: no secret");
        Eq(JoinTarget.PolicyOf("closed"), JoinPolicy.Closed, "join: closed"); Eq(JoinTarget.PolicyOf("OPEN"), JoinPolicy.Open, "join: open");
        Eq(JoinTarget.PolicyOf(""), JoinPolicy.Friends, "join: friends by default");
        // who can host
        var s = new Settings { OnlineEnabled = true, RpcnUser = "QuackMeansQuack", RpcnPasswordProtected = "x", DiscordJoin = "friends" };
        Eq(JoinTarget.Host(s), t, "join: we can be joined");
        s.DiscordJoin = "closed"; Eq(JoinTarget.Host(s), null, "join: closed = no Join button");
        s.DiscordJoin = "open"; s.OnlineEnabled = false; Eq(JoinTarget.Host(s), null, "join: offline = no Join button");
        // the host's relay
        string req = "msg Stranger NPWR00000_00 1 0 0 0000053B00000000";
        Func<string, bool> friends = n => n == "Friend";
        Check(!JoinTarget.Passes(req, friends, JoinPolicy.Friends), "join: a stranger's request is dropped (friends only)");
        Check(!JoinTarget.Passes(req, friends, JoinPolicy.Closed), "join: and when closed");
        Check(JoinTarget.Passes(req, friends, JoinPolicy.Open), "join: passes when anyone may join");
        Check(JoinTarget.Passes(req.Replace("Stranger", "Friend"), friends, JoinPolicy.Closed), "join: a friend always passes (the game's own friends list)");
        Check(JoinTarget.Passes("msg Stranger NPWR00000_00 1 0 0 0102", friends, JoinPolicy.Friends), "join: other messages pass");
        Check(JoinTarget.Passes("status Stranger 1", friends, JoinPolicy.Friends), "join: other events pass");
        // the status with a Join button, and a Join pressed
        var file = Path.Combine(root, "launcher", "data", "status.json");
        long now = 1765600010;
        Write(file, $"{{\"v\":1,\"time\":{now},\"state\":\"KartPark\",\"mode\":\"\",\"race_type\":\"\",\"track\":\"\",\"track_file\":\"\",\"online\":false,\"karts\":0}}");
        using var discord = new FakeDiscord();
        JoinTarget? host = t; bool playing = true;
        using var p = new DiscordPresence("123456789", () => true, file, 1234, discord.Connect, root, () => host, () => playing);
        JoinTarget? asked = null;
        p.JoinRequested += j => asked = j;
        p.Tick(now);
        var act = discord.Frames[^1]["args"]!["activity"]!;
        Eq(act["secrets"]?["join"]?.GetValue<string>(), "mnr1 f QuackMeansQuack", "join: the Modspot status has a join secret");
        Check(act["party"]?["id"]?.GetValue<string>() is { Length: 16 } id && !id.Contains("Quack"), "join: a party id that isn't the name");
        Check(act["buttons"] == null, "join: no link buttons with a Join button");
        host = null; p.Tick(now + 5);
        act = discord.Frames[^1]["args"]!["activity"]!;
        Check(act["secrets"] == null && act["buttons"] != null, "join: set to Nobody: the link buttons are back");
        discord.Push("ACTIVITY_JOIN", new JsonObject { ["secret"] = "mnr1 o Whxreshack" });
        for (int i = 0; i < 50 && asked == null; i++) Thread.Sleep(20);
        Eq(asked, new JoinTarget("Whxreshack", JoinPolicy.Open), "join: a Join press reaches the launcher");
        playing = false; int n = discord.Frames.Count; p.Tick(now + 10);
        Eq(discord.Frames.Count, n + 1, "join: the game closed: status cleared");
        Check(discord.Frames[^1]["args"]!["activity"] == null, "join: with a null activity");
        p.Tick(now + 15);
        Eq(discord.Frames.Count, n + 1, "join: still connected and quiet while the game isn't running");
    }

    void OnlinePlayersTests()
    {
        var l = OnlinePlayers.Parse("{\"count\": 3, \"players\": [{\"name\": \"QuackMeansQuack\", \"where\": \"Modspot\"}, {\"name\": \"B\"}, {\"name\": \"\"}, 5]}");
        Check(l != null, "online: parses");
        if (l == null) return;
        Eq(l.Count, 3, "online: count"); Eq(l.Players.Count, 2, "online: players with names");
        Eq(OnlinePlayers.Describe(l), "3 players online: QuackMeansQuack (Modspot), B and 1 more", "online: text");
        Eq(OnlinePlayers.Describe(OnlinePlayers.Parse("{\"count\":0,\"players\":[]}")!), "Nobody is online right now.", "online: nobody");
        Eq(OnlinePlayers.Parse("{\"players\":[\"A\"]}")!.Count, 1, "online: count from the list");
        Eq(OnlinePlayers.Parse("[]"), null, "online: not the shape");
        var b = OnlinePlayers.Parse("{\"up\": true, \"count\": 2, \"players\": [{\"name\": \"QuackTest\", \"where\": \"Racing\", \"since\": 1765620000}, {\"name\": \"Z\", \"where\": \"In menus\", \"since\": null}]}");
        Eq(b == null ? "" : OnlinePlayers.Describe(b), "2 players online: QuackTest (Racing), Z (In menus)", "online: the website's own shape");
        var down = OnlinePlayers.Parse("{\"up\": false, \"count\": 0, \"players\": []}");
        Eq(down == null ? "" : OnlinePlayers.Describe(down), "The server is down right now.", "online: server down");
        Eq(OnlinePlayers.Url(new Settings { ServerAddress = "mnr.quackcraft.net" }), "https://mnr.quackcraft.net/api/online", "online: url");
        Eq(OnlinePlayers.Url(new Settings { ServerAddress = "10.0.0.5" }), null, "online: other servers have no list");
    }

    /// <summary>A track and an info file that belong together (both checksums right): what the track editor saves.</summary>
    static (byte[] trk, byte[] cmd) OwnTrack(uint id, string name, byte filler)
    {
        var trk = new byte[0x80]; Encoding.ASCII.GetBytes("QCMP").CopyTo(trk, 0); trk[0x60] = filler;
        var n = Encoding.UTF8.GetBytes(name); var cmd = new byte[0xB8 + n.Length + 1 + 3 & ~3];
        void Put(int o, ulong v, int bytes) { for (int i = 0; i < bytes; i++) cmd[o + i] = (byte)(v >> 8 * (bytes - 1 - i)); }
        Put(0, 0xBFDB1ACD, 4); Put(0x60, id, 4); Put(0x84, 1, 4); Put(0x98, 0xB8 - 0x98, 4); n.CopyTo(cmd, 0xB8);
        Put(0x50, CreationDownload.Crc64(trk), 8); Put(0x58, CreationDownload.CmdCheck(cmd), 8);
        return (trk, cmd);
    }

    // ------------------------------------------------------------------------------------------------------------ RoadTrip
    /// <summary>Repairing the 1.11 update, with a made-up package (unencrypted in effect: the test writes the same key stream).</summary>
    void RepairTests()
    {
        static byte[] Pkg(params (string Name, byte[] Data)[] files)
        {
            var data = new MemoryStream(); data.SetLength(files.Length * 32); var table = new byte[files.Length * 32];
            void Num(byte[] b, int at, ulong v, int n) { for (int i = 0; i < n; i++) b[at + i] = (byte)(v >> 8 * (n - 1 - i)); }
            uint Add(byte[] b) { data.Position = (data.Length + 15) & ~15L; var at = (uint)data.Position; data.Write(b); return at; }
            for (int i = 0; i < files.Length; i++) { var n = System.Text.Encoding.UTF8.GetBytes(files[i].Name); Num(table, i * 32, Add(n), 4); Num(table, i * 32 + 4, (ulong)n.Length, 4); Num(table, i * 32 + 8, Add(files[i].Data), 8); Num(table, i * 32 + 16, (ulong)files[i].Data.Length, 8); Num(table, i * 32 + 24, 3, 4); }
            data.Position = 0; data.Write(table); var d = data.ToArray();
            for (int b = 0; b * 16 < d.Length; b++) { var k = new byte[64]; Num(k, 56, (ulong)b, 8); var s = System.Security.Cryptography.SHA1.HashData(k); for (int i = 0; i < 16 && b * 16 + i < d.Length; i++) d[b * 16 + i] ^= s[i]; }
            var h = new byte[0xC0]; Num(h, 0, 0x7F504B47, 4); h[7] = 1; Num(h, 0x14, (ulong)files.Length, 4); Num(h, 0x18, (ulong)(h.Length + d.Length), 8); Num(h, 0x20, (ulong)h.Length, 8); Num(h, 0x28, (ulong)d.Length, 8);
            System.Text.Encoding.ASCII.GetBytes("UP9000-BCUS98167_00-MODNATIONKART002").CopyTo(h, 0x30); return [.. h, .. d];
        }
        byte[] A = [1, 2, 3], B = [.. Enumerable.Range(0, 5000).Select(i => (byte)i)], E = [9, 9]; var usr = Paths.InstalledUsrdir; var pkg = Path.Combine(Paths.Root, "update.pkg");
        string F(string n) => Path.Combine([usr, .. n.Split('/')]); byte[]? seen = null;
        PkgInstaller.Repaired Go() => PkgInstaller.Repair(pkg, Paths.Hdd0, Paths.ModsDir, b => seen = b);
        File.WriteAllBytes(pkg, Pkg(("PARAM.SFO", A), ("USRDIR/EBOOT.BIN", E), ("USRDIR/DATA/A.BIN", A), ("USRDIR/DATA/DEEP/B.BIN", B), ("USRDIR/DRM-1.EDAT", A)));
        var r = Go(); Eq(r.Checked, 3, "repair: files looked at"); Eq(r.Missing.Count, 3, "repair: all missing"); Check(r.Mod == null && seen!.SequenceEqual(E), "repair: no mod, program checked"); Check(File.ReadAllBytes(F("DATA/DEEP/B.BIN")).SequenceEqual(B) && !File.Exists(F("DRM-1.EDAT")), "repair: put back, no license");
        r = Go(); Check(r.Missing.Count + r.Changed.Count == 0 && !Directory.Exists(Paths.ModsDir) || r.Mod == null, "repair: nothing to do");
        var mine = (byte[])B.Clone(); mine[4000] ^= 1; File.WriteAllBytes(F("DATA/DEEP/B.BIN"), mine); File.Delete(F("DATA/A.BIN")); File.WriteAllBytes(F("EBOOT.BIN"), A); Write(F("DATA/OTHER.BIN"), "mine"); File.SetAttributes(F("DATA/DEEP/B.BIN"), FileAttributes.ReadOnly);
        r = Go(); Eq(string.Join(",", r.Changed), "EBOOT.BIN,DATA/DEEP/B.BIN", "repair: changed"); Eq(string.Join(",", r.Missing), "DATA/A.BIN", "repair: missing");
        Check(File.ReadAllBytes(F("DATA/DEEP/B.BIN")).SequenceEqual(B) && File.ReadAllBytes(F("EBOOT.BIN")).SequenceEqual(E) && File.ReadAllBytes(F("DATA/A.BIN")).SequenceEqual(A), "repair: right again"); Check(File.Exists(F("DATA/OTHER.BIN")), "repair: other files left alone");
        var mod = ModManager.Scan(new Settings()).Single(m => m.Folder == r.Mod); Check(!mod.Enabled && mod.FileCount == 1 && File.ReadAllBytes(Path.Combine(mod.FilesDir, "DATA", "DEEP", "B.BIN")).SequenceEqual(mine) && File.ReadAllBytes(Path.Combine(mod.Folder, "EBOOT.BIN.before")).SequenceEqual(A), "repair: the player's files kept as a mod, off");
        File.WriteAllBytes(F("DATA/A.BIN"), E); try { PkgInstaller.Repair(pkg, Paths.Hdd0, Paths.ModsDir, _ => throw new InvalidDataException("no")); Check(false, "repair: refuses a wrong program"); } catch (InvalidDataException) { } Check(File.ReadAllBytes(F("DATA/A.BIN")).SequenceEqual(E), "repair: nothing touched then");
        File.WriteAllBytes(pkg, Pkg(("USRDIR/EBOOT.BIN", E), ("USRDIR/../../../../out.bin", A))); try { Go(); Check(false, "repair: refuses a file outside"); } catch (InvalidDataException) { }
        Write(Paths.Eboot); var bad = ""; try { GameSetup.RepairUpdate(pkg, (_, _) => { }, default).GetAwaiter().GetResult(); } catch (Exception ex) { bad = ex.GetType().Name; } Check(bad != "", "repair: a made-up program is refused (" + bad + ")");
        if (Environment.GetEnvironmentVariable("MNR_TEST_USRDIR") is not { Length: > 0 } game) return;
        // as reported on 2027-01-01: one of the ModSpot's files was replaced by hand, so the new ModSpot couldn't be made
        foreach (var t in new[] { "THEME99", "THEME01", "THEME07" }) foreach (var f in Directory.GetFiles(Path.Combine(game, "DATA", "WORLD", "TRACKSTUDIO", t))) File.Copy(f, Mk(usr, "DATA", "WORLD", "TRACKSTUDIO", t, Path.GetFileName(f)));
        File.Copy(Path.Combine(game, "DATA", "ROM", "TRACK", "0000014A_T99_MODSPOT.TRK"), Mk(usr, "DATA", "ROM", "TRACK", "0000014A_T99_MODSPOT.TRK"), true); File.Copy(Path.Combine(game, "EBOOT.BIN"), F("EBOOT.BIN"), true);
        const string tex = "DATA/WORLD/TRACKSTUDIO/THEME99/THEME99TEXTUREPACK.PERM.BIN"; var right = File.ReadAllBytes(F(tex)); var other = (byte[])right.Clone(); other[1000000] ^= 255;
        // an update package with a changed picture file in it (also 2027-01-01): the repair finds nothing, the ModSpot is made from the disc's file
        const string chunks = "DATA/WORLD/TRACKSTUDIO/THEME99/CHUNKS.BIN"; string Disc(string n) => Mk([Path.Combine(Paths.Root, "extracted", "PS3_GAME", "USRDIR"), .. n.Split('/')]); string Out(string n) => Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(File.ReadAllBytes(Path.Combine([ModSpotHub.Folder, "files", .. n.Split('/')]))));
        Eq(ModSpotHub.Ensure(), null, "disc's file: made from right ones"); var asItIs = ModSpotHub.Files.Select(Out).ToArray(); ModSpotHub.Remove();
        File.WriteAllBytes(F(tex), other); File.WriteAllBytes(pkg, Pkg(("USRDIR/EBOOT.BIN", File.ReadAllBytes(F("EBOOT.BIN"))), ("USRDIR/" + tex, other))); r = GameSetup.RepairUpdate(pkg, (_, _) => { }, default).GetAwaiter().GetResult(); Eq(r.Changed.Count + r.Missing.Count, 0, "disc's file: the package has the changed one");
        File.WriteAllBytes(Disc(tex), right); Eq(ModSpotHub.Ensure(), null, "disc's file: taken"); Check(ModSpotHub.Files.Select(Out).SequenceEqual(asItIs), "disc's file: the same ModSpot as everyone's"); ModSpotHub.Remove();
        var chunk = File.ReadAllBytes(F(chunks)); var odd = (byte[])chunk.Clone(); odd[5000] ^= 255; File.WriteAllBytes(F(chunks), odd); File.WriteAllBytes(Disc(chunks), chunk); Eq(ModSpotHub.Ensure(), null, "disc's file: another kind of file, too"); Check(ModSpotHub.Files.Select(Out).SequenceEqual(asItIs), "disc's file: and the same ModSpot"); ModSpotHub.Remove();
        File.WriteAllBytes(Disc(chunks), odd); Check(ModSpotHub.Ensure()?.Contains("CHUNKS.BIN isn't the 1.11 update's own") == true && !ModSpotHub.Ready, "disc's file: changed there as well"); File.WriteAllBytes(F(chunks), chunk);
        File.WriteAllBytes(Disc(tex), other); Eq(ModSpotHub.Ensure(), null, "own pictures: made with them"); var with = ModSpotHub.Files.Select(Out).ToArray(); Check(Enumerable.Range(0, asItIs.Length).All(i => (with[i] == asItIs[i]) != ModSpotHub.Files[i].EndsWith("TEXTUREPACK.PERM.BIN")), "own pictures: nothing else differs"); ModSpotHub.Remove();
        File.WriteAllBytes(F(tex), other[..^16]); File.WriteAllBytes(Disc(tex), other[..^16]); Check(ModSpotHub.Ensure()?.Contains("TEXTUREPACK.PERM.BIN isn't") == true, "own pictures: not of another size"); Directory.Delete(Path.Combine(Paths.Root, "extracted"), true);
        other = other[..^16]; File.WriteAllBytes(F(tex), other); File.Delete(F("DATA/WORLD/TRACKSTUDIO/THEME99/THEME99TEXTUREPACK.PERM.IDX"));
        var why = ModSpotHub.Ensure(); Eq(why, "THEME99TEXTUREPACK.PERM.IDX isn't in the game's 1.11 update. THEME99TEXTUREPACK.PERM.BIN isn't the 1.11 update's own. \"Repair the 1.11 update\" on the Updates page puts that right, unless your update package has the same changed file in it.", "repair: the launcher names both");
        File.WriteAllBytes(pkg, Pkg(("USRDIR/EBOOT.BIN", File.ReadAllBytes(F("EBOOT.BIN"))), ("USRDIR/" + tex, right), ("USRDIR/DATA/WORLD/TRACKSTUDIO/THEME99/THEME99TEXTUREPACK.PERM.IDX", File.ReadAllBytes(Path.Combine(game, "DATA", "WORLD", "TRACKSTUDIO", "THEME99", "THEME99TEXTUREPACK.PERM.IDX")))));
        r = GameSetup.RepairUpdate(pkg, (_, _) => { }, default).GetAwaiter().GetResult(); Eq(r.Changed.Count + "/" + r.Missing.Count, "1/1", "repair: with the real program"); Check(File.ReadAllBytes(Path.Combine([r.Mod!, "files", .. tex.Split('/')])).SequenceEqual(other), "repair: the player's texture file kept");
        Eq(ModSpotHub.Ensure(), null, "repair: then the new ModSpot is made"); ModSpotHub.Remove();
    }

    /// <summary>The current ModSpot from the server, from a web server of the test's own (called with the game's files and the launcher's ModSpot in place).</summary>
    void ServerHubTests()
    {
        var (url, key) = (ModSpotServer.Url, ModSpotServer.Key); var dir = Path.Combine(Paths.LauncherData, "modspot-current");
        using var mine = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256); using var other = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256);
        byte[] first; using (var r = typeof(ModSpotHub).Assembly.GetManifestResourceStream("hub/modspot.hub")!) { first = new byte[r.Length]; r.ReadExactly(first); }
        byte[] raw; using (var z = new System.IO.Compression.BrotliStream(new MemoryStream(first, 8, first.Length - 8), System.IO.Compression.CompressionMode.Decompress)) { var m = new MemoryStream(); z.CopyTo(m); raw = m.ToArray(); }
        var second = ModSpotHub.Pack(raw); if (second.SequenceEqual(first)) second = [.. second, 0];   // the same ModSpot in another recipe file: another one to the launcher
        var port = new System.Net.Sockets.TcpListener(System.Net.IPAddress.Loopback, 0); port.Start(); int at = ((System.Net.IPEndPoint)port.LocalEndpoint).Port; port.Stop();
        var files = new System.Collections.Concurrent.ConcurrentDictionary<string, byte[]>(); var asked = new System.Collections.Concurrent.ConcurrentQueue<string>();
        using var web = new System.Net.HttpListener(); web.Prefixes.Add($"http://127.0.0.1:{at}/"); web.Start();
        void Serve() => Task.Run(async () => { try { while (true) { var c = await web.GetContextAsync(); var n = c.Request.Url!.AbsolutePath.TrimStart('/'); asked.Enqueue(n); if (files.TryGetValue(n, out var b)) c.Response.OutputStream.Write(b); else c.Response.StatusCode = 404; c.Response.Close(); } } catch (Exception) { } }); Serve();
        void Put(int number, byte[] recipe, System.Security.Cryptography.ECDsa by, string? file = null, int format = 1, string? after = null, string? sha = null)
        {
            file ??= "h" + number + ".hub"; files[file] = recipe;
            var hub = System.Text.Json.JsonSerializer.Serialize(new { format, number, name = "Hub " + number, author = "Ann", file, size = recipe.Length, sha256 = sha ?? Convert.ToHexStringLower(System.Security.Cryptography.SHA256.HashData(recipe)) });
            var sig = Convert.ToBase64String(by.SignData(System.Text.Encoding.UTF8.GetBytes(hub), System.Security.Cryptography.HashAlgorithmName.SHA256, System.Security.Cryptography.DSASignatureFormat.Rfc3279DerSequence));
            files["current.json"] = System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(new { hub = after == null ? hub : hub.Replace("Ann", after), sig });
        }
        var s = new Settings { OnlineEnabled = true }; string? Get() => ModSpotServer.Update(s).GetAwaiter().GetResult(); int? Known() => ModSpotServer.Known?.Number; string Stamp() => File.ReadAllText(Path.Combine(ModSpotHub.Folder, "version.txt"));
        try
        {
            using (var k = System.Security.Cryptography.ECDsa.Create()) { k.ImportSubjectPublicKeyInfo(Convert.FromBase64String(key), out _); Check(k.KeySize == 256, "server hub: the launcher's key can be read"); }
            ModSpotServer.Url = $"http://127.0.0.1:{at}/"; ModSpotServer.Key = Convert.ToBase64String(mine.ExportSubjectPublicKeyInfo());
            Eq(Get(), null, "server hub: none there"); Eq(Known(), null, "server hub: none known"); Check(ModSpotHub.Ensure(s) == null && !ModSpotHub.ToMake(s), "server hub: the launcher's own"); var own = Stamp();
            Put(1, second, mine); Get(); Eq(Known(), null, "server hub: the launcher's number is no news");
            foreach (var (what, put) in new (string, Action)[] { ("another's signature", () => Put(5, second, other)), ("changed after signing", () => Put(5, second, mine, after: "Bob")), ("a later format", () => Put(5, second, mine, format: 2)), ("a path for a name", () => Put(5, second, mine, "../h5.hub")), ("nonsense", () => files["current.json"] = [1, 2, 3]), ("too long", () => files["current.json"] = new byte[40000]), ("empty", () => files["current.json"] = "{}"u8.ToArray()) })
            { put(); Eq(Get(), null, "server hub: says nothing, " + what); Check(Known() == null && !Directory.Exists(dir), "server hub: not taken, " + what); }
            Put(5, second, mine, sha: new string('0', 64)); Check(Get()?.Contains("from before") == true && Known() == null, "server hub: damaged file"); Put(5, second, mine); files.TryRemove("h5.hub", out _); Check(Get()?.Contains("from before") == true && Known() == null, "server hub: file gone");
            s.OnlineEnabled = false; asked.Clear(); Put(2, second, mine); Get(); Check(asked.IsEmpty && Known() == null, "server hub: offline asks nobody"); s.OnlineEnabled = true;
            s.ServerAddress = "my.server"; Get(); Check(asked.IsEmpty && Known() == null, "server hub: another game server"); s.ServerAddress = new Settings().ServerAddress;
            Eq(Get(), null, "server hub: new one"); Check(Known() == 2 && ModSpotServer.Known!.Name == "Hub 2" && ModSpotServer.Known.Author == "Ann", "server hub: known"); Check(ModSpotHub.ToMake(s), "server hub: to make"); Eq(ModSpotHub.Ensure(s), null, "server hub: made"); Check(!ModSpotHub.ToMake(s) && Stamp() != own, "server hub: in place");
            Eq(GameRunner.Environment(s, []).GetValueOrDefault("MNR_MODS"), ModSpotHub.Folder, "server hub: the game gets it");
            asked.Clear(); Get(); Check(asked.SequenceEqual(["current.json"]), "server hub: only asked for once"); web.Stop(); Eq(Get(), null, "server hub: server away"); Check(Known() == 2 && !ModSpotHub.ToMake(s), "server hub: stays");
            s.OnlineEnabled = false; Check(!ModSpotHub.ToMake(s) && ModSpotHub.Ensure(s) == null, "server hub: offline too"); s.OnlineEnabled = true;
            s.ServerAddress = "my.server"; Check(ModSpotHub.ToMake(s) && ModSpotHub.Ensure(s) == null && Stamp() == own, "server hub: another game server has the launcher's"); s.ServerAddress = new Settings().ServerAddress; Check(ModSpotHub.Ensure(s) == null && Stamp() != own, "server hub: and back");
            web.Start(); Serve(); var bad = ModSpotHub.Pack([9, 9, 9, 9, 9, 9]); Put(3, bad, mine); Eq(Get(), null, "server hub: one that can't be made"); Check(ModSpotHub.Ensure(s)?.StartsWith("You have an older ModSpot this time") == true && Stamp() == own, "server hub: the launcher's instead"); Eq(GameRunner.Environment(s, []).GetValueOrDefault("MNR_MODS"), ModSpotHub.Folder, "server hub: the game gets that");
            Put(4, first, mine); Get(); Check(Known() == 4 && ModSpotHub.Ensure(s) == null && Stamp() == own, "server hub: back to the launcher's by number");
            File.WriteAllBytes(Path.Combine(dir, "h4.hub"), second); Eq(Known(), null, "server hub: changed on this PC"); Check(ModSpotHub.Ensure(s) == null && Stamp() == own, "server hub: then the launcher's");
        }
        finally { (ModSpotServer.Url, ModSpotServer.Key) = (url, key); if (Directory.Exists(dir)) Directory.Delete(dir, true); ModSpotHub.Ensure(); }
    }

    /// <summary>The player's own ModSpot offline (called with the game's files and the current ModSpot in place).</summary>
    void OwnHubTests()
    {
        byte[] raw; using (var r = typeof(ModSpotHub).Assembly.GetManifestResourceStream("hub/modspot.hub")!) { r.Position = 8; using var z = new System.IO.Compression.BrotliStream(r, System.IO.Compression.CompressionMode.Decompress); var m = new MemoryStream(); z.CopyTo(m); raw = m.ToArray(); }
        var design = System.Text.Encoding.UTF8.GetBytes("{\"name\":\"Mine\",\"items\":[],\"props\":[]}"); var id = ModSpotDesigns.Save(null, design, null);
        ModSpotDesigns.Entry E() => ModSpotDesigns.List().Single(h => h.Id == id); string? Mods(Settings q, params Mod[] l) => GameRunner.Environment(q, [.. l]).GetValueOrDefault("MNR_MODS");
        var s = new Settings { ServerAddress = "", OnlineEnabled = false, OwnModSpot = id }; Check(new Settings().OwnModSpot == "" && !E().Made && !E().Fresh, "own hub: not made yet");
        Check(ModSpotHub.Ensure(s)?.StartsWith("You have the current ModSpot this time, not your own") == true, "own hub: says it isn't there"); Eq(Mods(s), ModSpotHub.Folder, "own hub: the current one instead");
        try { ModSpotDesigns.Make(id, [1, 2, 3, 4, 5, 6]); Check(false, "own hub: refuses nonsense"); } catch (Exception) { } Check(!E().Made, "own hub: nothing kept of it");
        ModSpotDesigns.Make(id, raw); Check(E().Made && E().Fresh, "own hub: made"); Check(ModSpotHub.ToMake(s), "own hub: files still to make"); Eq(ModSpotHub.Ensure(s), null, "own hub: files made"); Check(!ModSpotHub.ToMake(s) && ModSpotHub.Ready, "own hub: both are there"); Eq(Mods(s), ModSpotHub.OwnFolder, "own hub: the game gets it");
        Check(ModSpotHub.Files.All(f => File.ReadAllBytes(Path.Combine([ModSpotHub.OwnFolder, "files", .. f.Split('/')])).SequenceEqual(File.ReadAllBytes(Path.Combine([ModSpotHub.Folder, "files", .. f.Split('/')])))), "own hub: right files");
        var same = new Mod { Folder = Path.Combine(Paths.ModsDir, "Same") }; Eq(Mods(s, same), ModSpotHub.OwnFolder + ";" + same.Folder, "own hub: before a mod with the same files");
        s.OnlineEnabled = true; Eq(Mods(s), ModSpotHub.Folder, "own hub: never online"); Check(ModSpotHub.Ensure(s) == null && !ModSpotHub.ToMake(s), "own hub: nothing to say online"); s.OnlineEnabled = false;
        s.NewModSpot = false; Eq(Mods(s), null, "own hub: the console's picked"); Eq(ModSpotHub.Ensure(s), null, "own hub: the console's, nothing to say"); s.NewModSpot = true;
        foreach (var odd in new[] { "../" + id, "hub-gone", "C:\\x", "hub.bin" }) { s.OwnModSpot = odd; Eq(Mods(s), ModSpotHub.Folder, "own hub: no such id " + odd); Check(ModSpotHub.Ensure(s) != null, "own hub: says so " + odd); } s.OwnModSpot = id;
        File.Delete(Path.Combine(ModSpotHub.OwnFolder, "files", "DATA", "WORLD", "TRACKSTUDIO", "THEME99", "CHUNKS.BIN")); Check(ModSpotHub.ToMake(s), "own hub: a file gone"); Eq(ModSpotHub.Ensure(s), null, "own hub: made again");
        ModSpotDesigns.Save(id, design, null); File.SetLastWriteTimeUtc(ModSpotDesigns.FileOf(id, "design.json")!, DateTime.UtcNow.AddSeconds(5)); Check(E().Made && !E().Fresh, "own hub: changed since"); Eq(Mods(s), ModSpotHub.OwnFolder, "own hub: still the one made before");
        ModSpotHub.RemoveOwn(); ModSpotDesigns.Delete(id); Eq(Mods(s), ModSpotHub.Folder, "own hub: deleted"); Check(!Directory.Exists(ModSpotHub.OwnFolder), "own hub: nothing left");
    }

    /// <summary>The new ModSpot. Making it needs the game's own files: with MNR_TEST_USRDIR (the 1.11 update's USRDIR) it is made
    /// and checked, without it only what happens when the files aren't there or are others.</summary>
    void HubTests()
    {
        var s = new Settings { ServerAddress = "" }; Check(s.NewModSpot, "hub: on by default");
        var why = ModSpotHub.Ensure(); Check(why != null && why.Contains("aren't in the game's 1.11 update") && why.Contains("Repair the 1.11 update"), "hub: no game files: " + why); Check(!ModSpotHub.Ready && !Directory.Exists(ModSpotHub.Folder) && !Directory.Exists(ModSpotHub.Folder + ".new"), "hub: nothing left behind");
        Check(!GameRunner.Environment(s, []).ContainsKey("MNR_MODS"), "hub: the game isn't told about one that isn't there");
        var usr = Paths.InstalledUsrdir; Write(Path.Combine(usr, "DATA", "ROM", "TRACK", "0000014A_T99_MODSPOT.TRK"), "another"); Check(ModSpotHub.Ensure()?.Contains("0000014A_T99_MODSPOT.TRK isn't the 1.11 update's own") == true, "hub: another file");
        if (Environment.GetEnvironmentVariable("MNR_TEST_USRDIR") is not { Length: > 0 } game) return;
        foreach (var t in new[] { "THEME99", "THEME01", "THEME07" }) foreach (var f in Directory.GetFiles(Path.Combine(game, "DATA", "WORLD", "TRACKSTUDIO", t))) File.Copy(f, Mk(usr, "DATA", "WORLD", "TRACKSTUDIO", t, Path.GetFileName(f)));
        File.Copy(Path.Combine(game, "DATA", "ROM", "TRACK", "0000014A_T99_MODSPOT.TRK"), Path.Combine(usr, "DATA", "ROM", "TRACK", "0000014A_T99_MODSPOT.TRK"), true);
        var clock = System.Diagnostics.Stopwatch.StartNew(); Eq(ModSpotHub.Ensure(), null, "hub: made"); Console.WriteLine($"hub made in {clock.ElapsedMilliseconds} ms"); Check(ModSpotHub.Ready && !Directory.Exists(ModSpotHub.Folder + ".new"), "hub: ready");
        Eq(GameRunner.Environment(s, [])["MNR_MODS"], ModSpotHub.Folder, "hub: the game gets it");
        var looks = new Mod { Folder = Path.Combine(Paths.ModsDir, "Looks") }; Write(Path.Combine(looks.FilesDir, "DATA", "X.BIN")); Eq(GameRunner.Environment(s, [looks])["MNR_MODS"], ModSpotHub.Folder + ";" + looks.Folder, "hub: with the player's mods");
        var same = new Mod { Folder = Path.Combine(Paths.ModsDir, "Same") }; Write(Path.Combine(same.FilesDir, "DATA", "WORLD", "TRACKSTUDIO", "THEME99", "CHUNKS.BIN")); Eq(GameRunner.Environment(new Settings { ServerAddress = "", OnlineEnabled = false }, [same])["MNR_MODS"], same.Folder, "hub: offline a mod with the same files wins"); Eq(GameRunner.Environment(new Settings { ServerAddress = "", OnlineEnabled = true }, [same])["MNR_MODS"].Split(';')[0], ModSpotHub.Folder, "hub: online the new one wins");
        Check(!GameRunner.Environment(new Settings { ServerAddress = "", OnlineEnabled = false, NewModSpot = false }, []).ContainsKey("MNR_MODS"), "hub: switched off"); Eq(GameRunner.Environment(new Settings { ServerAddress = "", OnlineEnabled = true, NewModSpot = false }, [])["MNR_MODS"], ModSpotHub.Folder, "hub: switched off, but online");
        File.Delete(Path.Combine(ModSpotHub.Folder, "files", "DATA", "WORLD", "TRACKSTUDIO", "THEME99", "CHUNKS.BIN")); Check(!ModSpotHub.Ready, "hub: a file gone"); Eq(ModSpotHub.Ensure(), null, "hub: made again"); Check(ModSpotHub.Ready, "hub: ready again");
        if (Environment.GetEnvironmentVariable("MNR_TEST_HUB_COPY") is { Length: > 0 } to) foreach (var f in ModSpotHub.Files) File.Copy(Path.Combine([ModSpotHub.Folder, "files", .. f.Split('/')]), Mk([to, .. f.Split('/')]), true);
        OwnHubTests();
        ServerHubTests();
        ModSpotHub.Remove(); Check(!ModSpotHub.Ready, "hub: removed");
    }

    void RoadTripTests()
    {
        var dir = Path.Combine(Paths.Root, "vita game"); string hdr = Path.Combine(dir, "data", "wad_game_all.hdr"), dat = Path.ChangeExtension(hdr, ".dat");
        string Fails(string path) { try { RoadTrip.Add(path); return ""; } catch (Exception ex) when (ex is InvalidDataException or FileNotFoundException) { return ex.Message; } }
        // an archive of the given files, as the game has it: folder > file nodes, a list of brothers each
        void Wad(params (string name, byte[] data)[] files)
        {
            var names = new List<byte>(); var nodes = new List<(uint name, uint size, ulong at, uint child, uint next)>(); var data = new List<byte>();
            uint Name(string s) { var at = (uint)names.Count; names.AddRange(System.Text.Encoding.ASCII.GetBytes(s)); names.Add(0); return at; }
            var tops = files.GroupBy(f => f.name.Split('/')[0]).ToList(); nodes.AddRange(tops.Select(t => (Name(t.Key), 0u, 0ul, 0u, 0u)));
            for (int i = 0; i < tops.Count; i++)
            {
                nodes[i] = nodes[i] with { child = (uint)nodes.Count, next = i + 1 < tops.Count ? (uint)i + 1 : uint.MaxValue }; var l = tops[i].ToList();
                for (int k = 0; k < l.Count; k++) { nodes.Add((Name(l[k].name.Split('/')[1]), (uint)l[k].data.Length, (ulong)data.Count, 0, k + 1 < l.Count ? (uint)nodes.Count + 1 : uint.MaxValue)); data.AddRange(l[k].data); }
            }
            var o = new MemoryStream(); var w = new BinaryWriter(o); w.Write((uint)nodes.Count); w.Write((uint)(8 + 32 * nodes.Count)); foreach (var n in nodes) { w.Write(n.name); w.Write(n.size); w.Write(n.at); w.Write(n.child); w.Write(n.next); w.Write(0ul); } w.Write(names.ToArray());
            Directory.CreateDirectory(Path.GetDirectoryName(hdr)!); File.WriteAllBytes(hdr, o.ToArray()); File.WriteAllBytes(dat, data.ToArray());
        }
        Check(Fails(dir).StartsWith("Not found"), "road trip: no folder"); Directory.CreateDirectory(dir); Check(Fails(dir).StartsWith("There is no Road Trip game here"), "road trip: an empty folder");
        Wad(("a/one.bin", [1, 2, 3]), ("a/two.bin", [4]), ("b/three.bin", [5, 6]));
        using (var wad = new RoadTrip.Wad(hdr)) { Eq(wad.Count, 3, "road trip: the archive's files"); Eq(string.Join(",", wad.Read("/b/three.bin")), "5,6", "road trip: a file of it"); Eq(string.Join(",", wad.Read("/a/two.bin")), "4", "road trip: a brother"); Check(!wad.Has("/a"), "road trip: folders aren't files"); }
        Check(Fails(dir).Contains("weapons can't be read"), "road trip: an archive of something else");
        File.WriteAllBytes(dat, [1]); using (var wad = new RoadTrip.Wad(hdr)) { bool cut = false; try { wad.Read("/b/three.bin"); } catch (InvalidDataException) { cut = true; } Check(cut, "road trip: a cut archive"); }
        var noise = new byte[4000]; new Random(5).NextBytes(noise); File.WriteAllBytes(hdr, noise); Check(Fails(dir).Contains("damaged or not decrypted"), "road trip: an encrypted header");
        File.Delete(dat); Check(Fails(dir).StartsWith("There is no Road Trip game here"), "road trip: a header alone");
        Check(!Directory.Exists(RoadTrip.Folder) && !Directory.Exists(RoadTrip.Folder + ".new"), "road trip: nothing left behind by a failed import");

        // what the game gets
        var s = new Settings { ServerAddress = "" }; Check(!GameRunner.Environment(s, []).ContainsKey("MNR_RT_ITEMS"), "road trip: nothing without files");
        Write(RoadTrip.WeaponsFile); Check(RoadTrip.Outdated && !GameRunner.Environment(s, []).ContainsKey("MNR_RT_ITEMS"), "road trip: an older launcher's files"); Write(Path.Combine(RoadTrip.Folder, "version.txt"), (RoadTrip.Version - 1).ToString()); Check(RoadTrip.Outdated && !GameRunner.Environment(s, []).ContainsKey("MNR_RT_ITEMS"), "road trip: files of the version before"); Write(Path.Combine(RoadTrip.Folder, "version.txt"), RoadTrip.Version.ToString()); Check(RoadTrip.Ready, "road trip: ready");
        var env = GameRunner.Environment(s, []); Eq((env["MNR_RT_ITEMS"], env["MNR_MODS"]), (RoadTrip.WeaponsFile, RoadTrip.Folder), "road trip: the game's settings");
        var mod = new Mod { Folder = Path.Combine(Paths.ModsDir, "Other") }; Directory.CreateDirectory(mod.Folder); Eq(GameRunner.Environment(s, [mod])["MNR_MODS"], RoadTrip.Folder + ";" + mod.Folder, "road trip: before the mods");
        RoadTrip.Remove(); env = GameRunner.Environment(s, []); Check(!env.ContainsKey("MNR_RT_ITEMS") && !env.ContainsKey("MNR_MODS"), "road trip: nothing once removed");
        Check(!RoadTrip.Ready && !RoadTrip.Outdated, "road trip: removed");
        // its tracks and landmarks: the numbers are the game's own (THEMEDEFS.XML, the locks of its DLC tracks)
        Check(RoadTrip.IsTrack(0x200) && RoadTrip.IsTrack(0x21D) && !RoadTrip.IsTrack(0x1FF) && !RoadTrip.IsTrack(0x21E), "road trip: which tracks"); Eq(RoadTrip.TrackName(0x207), "Tour2Race3", "road trip: a track's name");
        Eq(string.Join(",", RoadTrip.Locks(0x201).Select(x => x.ToString("x8"))), "e56bc03d,a471b8a6", "road trip: a track's locks"); Eq(RoadTrip.Locks(0x205).Length, 0, "road trip: a track without DLC"); Eq(RoadTrip.Locks(288).Length, 0, "road trip: not one of its tracks");
        for (uint id = RoadTrip.FirstTrack; id <= RoadTrip.LastTrack; id++) Check(RoadTrip.Locks(id).Distinct().Count() == RoadTrip.Locks(id).Length, "road trip: locks of " + id);
        var meta = new byte[0xC6]; new byte[] { 0xBF, 0xDB, 0x1A, 0xCD }.CopyTo(meta, 0); meta[0x9B] = 0xB8 - 0x98; "Name"u8.CopyTo(meta.AsSpan(0xB8)); var locked = CreationDownload.WithLocks(meta, RoadTrip.Locks(0x201));
        Eq(locked.Length, 0xC8 + 8, "road trip: the locks are added"); Eq(Convert.ToHexString(locked.AsSpan(0x90 + locked[0x93], 8)), "E56BC03DA471B8A6", "road trip: where the metadata says"); Eq(locked[7], (byte)(locked.Length - 16), "road trip: its size"); Eq(CreationDownload.TextInCmd(locked, 0), "Name", "road trip: its texts stay");
        Eq(System.Buffers.Binary.BinaryPrimitives.ReadUInt64BigEndian(locked.AsSpan(0x58)), CreationDownload.CmdCheck(locked), "road trip: its check"); Check(ReferenceEquals(CreationDownload.WithLocks(meta, []), meta), "road trip: no locks, no change");
        Check(RoadTrip.WorldFile("WORLD/TRACKSTUDIO/GLOBAL/CHUNKS.BIN") == null, "road trip: no landmarks without files");
    }

    // ------------------------------------------------------------------------------------------------------------ VitaImport
    void VitaImportTests()
    {
        var save = Path.Combine(Paths.Root, "vita", "PCSA00001", "DATA");
        void Put(string dir, uint id, string name, uint state, byte filler, Action<byte[], byte[]>? spoil = null)
        {
            var trk = OwnTrack(id, name, filler).trk; var cmd = FullCmd(id, name, "VitaName", 1, state, trk); spoil?.Invoke(trk, cmd);
            var stem = Path.Combine(save, dir, "TRACK", $"{id:X8}_{name.Replace(" ", "").ToUpperInvariant()}"); Directory.CreateDirectory(Path.GetDirectoryName(stem)!);
            File.WriteAllBytes(stem + ".TRK", trk); File.WriteAllBytes(stem + ".CMD", cmd); File.WriteAllBytes(stem + ".PNG", Png(256, 256, SKColors.Green));
        }
        Put("LOCAL", 5000, "Loop One", 0, 1); Put("LOCAL", 5001, "Loop Two", 0, 2); Put("LOCAL", 70000, "Shared", 2, 3);
        Put("LOCAL", 5002, "Bad Data", 0, 4, (t, c) => t[0x70] ^= 1); Put("LOCAL", 5003, "Not One", 0, 5, (t, c) => t[0] = 0); Put("LOCAL", 5004, "Cut", 0, 6, (t, c) => { c[0x98] = 0x7F; });
        Put("DOWNLOAD-NGP", 80000, "Theirs", 3, 7);
        var zip = Path.Combine(Paths.Root, "vita.zip"); System.IO.Compression.ZipFile.CreateFromDirectory(Path.Combine(Paths.Root, "vita"), zip);
        var r = VitaImport.Import(Path.Combine(Paths.Root, "vita"), "Me");
        Eq(string.Join(",", r.Added), "Loop One,Loop Two,Shared", "vita: the player's own tracks"); Eq(r.Others, 1, "vita: others' are left out"); Eq(r.Failed.Count, 3, "vita: damaged ones: " + string.Join(" / ", r.Failed));
        var l = CreationLibrary.Scan(["Me"]); Eq(l.Count, 3, "vita: three in the game"); Check(l.All(c => c is { Area: "LOCAL", Kind: "Track", Mine: true, Creator: "Me", Files.Count: 4 } && c.Problems.Count == 0), "vita: whole: " + string.Join(" ", l.SelectMany(c => c.Problems)));
        Eq(string.Join(",", l.Select(c => c.Id).Order()), "5000,5001,5002", "vita: numbers of the game's own");
        foreach (var c in l)
        {
            var trk = File.ReadAllBytes(c.Stem + ".TRK"); Check(VitaImport.Marked(trk), "vita: marked"); Check(CreationDownload.Valid(File.ReadAllBytes(c.Stem + ".CMD"), trk), "vita: signed again");
        }
        Check(!VitaImport.Marked(OwnTrack(5000, "x", 1).trk), "vita: others aren't marked");
        r = VitaImport.Import(zip); Eq((r.Added.Count, r.Had.Count, r.Others), (0, 3, 1), "vita: the same again, from a zip");
        Eq(CreationLibrary.Scan([]).Count, 3, "vita: not added twice");
        var none = Path.Combine(Paths.Root, "none"); Directory.CreateDirectory(none); var said = ""; try { VitaImport.Import(none); } catch (InvalidDataException e) { said = e.Message; } Check(said.StartsWith("No tracks here"), "vita: a folder without tracks");
    }
    /// <summary>The recorded races: reading the list, keeping, importing and handing one to the viewer; the settings that go with them.</summary>
    void ReplayTests()
    {
        static byte[] Race(string track, string date, bool done = true)
        {
            var m = new MemoryStream(); void Part(string tag, object o) { var b = JsonSerializer.SerializeToUtf8Bytes(o); m.Write(Encoding.ASCII.GetBytes(tag)); m.Write(BitConverter.GetBytes(b.Length)); m.Write(b); }
            m.Write("MNRP"u8); m.Write([1, 0, 0, 0]);
            for (int i = 0; i < 2; i++) Part("RACR", new { slot = i, name = "Racer " + i });
            Part("DATA", 1);
            if (done) Part("INFO", new { file = @"DATA\TRACKS\" + track + ".TRK", track = 288, date, length = 61.5, type = 1, online = false, extreme = true, racers = Enumerable.Range(0, 2).Select(i => new { slot = i, type = i == 0 ? 1 : 3, place = 2 - i, time = 60.0 + i, best = 30.0, finished = true }) });
            return m.ToArray();
        }
        void Put(string path, byte[] d) { Directory.CreateDirectory(Path.GetDirectoryName(path)!); File.WriteAllBytes(path, d); }
        var dir = Replays.Folder; Eq(Replays.List().Count, 0, "replays: none yet");
        Put(Path.Combine(dir, "race_a.mnrreplay"), Race("T1_DriftParadise", "2026-12-28 10:00:00")); Put(Path.Combine(dir, "race_b.mnrreplay"), Race("00000120_T1_ModCircuit", "2026-12-28 11:00:00"));
        Put(Path.Combine(dir, "race_c.mnrreplay"), Race("X", "2026-12-28 12:00:00", done: false)); Put(Path.Combine(dir, "race_d.mnrreplay"), "not one"u8.ToArray()); Put(Path.Combine(dir, "race_e.mnrreplay.part"), Race("X", "2026-12-28 13:00:00"));
        var l = Replays.List(); Eq(l.Count, 2, "replays: only the complete ones"); Eq(l[0].Track, "Mod Circuit", "replays: newest first, plain track name"); Eq(l[1].Track, "Drift Paradise", "replays: words apart");
        Eq(l[0].Racers[0].Name, "Racer 1", "replays: by place"); Eq(l[0].Extreme, true, "replays: extreme"); Eq(l[0].Length, 61.5, "replays: length"); Eq(l[0].Saved, false, "replays: not kept yet");
        Eq(Replays.Save("race_a.mnrreplay", "My: best/lap?"), "My bestlap.mnrreplay", "replays: a safe file name"); Eq(Replays.List().Single(i => i.Saved).Name, "My bestlap", "replays: its name"); Check(!File.Exists(Path.Combine(dir, "race_a.mnrreplay")), "replays: moved, not copied");
        Eq(Replays.Save("race_b.mnrreplay", "My bestlap"), "My bestlap (2).mnrreplay", "replays: never over another"); Eq(Replays.Save("My bestlap.mnrreplay", "My bestlap"), "My bestlap.mnrreplay", "replays: the same name again");
        Eq(Replays.Find(@"..\settings.json"), null, "replays: no way out of the folder"); Eq(Replays.Find("race_d.txt"), null, "replays: only replays");
        var friend = Path.Combine(Paths.Root, "friend", "Nice.mnrreplay"); Put(friend, Race("T2_FarmYard", "2026-12-01 10:00:00")); Eq(Replays.Import(friend), "Nice.mnrreplay", "replays: import"); Eq(Replays.Import(friend), "Nice (2).mnrreplay", "replays: import twice"); Check(File.Exists(friend), "replays: the friend's file stays");
        Put(friend, Race("X", "", done: false)); var threw = false; try { Replays.Import(friend); } catch (InvalidDataException) { threw = true; } Check(threw, "replays: an incomplete one is refused");
        Replays.Delete("Nice (2).mnrreplay"); Eq(Replays.List().Count, 3, "replays: deleted");
        var s = new Settings(); using (var ed = new TrackEditor(() => s))
        {
            using var web = new HttpClient(new HttpClientHandler { UseCookies = true }); using var stranger = new HttpClient(); var at = $"http://127.0.0.1:{ed.Port}";
            Check(web.GetStringAsync(ed.ReplayUrl("Nice.mnrreplay")).GetAwaiter().GetResult().Contains("replayview.js"), "replays: the viewer's page");
            Eq(web.GetByteArrayAsync(at + "/api/replay?file=Nice.mnrreplay").GetAwaiter().GetResult().Length, Race("T2_FarmYard", "2026-12-01 10:00:00").Length, "replays: handed to the viewer");
            using var no = stranger.GetAsync(at + "/api/replay?file=Nice.mnrreplay").GetAwaiter().GetResult(); Eq((int)no.StatusCode, 403, "replays: no key, no file");
        }
        Eq(GameRunner.Environment(s, [])["MNR_REPLAYS"], "10", "replays: the last ten by default"); Check(!GameRunner.Environment(s, []).ContainsKey("MNR_SPEEDO"), "speedometer: off by default");
        Eq(GameRunner.Environment(new Settings { Speedometer = "mph" }, [])["MNR_SPEEDO"], "mph", "speedometer: mph"); Check(!GameRunner.Environment(new Settings { Speedometer = "knots" }, []).ContainsKey("MNR_SPEEDO"), "speedometer: only the two units");
    }

    /// <summary>The 3D track editor's server: who it answers, what of the game it hands out, and how it saves a track.</summary>
    void TrackEditorTests()
    {
        var update = Path.Combine(Paths.InstalledUsrdir, "DATA"); var disc = Path.Combine(Paths.GameData, "USRDIR", "DATA");
        Write(Path.Combine(update, "WORLD", "TRACKSTUDIO", "THEME01", "MODELS.BIN"), "0123456789");
        Write(Path.Combine(disc, "WORLD", "TRACKSTUDIO", "GLOBAL", "MODELS.BIN"), "disc");
        Write(Path.Combine(update, "SECRET.BIN"), "no"); Write(Path.Combine(update, "GLOBAL-KART", "OTHER.BIN"), "no");
        Write(Path.Combine(update, "GLOBAL-KART", "TEXTUREPACK.PERM.BIN"), "noise"); Write(Path.Combine(update, "GLOBAL-KART", "TEXTUREPACK.PERM.BIN.OLD"), "no");
        Write(Path.Combine(update, "ANIMATION", "KART.BIN"), "moves"); Write(Path.Combine(disc, "GLOBAL", "ACT", "KARTBLEND.BTR"), "blends"); Write(Path.Combine(update, "GLOBAL", "ACT", "ROBOTOYLITE.ACT"), "rules"); Write(Path.Combine(update, "GLOBAL", "ACT", "ROBOTOY.AUD"), "faces"); Write(Path.Combine(update, "GLOBAL", "ACT", "KART.AUD"), "no");
        var s = new Settings();
        using var ed = new TrackEditor(() => s);
        using var web = new HttpClient(new HttpClientHandler { UseCookies = true, AllowAutoRedirect = true });
        using var stranger = new HttpClient(new HttpClientHandler { AllowAutoRedirect = false });
        var at = $"http://127.0.0.1:{ed.Port}";
        int Code(HttpClient c, string path, Action<HttpRequestMessage>? more = null, HttpMethod? how = null) { var q = new HttpRequestMessage(how ?? HttpMethod.Get, at + path); more?.Invoke(q); using var r = c.Send(q); return (int)r.StatusCode; }
        string Text(string path) => web.GetStringAsync(at + path).GetAwaiter().GetResult();
        (int code, JsonElement body) Post(string path, object o) { using var r = web.PostAsync(at + path, new StringContent(JsonSerializer.Serialize(o), Encoding.UTF8, "application/json")).GetAwaiter().GetResult(); return ((int)r.StatusCode, JsonDocument.Parse(r.Content.ReadAsStringAsync().GetAwaiter().GetResult()).RootElement); }

        Eq(Code(stranger, "/"), 403, "editor: no key, no page");
        Eq(Code(stranger, "/?t=" + new string('0', 48)), 403, "editor: a wrong key");
        Eq(Code(stranger, "/api/tracks"), 403, "editor: no key, no list");
        Check(web.GetStringAsync(ed.Url).GetAwaiter().GetResult().Contains("<html", StringComparison.OrdinalIgnoreCase), "editor: the key opens the page");
        Eq(Code(web, "/js/app.js"), 200, "editor: the cookie is enough from then on");
        Eq(Code(web, "/fonts/ModNationTitle.ttf"), 200, "editor: the launcher's fonts");
        foreach (var n in new[] { "empty", "drew" }) { using var r = web.GetAsync(at + $"/js/hub/{n}.jpg").GetAwaiter().GetResult(); Eq((int)r.StatusCode + " " + r.Content.Headers.ContentType, "200 image/jpeg", "editor: the picture of a starting point, " + n); }
        Eq(Code(web, "/api/tracks", q => q.Headers.Add("Origin", "https://example.com")), 403, "editor: another site");
        Eq(Code(web, "/api/tracks", q => q.Headers.Host = "example.com"), 403, "editor: another host name");

        Eq(Text("/game/WORLD/TRACKSTUDIO/THEME01/MODELS.BIN"), "0123456789", "editor: a model pack of the update");
        Eq(Text("/game/WORLD/TRACKSTUDIO/GLOBAL/MODELS.BIN"), "disc", "editor: a model pack of the disc");
        using (var q = new HttpRequestMessage(HttpMethod.Get, at + "/game/WORLD/TRACKSTUDIO/THEME01/MODELS.BIN"))
        {
            q.Headers.Range = new System.Net.Http.Headers.RangeHeaderValue(3, 5); using var r = web.Send(q);
            Eq(((int)r.StatusCode, r.Content.ReadAsStringAsync().GetAwaiter().GetResult()), (206, "345"), "editor: a part of a pack");
        }
        Eq(Code(web, "/game/GLOBAL-KART/TEXTUREPACK.PERM.BIN"), 200, "editor: the pictures behind the noise brushes");
        Eq((Text("/game/ANIMATION/KART.BIN"), Text("/game/GLOBAL/ACT/ROBOTOYLITE.ACT"), Text("/game/GLOBAL/ACT/KARTBLEND.BTR"), Text("/game/GLOBAL/ACT/ROBOTOY.AUD")), ("moves", "rules", "blends", "faces"), "editor: how the racers move");
        // a character of two parts, by the number its pictures have: the parts' numbers in the game's order, then the four before them
        var who = new byte[0x40 + 2 * 0x114]; for (var i = 0; i < who.Length; i++) who[i] = (byte)(i * 7 % 251); foreach (var a0 in new[] { 0x40, 0x154 }) new byte[] { 0x52, 0x88, 0xbf, 0x5b }.CopyTo(who, a0);
        var order = new[] { 0x40, 0x154 }.SelectMany(a0 => who[(a0 + 0x50)..(a0 + 0xe4)].Concat(who[(a0 + 0xfc)..(a0 + 0x114)])).Concat(who[0x30..0x40]).ToArray(); var number = CreationDownload.Crc64(order, 0);
        Eq(GameCharacters.KeyOf(who), number, "characters: the number of a plain one"); var packed = new byte[0x40 + who.Length + (who.Length + 31) / 32]; "QCMP"u8.CopyTo(packed); packed[11] = 0x40; packed[0x1e] = (byte)(who.Length >> 8); packed[0x1f] = (byte)who.Length;
        for (int i = 0, o = 0x40; i < who.Length; i += 32) { var n = Math.Min(32, who.Length - i); packed[o++] = (byte)(n - 1); who.AsSpan(i, n).CopyTo(packed.AsSpan(o)); o += n; }
        Eq(GameCharacters.KeyOf(packed), number, "characters: the number of a packed one"); Eq(GameCharacters.KeyOf([1, 2, 3]), 0ul, "characters: anything else"); Eq(GameCharacters.KeyOf(packed[..200]), 0ul, "characters: a file cut short");
        Eq(Code(web, $"/api/res/character/{number:X16}"), 404, "characters: not there yet"); var home = Path.Combine(Paths.CreationsData, "DOWNLOAD", "CHARACTER"); Directory.CreateDirectory(home); File.WriteAllBytes(Path.Combine(home, "00001388_BEAR.SAV"), packed);
        Check(web.GetByteArrayAsync($"{at}/api/res/character/{number:X16}").GetAwaiter().GetResult().AsSpan().SequenceEqual(packed), "characters: found among those from the server"); Eq(Code(stranger, $"/api/res/character/{number:X16}"), 403, "characters: no key, no character"); Eq(Code(web, "/api/res/character/0000000000000000"), 404, "characters: no number");
        foreach (var bad in new[] { "SECRET.BIN", "GLOBAL/ACT/KART.AUD", "GLOBAL-KART/OTHER.BIN", "GLOBAL-KART/TEXTUREPACK.PERM.BIN.OLD", "WORLD/TRACKSTUDIO/..%2f..%2fSECRET.BIN", "WORLD/TRACKSTUDIO/..%5c..%5cSECRET.BIN", "WORLD/TRACKSTUDIO//THEME01/MODELS.BIN" })
            Eq(Code(web, "/game/" + bad), 404, "editor: not handed out: " + bad);

        var mine = Path.Combine(Paths.CreationsData, "LOCAL", "TRACK");
        object Req((byte[] trk, byte[] cmd) t, uint? id) => new { id, trk = Convert.ToBase64String(t.trk), cmd = Convert.ToBase64String(t.cmd) };
        Eq(JsonDocument.Parse(Text("/api/nextid")).RootElement.GetProperty("id").GetUInt32(), 5000u, "editor: the first id");
        var a = OwnTrack(5000, "My Track", 1);
        Eq(Post("/api/save", Req(a, null)).code, 200, "editor: a track saved");
        Eq(Names(mine), new[] { "00001388_MYTRACK.CMD", "00001388_MYTRACK.TRK" }, "editor: its files, named as the game names them");
        Eq(JsonDocument.Parse(Text("/api/nextid")).RootElement.GetProperty("id").GetUInt32(), 5001u, "editor: the next id");
        Eq(Post("/api/save", Req(OwnTrack(5000, "Other", 2), null)).code, 500, "editor: another track doesn't replace it");
        Eq(Post("/api/save", Req((a.trk, OwnTrack(5000, "My Track", 9).cmd), 5000)).code, 500, "editor: wrong checksums refused");
        Eq(Post("/api/save", Req(OwnTrack(4999, "Low", 1), null)).code, 500, "editor: an id that isn't the player's own refused");
        Eq(Names(mine).Length, 2, "editor: nothing written by the refused ones");
        Eq(Post("/api/save", Req(OwnTrack(5000, "New Name", 3), 5000)).code, 200, "editor: saved again under a new name");
        Eq(Names(mine), new[] { "00001388_NEWNAME.CMD", "00001388_NEWNAME.TRK" }, "editor: the old files are gone");
        var kept = Path.Combine(Paths.LauncherData, "track-editor", "versions", "00001388");
        Check(Directory.GetFiles(kept, "*.TRK") is [var one] && File.ReadAllBytes(one).AsSpan().SequenceEqual(a.trk), "editor: the replaced version is kept");
        Eq(Encoding.UTF8.GetString(web.GetByteArrayAsync(at + "/api/track/mine/5000/trk").GetAwaiter().GetResult(), 0, 4), "QCMP", "editor: the track read back");

        Eq(Code(web, "/api/store/draft-1", q => q.Content = new StringContent("{\"name\":\"Half done\"}"), HttpMethod.Put), 200, "editor: a draft kept");
        Check(Text("/api/store").Contains("Half done"), "editor: drafts listed by name");
        Eq(Code(web, "/api/store/..%2fsettings"), 404, "editor: a draft's key can't leave its folder");
        Check(ed.InUse, "editor: in use while a window talks to it");
        Post("/api/bye", new { });
        Check(!ed.InUse, "editor: not in use after the window closed");

        Eq(Code(stranger, "/api/clipboard"), 403, "editor: only the editor reads it");
        using (var q = new HttpRequestMessage(HttpMethod.Get, ed.InsideUrl("mine-5000", true))) { using var r = stranger.Send(q); Eq(r.Headers.Location?.OriginalString, "/?app=1&open=mine-5000", "editor: a track asked for comes before the last one"); }
        using (var q = new HttpRequestMessage(HttpMethod.Get, ed.InsideUrl(null, true))) { using var r = stranger.Send(q); Eq(r.Headers.Location?.OriginalString, "/?app=1&resume=1", "editor: going on with the last track"); }
        using (var q = new HttpRequestMessage(HttpMethod.Get, ed.InsideUrl("mine-1%0d%0aX-Bad:%201", false))) { using var r = stranger.Send(q); Eq(r.Headers.Location?.OriginalString, "/?app=1", "editor: only a track's name goes into the address"); }
        bool? editing = null; ed.Editing += on => editing = on;
        Post("/api/state", new { editing = true }); Eq(editing, true, "editor: says when a track is open");
        ed.Clipboard = () => Task.FromResult<string?>("text"); Check(Text("/api/clipboard").Contains("text"), "editor: paste reads the clipboard");
        TrackEditor.Left Leave(string? says, object? answer, bool wait = true)
        {
            bool asked = false;
            var t = ed.Leave(() => { if (answer != null) _ = Task.Run(() => Post("/api/left", answer)); return Task.FromResult(says); }, () => asked = true, TimeSpan.FromSeconds(wait ? 10 : 0.2));
            var l = t.GetAwaiter().GetResult(); Eq(asked, says == "ask", "editor: the launcher knows whether the player is asked"); return l;
        }
        Eq(Leave("", null), new TrackEditor.Left(true), "editor: nothing loaded, nothing to wait for");
        Eq(Leave("wait", new { ok = true, resume = true, name = "A" }), new TrackEditor.Left(true, Resume: true, Name: "A"), "editor: left with a track open");
        Eq(Leave("ask", new { ok = true, stay = true }).Stay, true, "editor: the player stays");
        Eq(Leave("wait", null, false).Ok, false, "editor: no answer");

        int port = ed.Port; var url = ed.Url; ed.Dispose();
        using var again = new TrackEditor(() => s);
        Eq((again.Port, again.Url), (port, url), "editor: an open window finds it again after a restart");
    }

    /// <summary>"Why isn't online working?": each thing that can be wrong gives its own answer.</summary>
    void OnlineChecks()
    {
        Settings Good()
        {
            var s = new Settings { OnlineEnabled = true };
            var a = Accounts.AddOrUpdate(s, "Tester", "derived-secret", "TOKEN123", ""); s.ActiveAccount = a.Id;
            return s;
        }
        OnlineCheck.Result Run(Settings s, Action<OnlineCheck>? with = null)
        {
            var c = new OnlineCheck { SignIn = _ => true, CanConnect = (_, _) => true, PortFree = _ => true, GameRunning = () => false, LastSignIn = () => null,
                                      ServerSays = _ => Task.FromResult<OnlinePlayers.List?>(new(0, Array.Empty<OnlinePlayers.Player>())) };
            with?.Invoke(c);
            return c.Run(s).GetAwaiter().GetResult();
        }
        var r = Run(Good()); Check(r.Good && r.Answer.StartsWith("Everything") && r.Steps.Count == 5 && r.Steps.All(x => x.State == OnlineCheck.State.Ok), "online check: all fine");
        r = Run(new Settings { OnlineEnabled = true }); Check(!r.Good && r.Answer.Contains("no RPCN account"), "online check: no account");
        var s = Good(); s.ActiveAccount = ""; Eq(Run(s).Fix, OnlineCheck.Fix.UseAccount, "online check: no account in use");
        s = Good(); s.Accounts[0].RpcnPasswordProtected = ""; Check(Run(s).Answer.Contains("No password is saved"), "online check: no password");
        s = Good(); s.OnlineEnabled = false; Eq(Run(s).Fix, OnlineCheck.Fix.TurnOnline, "online check: switched off");
        foreach (var (code, says) in new (byte, string)[] { (5, "refused"), (6, "already signed in"), (7, "no account named"), (8, "password"), (9, "token"), (4, "too many"), (24, "RPCN") })
            Check(Run(Good(), c => c.SignIn = _ => throw new RpcnException(code, "RPCN refused")).Answer.Contains(says), $"online check: RPCN error {code}");
        Eq(Run(Good(), c => c.SignIn = _ => throw new RpcnException(9, "")).Fix, OnlineCheck.Fix.ResendToken, "online check: the token's button");
        Eq(Run(Good(), c => c.SignIn = _ => throw new IOException("RPCN speaks protocol 35; the launcher speaks 34.")).Fix, OnlineCheck.Fix.Update, "online check: launcher too old");
        Check(Run(Good(), c => c.SignIn = _ => throw new IOException("Couldn't reach np.rpcs3.net:31313.")).Answer.Contains("can't reach RPCN"), "online check: no way to RPCN");
        Check(Run(Good(), c => c.SignIn = _ => throw new RpcnKeyException("x:1", "k")).Answer.Contains("certificate"), "online check: certificate");
        Check(Run(Good(), c => { c.CanConnect = (_, _) => false; c.ServerSays = _ => Task.FromResult<OnlinePlayers.List?>(new(0, Array.Empty<OnlinePlayers.Player>(), false)); }).Answer.Contains("down"), "online check: server down");
        Check(Run(Good(), c => c.CanConnect = (_, _) => false).Answer.Contains("this PC can't reach it"), "online check: blocked on the way");
        Check(Run(Good(), c => c.CanConnect = (_, p) => p != 10501).Answer.Contains("port 10501)"), "online check: one port blocked");
        s = Good(); s.ServerAddress = "example.test"; Eq(Run(s, c => c.CanConnect = (_, _) => false).Fix, OnlineCheck.Fix.DefaultServer, "online check: another server that is gone");
        Check(Run(Good(), c => c.PortFree = _ => false).Answer.Contains("3658"), "online check: race port taken");
        r = Run(Good(), c => { c.GameRunning = () => true; c.SignIn = _ => throw new Exception("not while playing"); c.PortFree = _ => false; }); Check(r.Good && r.Answer.Contains("while the game is running"), "online check: game running");
        r = Run(Good(), c => c.LastSignIn = () => "2026-12-28 01:00:00 RPCN sign-in failed: RPCN refused the ticket."); Check(r.Good && r.Steps[^1].Text.EndsWith("RPCN refused the ticket."), "online check: the game's last try");
        var text = OnlineCheck.AsText(Run(Good(), c => c.SignIn = _ => throw new RpcnException(8, ""))); Check(text.Contains("[PROBLEM]") && !text.Contains("derived-secret") && !text.Contains("TOKEN123"), "online check: nothing secret in the copied text");
    }

    /// <summary>RPCN's key: known, remembered, refused when it changes (a TLS server on this PC with certificates made here).</summary>
    void RpcnKeys()
    {
        var file = Path.Combine(Path.GetTempPath(), "mnr_rpcn_keys_" + Guid.NewGuid().ToString("N"), "rpcn_keys.json");
        var trust = new RpcnTrust(file);
        System.Security.Cryptography.X509Certificates.X509Certificate2 Cert()
        {
            using var k = System.Security.Cryptography.RSA.Create(2048);
            var r = new System.Security.Cryptography.X509Certificates.CertificateRequest("CN=RPCN", k, System.Security.Cryptography.HashAlgorithmName.SHA256, System.Security.Cryptography.RSASignaturePadding.Pkcs1);
            using var x = r.CreateSelfSigned(DateTimeOffset.Now.AddDays(-1), DateTimeOffset.Now.AddDays(1));
            return System.Security.Cryptography.X509Certificates.X509CertificateLoader.LoadPkcs12(x.Export(System.Security.Cryptography.X509Certificates.X509ContentType.Pfx), null);
        }
        using var one = Cert(); using var two = Cert();
        var l = new TcpListener(IPAddress.Loopback, 0); l.Start();
        var server = $"127.0.0.1:{((IPEndPoint)l.LocalEndpoint).Port}";
        // what a connection ends with when the server shows this certificate, and how many bytes the launcher sent after the handshake
        (Exception? e, int sent) Try(System.Security.Cryptography.X509Certificates.X509Certificate2 cert)
        {
            int sent = 0;
            var t = Task.Run(() =>
            {
                try
                {
                    using var s = l.AcceptTcpClient(); using var ssl = new System.Net.Security.SslStream(s.GetStream());
                    ssl.AuthenticateAsServer(cert);
                    ssl.Write(new byte[4]); s.Client.Shutdown(SocketShutdown.Send);
                    sent = Math.Max(0, ssl.Read(new byte[64]));
                }
                catch (Exception) { }
            });
            Exception? x = null;
            try { RpcnClient.Connect(server, 5000, trust).Dispose(); } catch (Exception e) { x = e; }
            t.Wait(6000);
            return (x, sent);
        }
        var r = Try(one); Check(r.e is not (null or RpcnKeyException), "rpcn key: a new server is accepted (and then isn't an RPCN server)");
        r = Try(one); Check(r.e is not (null or RpcnKeyException), "rpcn key: the same key again");
        r = Try(two); Check(r.e is RpcnKeyException && r.sent == 0, "rpcn key: another key is refused, nothing sent");
        if (r.e is RpcnKeyException k2) trust.Accept(k2.Server, k2.Key);
        r = Try(two); Check(r.e is not (null or RpcnKeyException), "rpcn key: accepted by the player");
        r = Try(one); Check(r.e is RpcnKeyException, "rpcn key: and the old one is then refused");
        l.Stop();
        Check(trust.Check(RpcnClient.DefaultHost, RpcnTrust.OfficialKey) == null, "rpcn key: the official server's built-in key");
        Check(trust.Check("NP.rpcs3.net:31313", RpcnTrust.KeyOf(one)) is RpcnKeyException, "rpcn key: the official server is never first use");
        try { Directory.Delete(Path.GetDirectoryName(file)!, true); } catch (Exception) { }
    }

}
