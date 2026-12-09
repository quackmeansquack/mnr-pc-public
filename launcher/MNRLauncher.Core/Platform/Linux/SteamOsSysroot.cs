using System.Diagnostics;
using System.Runtime.Versioning;
using System.Security.Cryptography;

namespace MNRLauncher.Core.Platform.Linux;

/// <summary>SteamOS (the Steam Deck) can't build the game with the system's tools: its root file system is read-only,
/// the image ships without clang and without any header files (/usr/include doesn't exist, even for glibc), and anything
/// installed with pacman is wiped by the next OS update. So the launcher downloads the build's packages - the exact
/// versions this SteamOS image was made from, from SteamOS's own package server - and unpacks them into
/// &lt;root&gt;/tools/steamos-sysroot. clang runs from there with --sysroot pointing at it; the game it builds links
/// against the same SDL3, shaderc and Vulkan versions the system has, so it runs on the system's libraries.
///
/// No root, password or developer mode is needed: `pacman -Sp` (print the download URLs) reads the image's own sync
/// databases without root, and each package is checked against the SHA-256 in those databases. The package list and
/// versions are written beside the sysroot; after a SteamOS update changes any of them, it is downloaded again.</summary>
[UnsupportedOSPlatform("windows")]
static class SteamOsSysroot
{
    /// <summary>What the build needs: the compiler (clang, its libraries, lld), the C library and kernel headers, GCC's
    /// startup files and libgcc (clang uses them to link), and the headers and link libraries of SDL3, shaderc and Vulkan.</summary>
    static readonly string[] Packages =
        ["clang", "clang-libs", "lld", "gcc", "libgcc", "glibc", "linux-api-headers", "sdl3", "shaderc", "vulkan-headers", "vulkan-icd-loader"];

    const string DirName = "steamos-sysroot";
    const string StampName = ".mnr-packages";
    const string WrapperName = "mnr-cc";

    public static bool IsSteamOs(IReadOnlyDictionary<string, string> osRelease) => osRelease.GetValueOrDefault("ID") == "steamos";

    public static string Dir(string toolsDir) => Path.Combine(toolsDir, DirName);
    /// <summary>The compiler build.py runs ($CC): a script that starts the sysroot's clang with --sysroot.</summary>
    public static string Compiler(string toolsDir) => Path.Combine(Dir(toolsDir), WrapperName);
    public static string BinDir(string toolsDir) => Path.Combine(Dir(toolsDir), "usr", "bin");

    sealed record Pkg(string Name, string Version, string Url)
    {
        public string FileName => Uri.UnescapeDataString(Path.GetFileName(new Uri(Url).AbsolutePath));
    }

    /// <summary>The packages to fetch, from the image's sync databases. llvm-libs is added only when the system's own
    /// libLLVM is missing or another version (clang and lld use the system's otherwise: Mesa needs it, so it's there).</summary>
    static List<Pkg> Wanted()
    {
        var list = new List<string>(Packages);
        var repoLlvm = PacmanLines("-Sp", "--nodeps", "--nodeps", "--print-format", "%v", "llvm-libs").FirstOrDefault();
        string? hostLlvm = null;
        try { hostLlvm = PacmanLines("-Q", "llvm-libs").FirstOrDefault()?.Split(' ').ElementAtOrDefault(1); } catch (InvalidOperationException) { }
        if (repoLlvm == null || repoLlvm != hostLlvm) list.Add("llvm-libs");
        var args = new List<string> { "-Sp", "--nodeps", "--nodeps", "--print-format", "%n|%v|%l" };
        args.AddRange(list);
        var pkgs = PacmanLines([.. args]).Select(l => l.Split('|')).Where(p => p.Length == 3).Select(p => new Pkg(p[0], p[1], p[2])).ToList();
        var missing = list.Except(pkgs.Select(p => p.Name)).ToList();
        if (missing.Count > 0) throw new InvalidOperationException("SteamOS's package list doesn't have: " + string.Join(", ", missing));
        return pkgs;
    }

    static string Stamp(IEnumerable<Pkg> pkgs) => string.Join('\n', pkgs.Select(p => $"{p.Name} {p.Version}").Order(StringComparer.Ordinal)) + "\n";

