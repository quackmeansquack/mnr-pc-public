using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using System.Text;

namespace MNRLauncher.Core.Platform.Mac;

/// <summary>The launcher on macOS (experimental): Apple Silicon and Intel Macs. The game is
/// re/recomp/out_v111_macos_arm64/mnr (or _x64), built with Apple's clang from the Xcode Command Line Tools and the
/// downloaded macOS kit (SDL3, shaderc, MoltenVK: Vulkan on Metal); input and microphones through SDL3 like the game;
/// secrets in a 0600 key file (as on Linux); the desktop through /usr/bin/open.</summary>
[SupportedOSPlatform("macos")]
public sealed class MacPlatform : IPlatform
{
    public static bool Arm64 => RuntimeInformation.OSArchitecture == Architecture.Arm64;
    public OsKind Os => OsKind.MacOS;
    public string Rid => Arm64 ? "osx-arm64" : "osx-x64";
    public string BuildTarget => Arm64 ? "macos-arm64" : "macos-x64";
    public string GameExeRelative => Path.Combine(Arm64 ? "out_v111_macos_arm64" : "out_v111_macos_x64", "mnr");
    public string LauncherFileName => "MNRLauncher";
    public bool HasGameConsoleWindow => false;
    public Encoding IniEncoding { get; } = new UTF8Encoding(false);
    /// <summary>Like Windows on a Mac's usual disk (APFS ignores case unless it was formatted case-sensitive), like Linux on a
    /// case-sensitive one: the home folder (the install root is ~/Games/MNR) is checked once.</summary>
    public StringComparison PathComparison => caseSensitive.Value ? StringComparison.Ordinal : StringComparison.OrdinalIgnoreCase;
    static readonly Lazy<bool> caseSensitive = new(() =>
    {
        try
        {
            var d = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".mnr-case-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(d);
            try { File.WriteAllText(Path.Combine(d, "a"), ""); return !File.Exists(Path.Combine(d, "A")); }
            finally { Directory.Delete(d, true); }
        }
        catch (Exception) { return false; }   // (the usual case)
    });

    public IToolchain Toolchain { get; } = new MacToolchain();
    public ISecretStore Secrets { get; }
    readonly Lazy<Linux.Sdl3Devices> sdl = new(() => new Linux.Sdl3Devices());
    public IJoysticks Joysticks => sdl.Value;
    public IMicrophones Microphones => sdl.Value;

    public MacPlatform() => Secrets = new Linux.FileKeySecretStore(() => UserConfigDir(Edition.ConfigDirName));

    /// <summary>A process killed by a signal ends with 128 + the signal's number (.NET's Process.ExitCode on Unix).</summary>
    public string? ExplainExitCode(int code) => code switch
    {
        128 + 4 => "The processor doesn't support an instruction the game uses (illegal instruction).",
        128 + 6 => "The game stopped itself (aborted). If it happened at start, a library next to the game (SDL3, shaderc or MoltenVK) may be missing: Rebuild the game in Setup.",
        128 + 9 => "The game was killed. macOS ends a program that isn't signed for this Mac, or the biggest one when memory runs out.",
        128 + 10 => "The game crashed (bus error).",
        128 + 11 => "The game crashed (segmentation fault).",
        _ => null,
    };

    /// <summary>Apple Silicon has one chip; an Intel Mac may have two, which system_profiler names.</summary>
    public IReadOnlyList<GraphicsAdapter> GraphicsAdapters() => Arm64 ? [new GraphicsAdapter("Apple Silicon", GraphicsAuto.Apple, OnBoard: true)]
        : GraphicsAuto.FromSystemProfiler(PowerState.Output("/usr/sbin/system_profiler", 6000, "SPDisplaysDataType"));
    public PowerState Power() => PowerState.FromPmset(PowerState.Output("/usr/bin/pmset", 3000, "-g", "batt"), PowerState.Output("/usr/bin/pmset", 3000, "-g"));

    public void MakeExecutable(string path) =>
        File.SetUnixFileMode(path, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute |
                                   UnixFileMode.GroupRead | UnixFileMode.GroupExecute | UnixFileMode.OtherRead | UnixFileMode.OtherExecute);

    public void OpenFolder(string path) => Spawn("/usr/bin/open", path);
    public void OpenUrl(string url) => Spawn("/usr/bin/open", url);
    public void RevealFile(string path) => Spawn("/usr/bin/open", "-R", Path.GetFullPath(path));

    /// <summary>~/Library/Application Support/&lt;name&gt;.</summary>
    public string UserConfigDir(string appName) =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Library", "Application Support", appName);

    /// <summary>The free space of the volume that holds the path (the longest mount point that is a prefix of it).</summary>
    public long FreeBytes(string path)
    {
        try
        {
            var full = Path.GetFullPath(path);
            DriveInfo? best = null;
            foreach (var d in DriveInfo.GetDrives())
            {
                var root = d.RootDirectory.FullName;
                bool under = full == root.TrimEnd('/') || full.StartsWith(root.EndsWith('/') ? root : root + "/", StringComparison.Ordinal);
                if (under && d.IsReady && (best == null || root.Length > best.RootDirectory.FullName.Length)) best = d;
            }
            return best?.AvailableFreeSpace ?? long.MaxValue;
        }
        catch (Exception) { return long.MaxValue; }
    }

    static void Spawn(string file, params string[] args)
    {
        try
        {
            var psi = new ProcessStartInfo(file) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
            foreach (var a in args) psi.ArgumentList.Add(a);
            var p = Process.Start(psi);
            if (p == null) return;
            p.OutputDataReceived += (_, _) => { }; p.ErrorDataReceived += (_, _) => { };
            p.BeginOutputReadLine(); p.BeginErrorReadLine();
            p.EnableRaisingEvents = true; p.Exited += (_, _) => p.Dispose();
        }
        catch (Exception) { }
    }
}
