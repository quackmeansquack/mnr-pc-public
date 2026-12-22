using System.Diagnostics;
using System.Globalization;
using System.Runtime.Versioning;
using System.Text;

namespace MNRLauncher.Core.Platform.Windows;

/// <summary>The launcher on Windows, as the WPF launcher behaved: mnr.exe built with the downloaded llvm-mingw and
/// Python, winmm controllers and waveIn microphones, DPAPI secrets, explorer.exe.</summary>
[SupportedOSPlatform("windows")]
public sealed class WindowsPlatform : IPlatform
{
    public OsKind Os => OsKind.Windows;
    public string Rid => "win-x64";
    public string BuildTarget => "windows";
    public string GameExeRelative => Path.Combine("out_v111", "mnr.exe");
    public string LauncherFileName => "MNRLauncher.exe";
    public bool HasGameConsoleWindow => true;
    public StringComparison PathComparison => StringComparison.OrdinalIgnoreCase;

    public IToolchain Toolchain { get; } = new WindowsToolchain();
    public ISecretStore Secrets { get; } = new DpapiSecretStore();
    readonly Lazy<WinmmDevices> winmm = new(() => new WinmmDevices());
    public IJoysticks Joysticks => winmm.Value;
    public IMicrophones Microphones => winmm.Value;

    /// <summary>The ANSI code page: the game reads pc_settings.ini with GetPrivateProfileStringA.</summary>
    public Encoding IniEncoding { get; } = AnsiEncoding();
    static Encoding AnsiEncoding()
    {
        try
        {
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
            return Encoding.GetEncoding(CultureInfo.CurrentCulture.TextInfo.ANSICodePage);
        }
        catch (Exception) { return new UTF8Encoding(false); }
    }

    /// <summary>NTSTATUS codes and the game's own exit codes, as GameRunner.ExitMeaning had them.</summary>
    public string? ExplainExitCode(int code) => unchecked((uint)code) switch
    {
        0xC000001D => "The processor doesn't support an instruction the game uses (illegal instruction).",
        0xC0000135 => "A Windows component (DLL) the game needs is missing. Install the latest Windows updates; the game needs Direct3D 11 (d3d11.dll, D3DCompiler_47.dll) and the Universal C Runtime.",
        0xC0000139 or 0xC0000138 => "A Windows component (DLL) the game needs is too old. Install the latest Windows updates.",
        0xC0000005 => "The game crashed (access violation).",
        0xC00000FD => "The game crashed (stack overflow).",
        0xC0000017 or 0xC000012D => "Not enough memory: the game reserves about 4.5 GB of address space and needs several GB of free RAM plus page file.",
        3 => "Direct3D 11 couldn't start: the graphics card or its driver doesn't support Direct3D 11 (feature level 11.0). Update the graphics driver.",
        _ => null,
    };

    public IReadOnlyList<GraphicsAdapter> GraphicsAdapters() => WindowsHardware.Adapters();
    public PowerState Power() => WindowsHardware.Power();

    public void MakeExecutable(string path) { }

    public void OpenFolder(string path) => Process.Start(new ProcessStartInfo("explorer.exe") { ArgumentList = { path } });
    public void RevealFile(string path) => Process.Start("explorer.exe", $"/select,\"{path}\"");   // (explorer parses its own command line: ArgumentList's quoting doesn't suit /select,)
    public void OpenUrl(string url) => Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });

    public string UserConfigDir(string appName) => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), appName);

    public long FreeBytes(string path)
    {
        try { return new DriveInfo(Path.GetPathRoot(Path.GetFullPath(path))!).AvailableFreeSpace; }
        catch (Exception) { return long.MaxValue; }
    }
}
