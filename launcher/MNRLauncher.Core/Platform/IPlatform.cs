using System.Text;

namespace MNRLauncher.Core.Platform;

public enum OsKind { Windows, Linux, MacOS }

/// <summary>Everything the launcher does differently on Windows and Linux. Core code asks <see cref="Platform.Current"/>
/// instead of calling Win32, the registry, DPAPI, explorer.exe or xdg-open itself; nothing here touches a UI framework
/// (dialogs, dispatchers and images belong to the app project).</summary>
public interface IPlatform
{
    OsKind Os { get; }

    /// <summary>The .NET runtime identifier of this launcher build, which also names its update asset:
    /// "win-x64", "linux-x64", "linux-arm64", "osx-arm64" or "osx-x64" (the manifest's "launchers" map, PORTING_LAUNCHER.md "Updater").</summary>
    string Rid { get; }

    // ------------------------------------------------------------------------------------------------ the game build
    /// <summary>build.py's --target for this OS and processor: "windows", "linux", "linux-arm64", "macos-arm64" or "macos-x64".</summary>
    string BuildTarget { get; }

    /// <summary>The game executable, relative to re/recomp: "out_v111/mnr.exe" (Windows), "out_v111_linux/mnr" (Linux).
    /// Paths.GameExe combines it with the install root.</summary>
    string GameExeRelative { get; }

    /// <summary>The launcher's own file name: "MNRLauncher.exe" or "MNRLauncher" (self-update, publish).</summary>
    string LauncherFileName { get; }

    /// <summary>Compilers, Python and libraries the build needs: downloaded on Windows, checked (with install hints)
    /// on Linux.</summary>
    IToolchain Toolchain { get; }

    // ------------------------------------------------------------------------------------------------ running it
    /// <summary>True when the game can get a console window of its own for its log ("Show the log window while
    /// playing"): Windows. On Linux there is none to create, so GameRunner always writes logs/last_run.txt (the
    /// setting is hidden there; the app may offer a log viewer instead).</summary>
    bool HasGameConsoleWindow { get; }

    /// <summary>What an exit code of the game means on this OS (NTSTATUS codes on Windows; 128+signal and the
    /// dynamic loader's 127 on Linux), or null for a code with no special meaning (GameRunner then says "exit code N").</summary>
    string? ExplainExitCode(int code);

    /// <summary>Marks a downloaded or freshly built file as executable (chmod 755 on Linux; nothing on Windows).</summary>
    void MakeExecutable(string path);

    // ------------------------------------------------------------------------------------------------ desktop
    /// <summary>Opens a folder in the file manager (explorer.exe / xdg-open).</summary>
    void OpenFolder(string path);

    /// <summary>Shows a file selected in the file manager (explorer /select / org.freedesktop.FileManager1.ShowItems,
    /// falling back to opening its folder).</summary>
    void RevealFile(string path);

    /// <summary>Opens a web page in the default browser.</summary>
    void OpenUrl(string url);

    // ------------------------------------------------------------------------------------------------ hardware
    /// <summary>The graphics chips, in the system's order (DXGI on Windows, /sys/class/drm on Linux). Empty when they can't be read.</summary>
    IReadOnlyList<GraphicsAdapter> GraphicsAdapters();

    /// <summary>Whether the PC runs on battery or saves power now. May start a system tool (macOS): not for the UI thread.</summary>
    PowerState Power();

    // ------------------------------------------------------------------------------------------------ storage
    /// <summary>Per-user configuration folder for the launcher: %APPDATA%\&lt;name&gt; or $XDG_CONFIG_HOME/&lt;name&gt;
    /// (~/.config/&lt;name&gt;). Holds root.txt, github.json and (Linux) the secret key.</summary>
    string UserConfigDir(string appName);

    /// <summary>Free bytes on the volume that holds <paramref name="path"/> (the mount point's on Linux, not "/"'s).</summary>
    long FreeBytes(string path);

    /// <summary>The encoding of the game's INI files (pc_settings.ini): the ANSI code page on Windows (the game uses
    /// the ...ProfileStringA functions), UTF-8 on Linux.</summary>
    Encoding IniEncoding { get; }

    /// <summary>Path comparison for this OS's file system: case-insensitive on Windows, ordinal on Linux.</summary>
    StringComparison PathComparison { get; }

    // ------------------------------------------------------------------------------------------------ services
    /// <summary>Encryption at rest for the RPCN passwords and the GitHub token.</summary>
    ISecretStore Secrets { get; }

    /// <summary>Game controllers as the game's input back-end sees them (winmm on Windows, SDL3 on Linux).</summary>
    IJoysticks Joysticks { get; }

    /// <summary>Microphones as the game's voice back-end names them (waveIn on Windows, SDL3 recording devices on Linux).</summary>
    IMicrophones Microphones { get; }
}

/// <summary>The platform the launcher runs on, chosen once at start.</summary>
public static class Platform
{
    static IPlatform? current;

    /// <summary>WindowsPlatform on Windows, MacPlatform on macOS, LinuxPlatform elsewhere.</summary>
    public static IPlatform Current => current ??= OperatingSystem.IsWindows() ? new Windows.WindowsPlatform()
        : OperatingSystem.IsMacOS() ? new Mac.MacPlatform() : new Linux.LinuxPlatform();

    /// <summary>Replaces the platform (tests, or a fake for screenshots). Call before anything uses Current.</summary>
    public static void Use(IPlatform platform) => current = platform;
}
