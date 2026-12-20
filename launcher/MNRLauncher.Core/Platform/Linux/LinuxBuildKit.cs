using System.Diagnostics;
using System.Runtime.Versioning;
using System.Security.Cryptography;

namespace MNRLauncher.Core.Platform.Linux;

/// <summary>Everything the Linux build needs except Python, downloaded into &lt;root&gt;/tools/linux-kit, the same on every
/// distribution (SteamOS included): no package manager, root, password or developer mode.
///  - Zig (from ziglang.org): its clang and lld, and the C library's headers and link stubs for glibc 2.35, so the game
///    runs on any distribution from 2022 on whatever the PC it was built on has.
///  - The kit (this project's release download, built by launcher/linux/build_kit.sh): the headers and libraries of
///    SDL3, shaderc and the Vulkan loader. build.py copies SDL3 and shaderc next to the game, which loads them from
///    there; Vulkan is the system's own loader (it comes with the graphics driver).
/// Both downloads are checked against the SHA-256 below. A new kit or Zig version changes the stamp and is downloaded again.</summary>
[UnsupportedOSPlatform("windows")]
static class LinuxBuildKit
{
    const string ZigVersion = "0.17.1";
    static bool Arm => LinuxPlatform.Arm64;
    static string ZigArch => Arm ? "aarch64" : "x86_64";
    static string ZigUrl => "https://ziglang.org/download/" + ZigVersion + "/zig-" + ZigArch + "-linux-" + ZigVersion + ".tar.xz";
    static string ZigSha256 => Arm ? ZigSha256Arm64 : "3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a";
    const string ZigSha256Arm64 = "a1546d5646eb184437918d6635ca6b762a0e889eac09cef720ee7a1ed3fe7795";
    // ARM64 (experimental): the same kit built for aarch64 (build_kit.sh in an arm64 container)
    static string KitName => Arm ? "mnr-linux-kit-arm64-1" : "mnr-linux-kit-1";
    static string KitUrl => "https://github.com/quackmeansquack/mnr-pc-public/releases/download/" + (Arm ? "linux-kit-arm64-1" : "linux-kit-1") + "/" + KitName + ".tar.xz";
    static string KitSha256 => Arm ? KitSha256Arm64 : "678f6e4d0332b99e3eba8f837c8b3e178a81e145f43b3cc85102a24cf0a7505d";
    const string KitSha256Arm64 = "aba07350e8dfe507155de6c6dfe978cdcdde145fc129bcc2a725ec51a3bd7341";

    const string DirName = "linux-kit";
    const string StampName = ".mnr-kit";
    static string Stamp => $"zig {ZigVersion}\n{KitName} {KitSha256}\n";

    public static string Dir(string toolsDir) => Path.Combine(toolsDir, DirName);
    /// <summary>The compiler build.py runs ($CC): a script that starts Zig's clang for glibc 2.35 with the kit's headers.</summary>
    public static string Compiler(string toolsDir) => Path.Combine(Dir(toolsDir), "mnr-cc");
    /// <summary>Put first on PATH for the build: ld.lld (Zig's) for ThinLTO.</summary>
    public static string BinDir(string toolsDir) => Path.Combine(Dir(toolsDir), "bin");
    /// <summary>The libraries build.py copies next to the game (MNR_RUNTIME_LIBS).</summary>
    public static string LibDir(string toolsDir) => Path.Combine(Dir(toolsDir), "lib");

    /// <summary>Null when the kit is there and current; otherwise why not, for the checklist.</summary>
    public static string? NotReadyReason(string toolsDir)
    {
        var dir = Dir(toolsDir);
        var stamp = Path.Combine(dir, StampName);
        if (!File.Exists(Compiler(toolsDir)) || !File.Exists(stamp)) return "not downloaded yet";
        if (File.ReadAllText(stamp) != Stamp) return "a newer version: downloaded by Set up";
        return null;
    }

