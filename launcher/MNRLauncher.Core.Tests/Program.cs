using System.Diagnostics;
using System.Text;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

// MNRLauncher.Core tests (no framework): dotnet run --project launcher/MNRLauncher.Core.Tests [devices]
int failed = 0, passed = 0;
void Check(bool ok, string what) { if (ok) passed++; else { failed++; Console.WriteLine("FAIL " + what); } }
void Eq<T>(T got, T want, string what) => Check(EqualityComparer<T>.Default.Equals(got, want), $"{what}: got «{Show(got)}», want «{Show(want)}»");
static string Show(object? o) => o?.ToString()?.Replace("\r", "\\r").Replace("\n", "\\n") ?? "null";

var tmp = Directory.CreateTempSubdirectory("mnr-core-tests-").FullName;
// the ported Core files (CoreTests.cs) work on a throw-away MNR folder and config folder: set before anything reads Paths.Root
var testRoot = Path.Combine(tmp, "root"); Directory.CreateDirectory(testRoot);
Environment.SetEnvironmentVariable("MNR_ROOT", testRoot);
if (!OperatingSystem.IsWindows()) Environment.SetEnvironmentVariable("XDG_CONFIG_HOME", Path.Combine(tmp, "xdg"));
try
{
    IniTests();
    GameIniDifferential();
    SecretTests();
    KeyTests();
    PlatformTests();
    var core = new CoreTests(tmp);
    try { core.RunAll(); } catch (Exception e) { core.Failed++; Console.WriteLine("FAIL core tests crashed: " + e); }
    passed += core.Passed; failed += core.Failed;
    var trophies = new TrophyTests(tmp);
    try { trophies.RunAll(); } catch (Exception e) { trophies.Failed++; Console.WriteLine("FAIL trophy tests crashed: " + e); }
    passed += trophies.Passed; failed += trophies.Failed;
    if (args.Contains("devices")) Devices();
}
finally { try { Directory.Delete(tmp, true); } catch (Exception) { } }
Console.WriteLine($"{passed} passed, {failed} failed");
return failed == 0 ? 0 : 1;

