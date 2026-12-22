using System.Diagnostics;
using System.Runtime.Versioning;
using System.Text;

namespace MNRLauncher.Core.Platform.Linux;

/// <summary>The launcher on Linux: the game is re/recomp/out_v111_linux/mnr, built with the downloaded build kit and
/// python3 (build.py --target linux); input and microphones through SDL3 like the game; secrets in a 0600 key file; the
/// desktop through xdg-open and the freedesktop FileManager1 D-Bus interface.</summary>
[UnsupportedOSPlatform("windows")]
public sealed class LinuxPlatform : IPlatform
{
    /// <summary>An ARM64 PC (handhelds, Raspberry Pi class boards; experimental): its own launcher, build kit and game build.</summary>
    public static bool Arm64 => System.Runtime.InteropServices.RuntimeInformation.OSArchitecture == System.Runtime.InteropServices.Architecture.Arm64;
    public OsKind Os => OsKind.Linux;
    public string Rid => Arm64 ? "linux-arm64" : "linux-x64";
    public string BuildTarget => Arm64 ? "linux-arm64" : "linux";
    public string GameExeRelative => Path.Combine(Arm64 ? "out_v111_linux_arm64" : "out_v111_linux", "mnr");
    public string LauncherFileName => "MNRLauncher";
    public bool HasGameConsoleWindow => false;
    public Encoding IniEncoding { get; } = new UTF8Encoding(false);
    public StringComparison PathComparison => StringComparison.Ordinal;

    public IToolchain Toolchain { get; } = new LinuxToolchain();
    public ISecretStore Secrets { get; }
    readonly Lazy<Sdl3Devices> sdl = new(() => new Sdl3Devices());
    public IJoysticks Joysticks => sdl.Value;
    public IMicrophones Microphones => sdl.Value;

    public LinuxPlatform() => Secrets = new FileKeySecretStore(() => UserConfigDir(Edition.ConfigDirName));

    /// <summary>A process killed by a signal ends with 128 + the signal's number (.NET's Process.ExitCode on Unix).</summary>
    public string? ExplainExitCode(int code) => code switch
    {
        127 => "A library the game needs couldn't be loaded (SDL3, shaderc or Vulkan). Open Setup: it checks what's missing (Rebuild the game puts SDL3 and shaderc back next to it).",
        128 + 4 => "The processor doesn't support an instruction the game uses (illegal instruction).",
        128 + 6 => "The game stopped itself (aborted).",
        128 + 7 => "The game crashed (bus error).",
        128 + 8 => "The game crashed (arithmetic error).",
        128 + 9 => "The game was killed. If the PC ran out of memory, the system ends the biggest program: the game reserves about 4.5 GB of address space and needs several GB of free RAM.",
        128 + 11 => "The game crashed (segmentation fault).",
        _ => null,
    };

    public IReadOnlyList<GraphicsAdapter> GraphicsAdapters() => GraphicsAuto.FromSysfs("/sys/class/drm", "/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids");
    public PowerState Power() => PowerState.FromSysfs("/sys/class/power_supply", "/sys/firmware/acpi/platform_profile");

    public void MakeExecutable(string path) =>
        File.SetUnixFileMode(path, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute |
                                   UnixFileMode.GroupRead | UnixFileMode.GroupExecute | UnixFileMode.OtherRead | UnixFileMode.OtherExecute);

    public void OpenFolder(string path) => Spawn("xdg-open", path);
    public void OpenUrl(string url) => Spawn("xdg-open", url);

    /// <summary>Asks the file manager to show the file selected (Nautilus, Dolphin, Nemo, Thunar... implement
    /// org.freedesktop.FileManager1); without one, opens the file's folder.</summary>
    public void RevealFile(string path)
    {
        var uri = new Uri(Path.GetFullPath(path)).AbsoluteUri;
        _ = Task.Run(() =>
        {
            try
            {
                using var p = Process.Start(Psi("dbus-send", "--session", "--print-reply", "--dest=org.freedesktop.FileManager1", "--type=method_call",
                    "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1.ShowItems", $"array:string:{uri}", "string:"));
                if (p != null && p.WaitForExit(3000) && p.ExitCode == 0) return;
            }
            catch (Exception) { }
            OpenFolder(Path.GetDirectoryName(Path.GetFullPath(path)) ?? path);
        });
    }

    public string UserConfigDir(string appName) =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData, Environment.SpecialFolderOption.DoNotVerify), appName);   // $XDG_CONFIG_HOME or ~/.config

    /// <summary>The free space of the mount that holds the path (the longest mount point that is a prefix of it).</summary>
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
                if (under && (best == null || root.Length > best.RootDirectory.FullName.Length)) best = d;
            }
            return best?.AvailableFreeSpace ?? long.MaxValue;
        }
        catch (Exception) { return long.MaxValue; }
    }

    static ProcessStartInfo Psi(string file, params string[] args)
    {
        var psi = new ProcessStartInfo(file) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
        foreach (var a in args) psi.ArgumentList.Add(a);
        return psi;
    }

    /// <summary>Starts a desktop helper and forgets it (its output is drained so it never blocks on a full pipe).</summary>
    static void Spawn(string file, params string[] args)
    {
        try
        {
            var p = Process.Start(Psi(file, args));
            if (p == null) return;
            p.OutputDataReceived += (_, _) => { }; p.ErrorDataReceived += (_, _) => { };
            p.BeginOutputReadLine(); p.BeginErrorReadLine();
            p.EnableRaisingEvents = true; p.Exited += (_, _) => p.Dispose();
        }
        catch (Exception) { /* no xdg-open: nothing to open it with */ }
    }
}
