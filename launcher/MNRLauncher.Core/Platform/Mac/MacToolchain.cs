using System.Diagnostics;
using System.Runtime.Versioning;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core.Platform.Mac;

/// <summary>The macOS build (build.py --target macos-arm64 / macos-x64) needs Apple's C compiler and Python 3, both in
/// the Xcode Command Line Tools (xcode-select --install: free, no Apple account), and the macOS kit's libraries, which
/// Set up downloads (<see cref="MacBuildKit"/>). Apple's clang can't read the PGO profile made with the Windows build's
/// clang, and its linker takes other ThinLTO options, so the Mac build goes without both (a little slower).</summary>
[SupportedOSPlatform("macos")]
public sealed partial class MacToolchain : IToolchain
{
    public bool CanProvision => false;

    const string CltHint = "The game is compiled on your Mac with Apple's free Command Line Tools. Install them once: open Terminal and run " +
        "xcode-select --install (or click Install in the window macOS shows), then press Set up again.";

    public ToolchainReport Check(string toolsDir)
    {
        var items = new List<ToolRequirement>();
        var sel = Run("/usr/bin/xcode-select", "-p");
        bool clt = sel is { code: 0 };
        var clang = clt ? Run("/usr/bin/clang", "--version") : null;
        var clangVer = clang is { code: 0 } ? VersionIn(clang.Value.output) : null;
        items.Add(new("clang", "C compiler (Xcode Command Line Tools)", clangVer != null, clangVer != null ? "Apple clang " + clangVer : "not installed"));
        var py = clt ? Run("/usr/bin/python3", "--version") : Run("python3", "--version");
        var pyVer = py is { code: 0 } ? VersionIn(py.Value.output) : null;
        items.Add(new("python", "Python 3", pyVer != null, pyVer ?? "not installed (comes with the Command Line Tools)"));
        var why = MacBuildKit.NotReadyReason(toolsDir);
        items.Add(new("kit", "Libraries (SDL3, shaderc, MoltenVK)", why == null, why ?? "downloaded", ForBuild: true, ForPlay: true));
        string? command = clangVer == null || pyVer == null ? "xcode-select --install" : null;
        string? hint = command != null ? CltHint : why != null ? "Set up downloads the libraries (about 40 MB) into the install folder." : null;
        var ver = Environment.OSVersion.Version;
        return new ToolchainReport(items, $"macOS {ver.Major}.{ver.Minor}", command, hint);
    }

    public Task Provision(string toolsDir, Action<string, double> report, CancellationToken ct) => Task.Run(async () =>
    {
        if (MacBuildKit.NotReadyReason(toolsDir) != null) await MacBuildKit.Fetch(toolsDir, report, ct);
        report("Checking the compiler and Python…", -1);
        var r = Check(toolsDir);
        if (!r.ReadyToBuild)
        {
            if (r.InstallCommand != null) Run("/usr/bin/xcode-select", "--install");   // (shows macOS's own install window)
            throw new ToolchainMissingException(r);
        }
        report("Tools ready.", 1);
    }, ct);

    public ProcessStartInfo BuildProcess(string toolsDir, string recompDir, IEnumerable<string> buildArgs)
    {
        var py = File.Exists("/usr/bin/python3") ? "/usr/bin/python3" : "python3";
        var psi = new ProcessStartInfo(py) { WorkingDirectory = recompDir, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
        psi.ArgumentList.Add("-I");
        psi.ArgumentList.Add("build.py");
        psi.ArgumentList.Add("--target"); psi.ArgumentList.Add(MacPlatform.Arm64 ? "macos-arm64" : "macos-x64");
        var args = buildArgs.ToList();
        for (int i = 0; i < args.Count; i++)
        {
            if (args[i] == "--lto") continue;                  // (see the class comment)
            if (args[i] == "--pgo-use") { i++; continue; }
            psi.ArgumentList.Add(args[i]);
        }
        psi.Environment["CC"] = "/usr/bin/clang";
        psi.Environment["CPATH"] = MacBuildKit.IncludeDir(toolsDir);          // (clang's include and library search paths)
        psi.Environment["LIBRARY_PATH"] = MacBuildKit.LibDir(toolsDir);
        psi.Environment["MNR_RUNTIME_LIBS"] = MacBuildKit.LibDir(toolsDir);   // build.py copies them next to the game
        return psi;
    }

    static (int code, string output)? Run(string file, params string[] args)
    {
        try
        {
            var psi = new ProcessStartInfo(file) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true, RedirectStandardInput = true };
            foreach (var a in args) psi.ArgumentList.Add(a);
            using var p = Process.Start(psi);
            if (p == null) return null;
            p.StandardInput.Close();
            var err = p.StandardError.ReadToEndAsync();
            var o = p.StandardOutput.ReadToEnd();
            if (!p.WaitForExit(15000)) { try { p.Kill(true); } catch (Exception) { } return null; }
            return (p.ExitCode, o + err.Result);
        }
        catch (Exception) { return null; }
    }

    [GeneratedRegex(@"(\d+\.\d+(\.\d+)?)")] private static partial Regex VersionRx();
    static string? VersionIn(string s) => VersionRx().Match(s) is { Success: true } m ? m.Groups[1].Value : null;
}