// ---------------------------------------------------------------------------------------------------------------- INI
void IniTests()
{
    const string sample =
        "; MNR PC settings (written by the game and the launcher)\n" +
        "[voice]\n" +
        "push_to_talk=1\n" +
        "  PTT_Key = T  \n" +
        "mic=\"Blue Yeti Analog Stereo\"\n" +
        "; boost in percent\n" +
        "\n" +
        "[audio]\n" +
        "volume=80\n" +
        "garbage line without equals\n" +
        "[Voice]\n" +
        "mic_boost=150\n";

    // reading
    Eq(IniFile.Find(sample, "voice", "push_to_talk"), "1", "find");
    Eq(IniFile.Find(sample, "VOICE", "ptt_key"), "T", "find: names are case-insensitive, key and value trimmed");
    Eq(IniFile.Find(sample, "voice", "mic"), "Blue Yeti Analog Stereo", "find: quotes removed");
    Eq(IniFile.Find(sample, "voice", "mic_boost"), "150", "find: a section that appears twice");
    Eq(IniFile.Find(sample, "audio", "garbage line without equals"), null, "find: a line without '=' isn't a key");
    Eq(IniFile.Find(sample, "audio", "nope"), null, "find: missing key");
    Eq(IniFile.Find(sample, "nope", "volume"), null, "find: missing section");
    Eq(IniFile.Find("[a]\n;k=1\n", "a", ";k"), null, "find: a ';' line is a comment");
    Eq(IniFile.Find("[a]\nk='x'\n", "a", "k"), "x", "find: single quotes removed");
    Eq(IniFile.Find("[a]\nk=\"x'\n", "a", "k"), "\"x'", "find: unmatched quotes stay");
    Eq(IniFile.Find("[a]\nk=a=b\n", "a", "k"), "a=b", "find: value up to the end of the line");
    Eq(IniFile.Find("[a]\r\nk=v\r\n", "a", "k"), "v", "find: CRLF");
    Eq(IniFile.Find("[a]\nk=v", "a", "k"), "v", "find: last line without newline");

    // writing: only the key's line changes
    var t = IniFile.Edit(sample, "voice", "ptt_key", "Y");
    Eq(t, sample.Replace("  PTT_Key = T  \n", "ptt_key=Y\n"), "edit: replace in place");
    Eq(IniFile.Edit(sample, "audio", "volume", "80"), sample, "edit: same value, same text");
    t = IniFile.Edit(sample, "audio", "muted", "0");
    Eq(t, sample.Replace("volume=80\n", "volume=80\nmuted=0\n"), "edit: new key after the section's last key (a garbage line isn't a key)");
    t = IniFile.Edit(sample, "voice", "new", "1");
    Eq(t, sample.Replace("mic_boost=150\n", "mic_boost=150\nnew=1\n"), "edit: new key goes into the last copy of a repeated section");
    t = IniFile.Edit(sample, "video", "fps", "60");
    Eq(t, sample + "[video]\nfps=60\n", "edit: new section at the end");
    Eq(IniFile.Edit("", "s", "k", "v", "\r\n"), "[s]\r\nk=v\r\n", "edit: new file uses the new-file line ending");
    Eq(IniFile.Edit("[s]\nk=v", "s", "k", "w"), "[s]\nk=w", "edit: last line without newline keeps having none");
    Eq(IniFile.Edit("[s]\nk=v", "s", "j", "w"), "[s]\nk=v\nj=w\n", "edit: add after a last line without newline");
    Eq(IniFile.Edit("[s]\r\nk=v\r\n", "s", "k", "w"), "[s]\r\nk=w\r\n", "edit: CRLF kept on the replaced line");
    Eq(IniFile.Edit("[s]\r\nk=v\r\n[t]\r\n", "s", "j", "w"), "[s]\r\nk=v\r\nj=w\r\n[t]\r\n", "edit: CRLF file gets CRLF lines");
    Eq(IniFile.Edit("[s]\n\n; c\n[t]\n", "s", "k", "v"), "[s]\nk=v\n\n; c\n[t]\n", "edit: key right after the header, comments stay below");
    Eq(IniFile.Edit(sample, "voice", "push_to_talk", null), sample.Replace("push_to_talk=1\n", ""), "edit: null deletes the line");
    Eq(IniFile.Edit(sample, "voice", "absent", null), sample, "edit: deleting a missing key changes nothing");
    Eq(IniFile.RemoveSectionIn(sample, "audio"), sample.Replace("[audio]\nvolume=80\ngarbage line without equals\n", ""), "remove section");

    // numbers as the game reads them (strtol)
    Eq(IniFile.StrToL("150"), 150, "strtol");
    Eq(IniFile.StrToL("  -12abc"), -12, "strtol: sign, blanks, trailing junk");
    Eq(IniFile.StrToL("abc"), 0, "strtol: no digits");
    Eq(IniFile.StrToL("99999999999"), int.MaxValue, "strtol: clamped");

    // the file layer: round trip through disk
    var path = Path.Combine(tmp, "pc_settings.ini");
    File.WriteAllText(path, sample.Replace("\n", "\r\n"));
    var ini = new IniFile(path);
    Eq(ini.Get("voice", "mic", "?"), "Blue Yeti Analog Stereo", "file: get");
    Eq(ini.GetInt("voice", "mic_boost", 7), 150, "file: get int");
    Eq(ini.GetInt("voice", "nothing", 7), 7, "file: get int default");
    Check(ini.Set("audio", "volume", "55"), "file: set");
    Eq(File.ReadAllText(path), sample.Replace("volume=80", "volume=55").Replace("\n", "\r\n"), "file: only the line changed, CRLF kept");
    Check(!File.Exists(path + ".tmp"), "file: no temporary left");
    Check(ini.Set("voice", "ptt_key", null), "file: delete");
    Eq(ini.Get("voice", "ptt_key", "gone"), "gone", "file: deleted");
    Eq(ini.Sections().Count, 2, "file: sections (voice once, audio)");
    var fresh = new IniFile(Path.Combine(tmp, "sub", "new.ini")) { NewFileLineEnding = "\n" };
    Check(fresh.Set("a", "b", "c"), "file: create with folder");
    Eq(File.ReadAllText(fresh.Path), "[a]\nb=c\n", "file: created");
    Eq(new IniFile(Path.Combine(tmp, "missing.ini")).Get("a", "b", "def"), "def", "file: missing file gives the default");
    var bytes = File.ReadAllBytes(fresh.Path);
    Check(bytes.Length > 0 && bytes[0] != 0xEF, "file: written without a BOM");
}