    /// <summary>Downloads (checksummed) and unpacks Zig and the kit, replacing an older kit.</summary>
    public static async Task Fetch(string toolsDir, Action<string, double> report, CancellationToken ct)
    {
        Directory.CreateDirectory(toolsDir);
        var cache = Path.Combine(toolsDir, "linux-kit-download");
        Directory.CreateDirectory(cache);
        using var h = new HttpClient { Timeout = TimeSpan.FromHours(2) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNR-PC/1.0 (+https://github.com/quackmeansquack/mnr-pc-public)");

        var kitUrl = Environment.GetEnvironmentVariable("MNR_KIT_URL") is { Length: > 0 } u ? u : KitUrl;   // (testing a kit before it's released: still checksummed)
        var files = new[] { (name: "the compiler (Zig)", url: ZigUrl, sha: ZigSha256), (name: "the libraries", url: kitUrl, sha: KitSha256) };
        var paths = new List<string>();
        foreach (var (name, url, sha) in files)
        {
            var file = Path.Combine(cache, Path.GetFileName(new Uri(url).AbsolutePath));
            paths.Add(file);
            if (File.Exists(file) && await Sha(file, ct) == sha) continue;
            await Download(h, url, file, (got, total) => report($"Downloading {name} ({got / 1e6:0} / {total / 1e6:0} MB)", total > 0 ? (double)got / total : -1), ct);
            if (await Sha(file, ct) != sha) { File.Delete(file); throw new InvalidDataException($"The download of {name} didn't match its checksum. Try again."); }
        }

        report("Unpacking the compiler and libraries…", -1);
        var dir = Dir(toolsDir);
        var tmp = dir + ".new";
        if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
        Directory.CreateDirectory(Path.Combine(tmp, "zig"));
        await Untar(paths[0], Path.Combine(tmp, "zig"), strip: 1, ct);   // zig-<arch>-linux-<v>/... -> zig/...
        await Untar(paths[1], tmp, strip: 1, ct);                         // mnr-linux-kit-N/{include,lib,licenses,...}

        var bin = Directory.CreateDirectory(Path.Combine(tmp, "bin")).FullName;
        Script(Path.Combine(bin, "ld.lld"), "#!/bin/sh\n# Zig's lld (the MNR Linux build kit)\nexec \"$(dirname \"$(readlink -f \"$0\")\")/../zig/zig\" ld.lld \"$@\"\n");
        Script(Path.Combine(tmp, "mnr-cc"),
            "#!/bin/sh\n" +
            "# The MNR Linux build kit's C compiler ($CC for build.py): Zig's clang for glibc 2.35, with the kit's headers and libraries.\n" +
            "K=\"$(dirname \"$(readlink -f \"$0\")\")\"\n" +
            "export ZIG_GLOBAL_CACHE_DIR=\"${ZIG_GLOBAL_CACHE_DIR:-$K/cache}\" ZIG_LOCAL_CACHE_DIR=\"${ZIG_LOCAL_CACHE_DIR:-$K/cache}\"\n" +
            "for a; do shift; case \"$a\" in -Wl,--thinlto-jobs=*) ;; *) set -- \"$@\" \"$a\";; esac; done   # (Zig picks the thread count itself)\n" +
            $"exec \"$K/zig/zig\" cc -target {ZigArch}-linux-gnu.2.35 -isystem \"$K/include\" -L \"$K/lib\" -Wl,-rpath,'$ORIGIN' \"$@\"\n");
        File.WriteAllText(Path.Combine(tmp, StampName), Stamp);

        if (Directory.Exists(dir)) Directory.Delete(dir, true);
        Directory.Move(tmp, dir);
        try { Directory.Delete(cache, true); } catch (Exception) { }
        var old = Path.Combine(toolsDir, "steamos-sysroot");   // (the earlier SteamOS-only way: no longer used)
        try { if (Directory.Exists(old)) Directory.Delete(old, true); } catch (Exception) { }
    }

    static void Script(string path, string text)
    {
        File.WriteAllText(path, text);
        File.SetUnixFileMode(path, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute | UnixFileMode.GroupRead |
                                   UnixFileMode.GroupExecute | UnixFileMode.OtherRead | UnixFileMode.OtherExecute);
    }

    static async Task Untar(string archive, string to, int strip, CancellationToken ct)
    {
        var psi = new ProcessStartInfo("tar") { UseShellExecute = false, RedirectStandardError = true, RedirectStandardOutput = true };
        foreach (var a in new[] { "-xJf", archive, "-C", to, $"--strip-components={strip}" }) psi.ArgumentList.Add(a);
        using var p = Process.Start(psi) ?? throw new InvalidOperationException("tar not found");
        var err = p.StandardError.ReadToEndAsync(ct);
        await p.StandardOutput.ReadToEndAsync(ct);
        await p.WaitForExitAsync(ct);
        if (p.ExitCode != 0) throw new InvalidOperationException($"Couldn't unpack {Path.GetFileName(archive)}: {(await err).Trim()}");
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
