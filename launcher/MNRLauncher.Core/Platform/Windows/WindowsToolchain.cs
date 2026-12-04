using System.Diagnostics;
using System.IO.Compression;
using System.Runtime.Versioning;
using System.Security.Cryptography;

namespace MNRLauncher.Core.Platform.Windows;

/// <summary>The Windows build's tools, downloaded into &lt;root&gt;/tools as the WPF launcher's GameSetup stage 4 did:
/// llvm-mingw (build.py looks for tools/llvm-mingw-20261006-ucrt-x86_64/bin/clang.exe) and the embeddable Python.
/// Everything is checksummed. The tools folder comes from the caller (Paths.Root/tools).</summary>
[SupportedOSPlatform("windows")]
public sealed class WindowsToolchain : IToolchain
{
    const string LlvmUrl = "https://github.com/mstorsjo/llvm-mingw/releases/download/20261006/llvm-mingw-20261006-ucrt-x86_64.zip";
    const string LlvmSha = "317492c456aa27ee607a5919f1d2d38dcdc1112516a24d0bf4b00d078f52d17a";
    public const string LlvmDirName = "llvm-mingw-20261006-ucrt-x86_64";   // (build.py's compiler path)
    const string PythonUrl = "https://www.python.org/ftp/python/3.14.0/python-3.14.0-embed-amd64.zip";
    const string PythonSha = "8d4d3590c10449d78aa4375f534e6d5f3027d67fdc362dd1a882279db6f90fdf";

    static string Clang(string tools) => Path.Combine(tools, LlvmDirName, "bin", "clang.exe");
    static string PythonExe(string tools) => Path.Combine(tools, "python", "python.exe");

    public bool CanProvision => true;

    public ToolchainReport Check(string toolsDir) => new(new[]
    {
        new ToolRequirement("llvm-mingw", "C compiler (llvm-mingw, 191 MB download)", File.Exists(Clang(toolsDir)), File.Exists(Clang(toolsDir)) ? LlvmDirName : "not downloaded yet"),
        new ToolRequirement("python", "Python (12 MB download)", File.Exists(PythonExe(toolsDir)), File.Exists(PythonExe(toolsDir)) ? "3.14.0 embeddable" : "not downloaded yet"),
    }, null, null, null);

    public async Task Provision(string toolsDir, Action<string, double> report, CancellationToken ct)
    {
        Directory.CreateDirectory(toolsDir);
        if (!File.Exists(Clang(toolsDir))) await FetchZip(toolsDir, LlvmUrl, LlvmSha, toolsDir, "the C compiler (llvm-mingw, 191 MB)", report, ct);
        if (!File.Exists(PythonExe(toolsDir))) await FetchZip(toolsDir, PythonUrl, PythonSha, Path.Combine(toolsDir, "python"), "Python (12 MB)", report, ct);
        report("Tools ready.", 1);
    }

    public ProcessStartInfo BuildProcess(string toolsDir, string recompDir, IEnumerable<string> buildArgs)
    {
        var psi = new ProcessStartInfo(PythonExe(toolsDir)) { WorkingDirectory = recompDir, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
        psi.ArgumentList.Add("-I");
        psi.ArgumentList.Add("build.py");
        foreach (var a in buildArgs) psi.ArgumentList.Add(a);   // (--target defaults to windows on Windows)
        return psi;
    }

    static async Task FetchZip(string toolsDir, string url, string sha, string extractTo, string what, Action<string, double> report, CancellationToken ct)
    {
        var zip = Path.Combine(toolsDir, Path.GetFileName(new Uri(url).AbsolutePath));
        if (!(File.Exists(zip) && await Sha(zip, ct) == sha))
        {
            await Download(url, zip, what, report, ct);
            if (await Sha(zip, ct) != sha) { File.Delete(zip); throw new InvalidDataException($"The download of {what} didn't match its known checksum. Try again."); }
        }
        report($"Unpacking {what}…", -1);
        await Task.Run(() => ZipFile.ExtractToDirectory(zip, extractTo, true), ct);
        File.Delete(zip);
    }

    static async Task<string> Sha(string path, CancellationToken ct)
    {
        await using var f = File.OpenRead(path);
        return Convert.ToHexString(await SHA256.HashDataAsync(f, ct)).ToLowerInvariant();
    }

    static async Task Download(string url, string to, string what, Action<string, double> report, CancellationToken ct)
    {
        using var h = new HttpClient { Timeout = TimeSpan.FromHours(2) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNRLauncher");
        using var r = await h.GetAsync(url, HttpCompletionOption.ResponseHeadersRead, ct);
        r.EnsureSuccessStatusCode();
        long total = r.Content.Headers.ContentLength ?? -1, got = 0;
        var tmp = to + ".part";
        await using (var src = await r.Content.ReadAsStreamAsync(ct))
        await using (var dst = File.Create(tmp))
        {
            var buf = new byte[1 << 20]; int n;
            while ((n = await src.ReadAsync(buf, ct)) > 0)
            {
                await dst.WriteAsync(buf.AsMemory(0, n), ct); got += n;
                report($"Downloading {what} ({got / 1e6:0} / {(total > 0 ? $"{total / 1e6:0}" : "?")} MB)", total > 0 ? (double)got / total : -1);
            }
        }
        File.Move(tmp, to, true);
    }
}