// The game's own INI code (re/recomp/pcsettings.c), compiled with a tiny driver when clang is here: same answers and
// same bytes for every read and write the launcher does.
void GameIniDifferential()
{
    var src = FindUp("re/recomp/pcsettings.c");
    if (src == null || Which("clang") == null) { Console.WriteLine("skip: game INI comparison (no clang or no re/recomp)"); return; }
    var dir = Path.GetDirectoryName(src)!;
    var driver = Path.Combine(tmp, "driver.c");
    File.WriteAllText(driver, """
        #include <stdio.h>
        #include <stdlib.h>
        #include <string.h>
        #include "pcsettings.h"
        const char *mnr_settings_path(void) { return "unused.ini"; }
        int main(int argc, char **argv) {
            if (argc == 6 && !strcmp(argv[1], "get")) { char b[512]; pcs_get_str_in(argv[2], argv[3], argv[4], argv[5], b, sizeof b); fputs(b, stdout); return 0; }
            if (argc == 6 && !strcmp(argv[1], "set")) return !pcs_set_str_in(argv[2], argv[3], argv[4], argv[5]);
            if (argc == 6 && !strcmp(argv[1], "int")) { printf("%d", pcs_get_int_in(argv[2], argv[3], argv[4], atoi(argv[5]))); return 0; }
            return 2;
        }
        """);
    var exe = Path.Combine(tmp, "pcs");
    var cc = Run("clang", "-O1", "-w", "-I" + dir, driver, src, Path.Combine(dir, "plat_posix.c"), "-o", exe, "-lpthread");
    if (cc.code != 0) { Console.WriteLine("skip: game INI comparison (driver didn't build: " + cc.output.Split('\n')[0] + ")"); return; }

    string[] files =
    {
        "",
        "[voice]\nmic=USB\n",
        "; header\n[voice]\npush_to_talk=1\n  PTT_Key = T  \nmic=\"Blue Yeti\"\n\n; c\n[audio]\nvolume=80\njunk\n[VOICE]\nmic_boost=150\n",
        "[audio]\nvolume=5",
        "[audio]\r\nvolume=5\r\n",
        "[a]\n\n\n[b]\nx=1\n",
    };
    (string s, string k, string v)[] ops =
    {
        ("voice", "mic", "Rode NT-USB Mini"), ("voice", "ptt_key", "F5"), ("audio", "volume", "100"), ("voice", "mic_boost", "200"),
        ("new", "key", "v"), ("a", "k", "1"), ("b", "y", "2"), ("Audio", "VOLUME", "3"),
    };
    int n = 0;
    foreach (var f in files)
        foreach (var (s, k, v) in ops)
        {
            var path = Path.Combine(tmp, $"g{n++}.ini");
            if (f.Length > 0) File.WriteAllText(path, f);
            Eq(new IniFile(path).Get(s, k, "DEF"), Run(exe, "get", path, s, k, "DEF").output, $"game get [{s}] {k} in «{Show(f)}»");
            Eq(new IniFile(path).GetInt(s, k, 42).ToString(), Run(exe, "int", path, s, k, "42").output, $"game int [{s}] {k} in «{Show(f)}»");
            if (f.Contains("\r\n") && IniFile.Find(f, s, k) == null) continue;   // (adding lines to a CRLF file: the game adds "\n" lines, the launcher "\r\n" - both read either)
            var ours = IniFile.Edit(f, s, k, v, "\n");
            Run(exe, "set", path, s, k, v);
            Eq(ours, File.Exists(path) ? File.ReadAllText(path) : "", $"game set [{s}] {k}={v} in «{Show(f)}»");
        }
}

// ---------------------------------------------------------------------------------------------------------------- secrets
void SecretTests()
{
    var s = Platform.Current.Secrets;
    if (OperatingSystem.IsLinux())
    {
        var store = new MNRLauncher.Core.Platform.Linux.FileKeySecretStore(() => Path.Combine(tmp, "cfg"));
        s = store;
        var keyFile = Path.Combine(tmp, "cfg", "secret.key");
        Eq(store.Unprotect("lx1:AAAA"), "", "secret: no key yet opens nothing");
        var p = store.Protect("hunter2 ✓");
        Check(p.StartsWith("lx1:"), "secret: prefix");
        Check(File.Exists(keyFile), "secret: key file made");
        Eq(File.GetUnixFileMode(keyFile), UnixFileMode.UserRead | UnixFileMode.UserWrite, "secret: key file is 0600");
        Eq(new MNRLauncher.Core.Platform.Linux.FileKeySecretStore(() => Path.Combine(tmp, "cfg")).Unprotect(p), "hunter2 ✓", "secret: another instance reads it");
        Eq(new MNRLauncher.Core.Platform.Linux.FileKeySecretStore(() => Path.Combine(tmp, "other")).Unprotect(p), "", "secret: another key can't");
        Eq(store.Unprotect("AQAAANCMnd8BFdERjHoAwE/Cl+sBAAAA"), "", "secret: a Windows DPAPI value opens as empty");
        var tampered = p[..^4] + (p[^4] == 'A' ? "B" : "A") + p[^3..];
        Eq(store.Unprotect(tampered), "", "secret: tampered value opens as empty");
    }
    Eq(s.Protect(""), "", "secret: empty stays empty");
    Eq(s.Unprotect(""), "", "secret: empty opens empty");
    Check(s.Protect("x") != s.Protect("x") || OperatingSystem.IsWindows(), "secret: random nonce");
    Eq(s.Unprotect(s.Protect("pässword")), "pässword", "secret: round trip");
}