    /// <summary>Whether the sysroot is there and matches this SteamOS image's package versions (null: it is; otherwise
    /// why not, for the checklist).</summary>
    public static string? NotReadyReason(string toolsDir)
    {
        var dir = Dir(toolsDir);
        if (!File.Exists(Compiler(toolsDir)) || !File.Exists(Path.Combine(dir, StampName))) return "not downloaded yet";
        try
        {
            if (File.ReadAllText(Path.Combine(dir, StampName)) != Stamp(Wanted())) return "SteamOS was updated: downloaded again by Set up";
        }
        catch (Exception) { /* pacman unusable: keep what is there; the test compile decides */ }
        return null;
    }

    /// <summary>Downloads (checksummed) and unpacks the packages into the sysroot, replacing an older one.</summary>
    public static async Task Fetch(string toolsDir, Action<string, double> report, CancellationToken ct)
    {
        report("Finding the compiler and libraries for this SteamOS version…", -1);
        var pkgs = await Task.Run(Wanted, ct);
        var sums = await Task.Run(SyncSha256, ct);
        var cache = Path.Combine(toolsDir, "steamos-packages");
        Directory.CreateDirectory(cache);

        using var h = new HttpClient { Timeout = TimeSpan.FromHours(2) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNRLauncher");
        long total = 0, done = 0;
        var sizes = new Dictionary<Pkg, long>();
        foreach (var p in pkgs)
        {   // (sizes first, for one progress bar over all of them)
            using var head = await h.SendAsync(new HttpRequestMessage(HttpMethod.Head, p.Url), ct);
            sizes[p] = head.Content.Headers.ContentLength ?? 0; total += sizes[p];
        }
        foreach (var p in pkgs)
        {
            var file = Path.Combine(cache, p.FileName);
            if (!sums.TryGetValue(p.FileName, out var sha)) throw new InvalidDataException($"No checksum for {p.FileName} in SteamOS's package database.");
            if (!(File.Exists(file) && await Sha(file, ct) == sha))
            {
                await Download(h, p.Url, file, n => report($"Downloading the compiler and libraries ({(done + n) / 1e6:0} / {total / 1e6:0} MB)", total > 0 ? (double)(done + n) / total : -1), ct);
                if (await Sha(file, ct) != sha) { File.Delete(file); throw new InvalidDataException($"The download of {p.FileName} didn't match its checksum. Try again."); }
            }
            done += sizes[p];
        }

        report("Unpacking the compiler and libraries…", -1);
        var dir = Dir(toolsDir);
        var tmp = dir + ".new";
        if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
        Directory.CreateDirectory(tmp);
        foreach (var p in pkgs)
        {
            ct.ThrowIfCancellationRequested();
            var args = new List<string> { "--zstd", "-xf", Path.Combine(cache, p.FileName), "-C", tmp,
                "--exclude=.PKGINFO", "--exclude=.MTREE", "--exclude=.BUILDINFO", "--exclude=.INSTALL", "--exclude=usr/share", "--exclude=usr/lib/gconv" };
            if (p.Name == "gcc")   // only the startup files and libgcc clang links with (the rest of GCC is 180 MB)
                args.AddRange(["--wildcards", "usr/lib/gcc/x86_64-pc-linux-gnu/*/crt*.o", "usr/lib/gcc/x86_64-pc-linux-gnu/*/libgcc*"]);
            var r = await Task.Run(() => Run("tar", [.. args]), ct);
            if (r is not { code: 0 }) throw new InvalidOperationException($"Couldn't unpack {p.FileName}: {r?.output.Trim() ?? "tar not found"}");
        }

        // clang and lld load their own shared libraries (libclang-cpp, liblld*, libLLVM if downloaded) from here, without
        // the sysroot's other libraries (its glibc) taking the place of the system's.
        var libs = Path.Combine(tmp, "mnr-libs");
        Directory.CreateDirectory(libs);
        foreach (var f in Directory.EnumerateFileSystemEntries(Path.Combine(tmp, "usr", "lib")))
        {
            var n = Path.GetFileName(f);
            if (n.StartsWith("libclang-cpp.so") || n.StartsWith("liblld") && n.Contains(".so") || n.StartsWith("libLLVM") && n.Contains(".so"))
                File.CreateSymbolicLink(Path.Combine(libs, n), Path.Combine("..", "usr", "lib", n));
        }
        var wrapper = Path.Combine(tmp, WrapperName);
        File.WriteAllText(wrapper,
            "#!/bin/sh\n" +
            "# The SteamOS build compiler (MNR launcher): the clang in this folder, with this folder as its sysroot.\n" +
            "S=\"$(dirname \"$(readlink -f \"$0\")\")\"\n" +
            "LD_LIBRARY_PATH=\"$S/mnr-libs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}\" exec \"$S/usr/bin/clang\" --sysroot=\"$S\" \"$@\"\n");
        File.SetUnixFileMode(wrapper, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute | UnixFileMode.GroupRead | UnixFileMode.GroupExecute | UnixFileMode.OtherRead | UnixFileMode.OtherExecute);
        File.WriteAllText(Path.Combine(tmp, StampName), Stamp(pkgs));

        if (Directory.Exists(dir)) Directory.Delete(dir, true);
        Directory.Move(tmp, dir);
        try { Directory.Delete(cache, true); } catch (Exception) { }
    }

    /// <summary>File name -> SHA-256 of every package in the image's sync databases: tars of name-version/desc files,
    /// gzip'd or xz'd (SteamOS has both), so the system's tar reads them.</summary>
    static Dictionary<string, string> SyncSha256()
    {
        var dbPath = Run("pacman-conf", "DBPath") is { code: 0 } r ? r.output.Trim() : "/var/lib/pacman/";
        var sums = new Dictionary<string, string>();
        foreach (var db in Directory.EnumerateFiles(Path.Combine(dbPath, "sync"), "*.db"))
        {
            var t = Run("tar", "-xOf", db, "--wildcards", "*/desc");
            if (t is not { code: 0 }) throw new InvalidDataException($"Couldn't read SteamOS's package database {db}: {t?.output.Trim() ?? "tar not found"}");
            string? file = null, key = null;
            foreach (var line in t.Value.output.Split('\n'))   // the desc files one after another: %FILENAME% comes first in each
            {
                if (line.StartsWith('%') && line.EndsWith('%')) { key = line; continue; }
                if (line.Length == 0) { key = null; continue; }
                if (key == "%FILENAME%") file = line;
                else if (key == "%SHA256SUM%" && file != null) { sums[file] = line.ToLowerInvariant(); file = null; }
            }
        }
        return sums;
    }

    static IEnumerable<string> PacmanLines(params string[] args)
    {
        var r = Run("pacman", args);
        if (r is not { code: 0 }) throw new InvalidOperationException("pacman couldn't list SteamOS's packages: " + (r?.output.Trim() ?? "pacman not found"));
        return r.Value.output.Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries).Where(l => !l.StartsWith("warning:"));
    }

