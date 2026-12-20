using System.Diagnostics;
using System.Runtime.Versioning;
using System.Security.Cryptography;

namespace MNRLauncher.Core.Platform.Mac;

/// <summary>The macOS kit, downloaded into &lt;root&gt;/tools/macos-kit: the headers and universal (Apple Silicon and
/// Intel) libraries of SDL3, shaderc and MoltenVK, built by .github/workflows/kits.yml and published as this project's
/// release download. build.py copies the libraries next to the game, which loads them from there (@executable_path);
/// the game links MoltenVK itself (Vulkan on Metal), so there is no Vulkan loader to install. The compiler is Apple's
/// clang from the Xcode Command Line Tools. Checked against the SHA-256 below; a new kit changes the stamp.</summary>
[SupportedOSPlatform("macos")]
static class MacBuildKit
{
    const string KitName = "mnr-macos-kit-1";
    const string KitUrl = "https://github.com/quackmeansquack/mnr-pc-public/releases/download/macos-kit-1/" + KitName + ".tar.xz";
    const string KitSha256 = "5254f1b7b923323b3ff669f322a9da6159ce1258d2f94c245eef2549cb45e6fc";

    const string DirName = "macos-kit";
    const string StampName = ".mnr-kit";
    static string Stamp => $"{KitName} {KitSha256}\n";

    public static string Dir(string toolsDir) => Path.Combine(toolsDir, DirName);
    public static string IncludeDir(string toolsDir) => Path.Combine(Dir(toolsDir), "include");
    public static string LibDir(string toolsDir) => Path.Combine(Dir(toolsDir), "lib");

    public static string? NotReadyReason(string toolsDir)
    {
        var stamp = Path.Combine(Dir(toolsDir), StampName);
        if (!File.Exists(stamp)) return "not downloaded yet";
        if (File.ReadAllText(stamp) != Stamp) return "a newer version: downloaded by Set up";
        return null;
    }

    public static async Task Fetch(string toolsDir, Action<string, double> report, CancellationToken ct)
    {
        Directory.CreateDirectory(toolsDir);
        var cache = Path.Combine(toolsDir, "macos-kit-download");
        Directory.CreateDirectory(cache);
        using var h = new HttpClient { Timeout = TimeSpan.FromHours(1) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNR-PC/1.0 (+https://github.com/quackmeansquack/mnr-pc-public)");
        var url = Environment.GetEnvironmentVariable("MNR_KIT_URL") is { Length: > 0 } u ? u : KitUrl;   // (testing a kit before it's released: still checksummed)
        var file = Path.Combine(cache, Path.GetFileName(new Uri(url).AbsolutePath));
        if (!File.Exists(file) || await Sha(file, ct) != KitSha256)
        {
            await Download(h, url, file, (got, total) => report($"Downloading the libraries ({got / 1e6:0} / {total / 1e6:0} MB)", total > 0 ? (double)got / total : -1), ct);
            if (await Sha(file, ct) != KitSha256) { File.Delete(file); throw new InvalidDataException("The download of the libraries didn't match its checksum. Try again."); }
        }
        report("Unpacking the libraries…", -1);
        var dir = Dir(toolsDir);
        var tmp = dir + ".new";
        if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
        Directory.CreateDirectory(tmp);
        var psi = new ProcessStartInfo("/usr/bin/tar") { UseShellExecute = false, RedirectStandardError = true, RedirectStandardOutput = true };
        foreach (var a in new[] { "-xJf", file, "-C", tmp, "--strip-components=1" }) psi.ArgumentList.Add(a);
        using (var p = Process.Start(psi) ?? throw new InvalidOperationException("tar not found"))
        {
            var err = p.StandardError.ReadToEndAsync(ct);
            await p.StandardOutput.ReadToEndAsync(ct);
            await p.WaitForExitAsync(ct);
            if (p.ExitCode != 0) throw new InvalidOperationException($"Couldn't unpack {Path.GetFileName(file)}: {(await err).Trim()}");
        }
        File.WriteAllText(Path.Combine(tmp, StampName), Stamp);
        if (Directory.Exists(dir)) Directory.Delete(dir, true);
        Directory.Move(tmp, dir);
        try { Directory.Delete(cache, true); } catch (Exception) { }
    }

    static async Task<string> Sha(string path, CancellationToken ct)
    {
        await using var f = File.OpenRead(path);
        return Convert.ToHexString(await SHA256.HashDataAsync(f, ct)).ToLowerInvariant();
    }

    static async Task Download(HttpClient h, string url, string to, Action<long, long> progress, CancellationToken ct)
    {
        using var r = await h.GetAsync(url, HttpCompletionOption.ResponseHeadersRead, ct);
        r.EnsureSuccessStatusCode();
        long total = r.Content.Headers.ContentLength ?? 0, got = 0;
        var tmp = to + ".part";
        await using (var src = await r.Content.ReadAsStreamAsync(ct))
        await using (var dst = File.Create(tmp))
        {
            var buf = new byte[1 << 20]; int n;
            while ((n = await src.ReadAsync(buf, ct)) > 0) { await dst.WriteAsync(buf.AsMemory(0, n), ct); got += n; progress(got, total); }
        }
        File.Move(tmp, to, true);
    }
}