// ---------------------------------------------------------------------------------------------------------------- keys
void KeyTests()
{
    Eq(VirtualKeys.Name('A'), "A", "vk letter");
    Eq(VirtualKeys.Name(0x25), "Left arrow", "vk arrow");
    Eq(VirtualKeys.Name(0x64), "Numpad 4", "vk numpad");
    Eq(VirtualKeys.Name(0x74), "F5", "vk F5");
    Eq(VirtualKeys.Name(0x87), "F24", "vk F24");
    Eq(VirtualKeys.Name(0xFF), "key 0xFF", "vk unknown");
}

void PlatformTests()
{
    var p = Platform.Current;
    Check(p.GameExeRelative.EndsWith(OperatingSystem.IsWindows() ? "mnr.exe" : "mnr"), "platform: game exe");
    Check(p.FreeBytes(tmp) > 0, "platform: free bytes");
    Check(p.UserConfigDir("X").EndsWith("X"), "platform: config dir");
    if (OperatingSystem.IsLinux())
    {
        Eq(p.ExplainExitCode(139)?.Contains("segmentation") ?? false, true, "platform: SIGSEGV explained");
        Eq(p.ExplainExitCode(1), null, "platform: plain exit code");
        var f = Path.Combine(tmp, "x"); File.WriteAllText(f, "");
        p.MakeExecutable(f);
        Check((File.GetUnixFileMode(f) & UnixFileMode.UserExecute) != 0, "platform: chmod +x");
        var sw = Stopwatch.StartNew();
        var r = p.Toolchain.Check(Path.Combine(tmp, "tools"));
        Console.WriteLine($"toolchain check ({sw.ElapsedMilliseconds} ms) on {r.Distro}: build {(r.ReadyToBuild ? "ready" : "NOT ready")}, play {(r.ReadyToPlay ? "ready" : "NOT ready")}");
        foreach (var i in r.Items) Console.WriteLine($"  {(i.Present ? "ok " : i.Required ? "MISSING" : "missing (optional)")} {i.Name}: {i.Detail}");
        if (r.InstallCommand != null) Console.WriteLine("  install: " + r.InstallCommand);
        if (r.InstallHint != null) Console.WriteLine("  hint: " + r.InstallHint);
        Check(r.Items.Count >= 4, "platform: toolchain lists its requirements");   // (the kit, Python, the Vulkan loader and a driver; $CC: the system's compiler and libraries)
    }
}

void Devices()
{
    Console.WriteLine("graphics chips:");
    var chips = Platform.Current.GraphicsAdapters();
    foreach (var a in chips) Console.WriteLine($"  {a} -> {GraphicsAuto.Classify(a)}");
    var pick = GraphicsAuto.Choose(chips, Platform.Current.Os);
    Console.WriteLine(pick == null ? "  no preset picked" : $"  picked {pick.Preset.Name}: {GraphicsAuto.Reason(pick)}");
    Console.WriteLine($"power: {Platform.Current.Power()}");
    var j = Platform.Current.Joysticks;
    Console.WriteLine($"joysticks ({(j.Available ? "available" : "unavailable: " + j.Problem)}):");
    var st = new JoystickState();
    foreach (var d in j.List())
    {
        Console.WriteLine($"  #{d.Index} {d.Label}  axes {d.Axes}, buttons {d.Buttons}, hats {d.Hats}");
        if (j.Read(d.Index, st)) Console.WriteLine($"     " + string.Join(" ", Enumerable.Range(0, st.AxisCount).Select(a => $"{j.AxisName(a)}={st.Axes[a]}")) + $" buttons={st.Buttons:X} pov={st.Pov}");
    }
    j.Release();
    Console.WriteLine("microphones:");
    foreach (var m in Platform.Current.Microphones.List()) Console.WriteLine("  " + m);
}

// ---------------------------------------------------------------------------------------------------------------- helpers
static (int code, string output) Run(string file, params string[] args)
{
    var psi = new ProcessStartInfo(file) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
    foreach (var a in args) psi.ArgumentList.Add(a);
    using var p = Process.Start(psi)!;
    var err = p.StandardError.ReadToEndAsync();
    var o = p.StandardOutput.ReadToEnd();
    p.WaitForExit();
    return (p.ExitCode, o + err.Result);
}

static string? Which(string exe) =>
    (Environment.GetEnvironmentVariable("PATH") ?? "").Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries)
        .Select(d => Path.Combine(d, exe)).FirstOrDefault(File.Exists);

static string? FindUp(string rel)
{
    for (var d = new DirectoryInfo(AppContext.BaseDirectory); d != null; d = d.Parent)
        if (File.Exists(Path.Combine(d.FullName, rel))) return Path.Combine(d.FullName, rel);
    return null;
}