    static (int code, string output)? Run(string file, params string[] args)
    {
        try { return RunOrThrow(file, args); }
        catch (System.ComponentModel.Win32Exception) { return null; }   // not installed
    }

    static (int code, string output) RunOrThrow(string file, string[] args)
    {
        var psi = new ProcessStartInfo(file) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true, RedirectStandardInput = true };
        foreach (var a in args) psi.ArgumentList.Add(a);
        psi.Environment["LC_ALL"] = "C";
        using var p = Process.Start(psi)!;
        p.StandardInput.Close();
        var err = p.StandardError.ReadToEndAsync();
        var o = p.StandardOutput.ReadToEnd();
        p.WaitForExit();
        return (p.ExitCode, p.ExitCode == 0 ? o : o + err.Result);
    }

    static async Task<string> Sha(string path, CancellationToken ct)
    {
        await using var f = File.OpenRead(path);
        return Convert.ToHexString(await SHA256.HashDataAsync(f, ct)).ToLowerInvariant();
    }

    static async Task Download(HttpClient h, string url, string to, Action<long> progress, CancellationToken ct)
    {
        using var r = await h.GetAsync(url, HttpCompletionOption.ResponseHeadersRead, ct);
        r.EnsureSuccessStatusCode();
        var tmp = to + ".part";
        long got = 0;
        await using (var src = await r.Content.ReadAsStreamAsync(ct))
        await using (var dst = File.Create(tmp))
        {
            var buf = new byte[1 << 20]; int n;
            while ((n = await src.ReadAsync(buf, ct)) > 0) { await dst.WriteAsync(buf.AsMemory(0, n), ct); got += n; progress(got); }
        }
        File.Move(tmp, to, true);
    }
}
