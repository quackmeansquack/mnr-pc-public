using System.Diagnostics;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using MNRLauncher.Core.Platform;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

/// <summary>
/// Complete installation pipeline for the public edition of ModNation Racers.
///
/// The PC version is built entirely from the player's own PS3 disc and update package.
/// The pipeline has 5 stages, each skipped if its output already exists (resumable):
///
/// Stage 1 - Disc: Extracts a decrypted ISO or game folder into extracted\. The US disc (BCUS98167) or a European disc (BCES00764 or BCES00701)
///           (Editions).
/// Stage 2 - Update: Installs the disc's 1.11 update .pkg into hdd0\game\BCUS98167\ (every edition uses that folder;
///           the runtime maps the game's own title id onto it).
/// Stage 3 - Executable: Decrypts the update's EBOOT.BIN into re\bin_v111\EBOOT.elf via SelfDecrypter.
/// Stage 4 - Tools: Windows downloads llvm-mingw (C compiler) and Python (build script runtime) into tools/; Linux
///           downloads the build kit (Zig's clang, SDL3, shaderc, Vulkan) into tools/linux-kit and checks python3 and the Vulkan driver
///           (IToolchain, Platform.Current.Toolchain).
/// Stage 5 - Build: Runs re/recomp/build.py to translate EBOOT.elf to C and compile the game (~10 min).
///
/// Each stage reports progress via the Report delegate and validates its inputs (checksums, content IDs).
/// </summary>
public static class GameSetup
{
    /// <summary>A disc the PC version can be made from. ModNation Racers is one build for every region (the executable
    /// picks the region's behaviour, videos and text from its title id), and the 1.11 executables of these editions are
    /// the same program: they differ only in the toolchain's build stamp and one data word, which the runtime loads
    /// from the player's own EBOOT.elf. So the one recompile serves them all.</summary>
    public sealed record Edition(string TitleId, string Name, string UpdatePrefix, string EbootElfSha);
    public static readonly Edition[] Editions =
    {
        new("BCUS98167", "US", "UP9000-BCUS98167_00-MODNATIONKART002", "1da79f0955289357ec36a5684085009b549f1da8bb390e304d27dd7796d4c3b2"),
        new("BCES00764", "European", "EP9000-BCES00764_00-MODNATIONKART002", "7f8465fa887bb131a6ab6833bfbe75bd51c9f7bfc133e4bb4456bab9996d9831"),
        new("BCES00701", "European", "EP9000-BCES00701_00-MODNATIONKART002", "73e06d48b260a12b8c308d11a9d8450ee419cb91c3c625d7a86c205adf729c04"),
    };
    /// <summary>The supported discs, for messages: "the US disc (BCUS98167) or a European disc (BCES00764 or BCES00701)".</summary>
    public static string EditionList => string.Join(" or ", Editions.GroupBy(e => e.Name).Select(g => g.Count() == 1
        ? $"the {g.Key} disc ({g.First().TitleId})" : $"a {g.Key} disc ({string.Join(" or ", g.Select(e => e.TitleId))})"));
    public static Edition? EditionOf(string? titleId) => Array.Find(Editions, e => e.TitleId == titleId);
    /// <summary>The edition of the copied disc (extracted/PS3_GAME/PARAM.SFO), or null before the disc is copied.</summary>
    public static Edition? DiscEdition => EditionOf(TitleId(Path.Combine(Paths.GameData, "PARAM.SFO")));
    /// <summary>Why a disc can't be used, or null when it can.</summary>
    static string? DiscProblem(string? id) => EditionOf(id) != null ? null
        : $"This is {id ?? "an unknown disc"}, not a ModNation Racers disc the PC version can be made from: it needs {EditionList}, with that disc's 1.11 update.";
    /// <summary>The folder name of the Windows C compiler inside tools/ (build.py's compiler path; WindowsToolchain.LlvmDirName).</summary>
    public const string LlvmDirName = "llvm-mingw-20261006-ucrt-x86_64";
    public const long NeedBytes = 20L << 30;

    public static string ToolsDir => Path.Combine(Paths.Root, "tools");
    static string RecompDir => Path.Combine(Paths.ReDir, "recomp");

    public delegate void Report(string text, double fraction);   // fraction < 0: no bar (unknown length)

    public static bool DiscDone => PathCase.FileExists(Path.Combine(Paths.GameData, "USRDIR", "EBOOT.BIN")) && PathCase.FileExists(Path.Combine(Paths.GameData, "PARAM.SFO"));
    public static bool UpdateDone => File.Exists(Paths.Eboot) && PathCase.FileExists(Path.Combine(Paths.InstalledUsrdir, "EBOOT.BIN"));
    public static bool BuildDone => File.Exists(Paths.GameExe);
    /// <summary>Where a build records the fingerprint of the source it was made from (next to the game's exe).</summary>
    static string BuiltFromFile => Path.Combine(Path.GetDirectoryName(Paths.GameExe)!, "built_from.sha256");

    /// <summary>The files a build compiles from: the runtime source (re/recomp, not its build output), the function list and
    /// the play profile.</summary>
    static List<string> SourceFiles()
    {
        var files = Directory.EnumerateFiles(RecompDir).ToList();
        foreach (var f in new[] { "functions_v111.tsv", "mnr_race.profdata" })
            if (File.Exists(Path.Combine(Paths.ReDir, f))) files.Add(Path.Combine(Paths.ReDir, f));
        files.Sort((a, b) => string.CompareOrdinal(Path.GetFileName(a), Path.GetFileName(b)));
        return files;
    }

    /// <summary>SHA-256 over the names and contents of SourceFiles().</summary>
    public static string SourceFingerprint()
    {
        using var h = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        foreach (var f in SourceFiles())
        {
            h.AppendData(System.Text.Encoding.UTF8.GetBytes(Path.GetFileName(f) + "\0"));
            h.AppendData(File.ReadAllBytes(f));
        }
        return Convert.ToHexString(h.GetHashAndReset());
    }

    /// <summary>The game is built, but from older source than is installed now (an update brought new source and the game
    /// wasn't rebuilt: launchers up to v2026.12.11.2241 restarted for their own update before rebuilding). Builds record what
    /// they were made from; a build from before that record is outdated when a source file is newer than the exe (and else
    /// gets the record now).</summary>
    public static bool BuildOutdated()
    {
        if (!RuntimePresent || !BuildDone) return false;
        try
        {
            if (File.Exists(BuiltFromFile)) return File.ReadAllText(BuiltFromFile).Trim() != SourceFingerprint();
            var exe = File.GetLastWriteTimeUtc(Paths.GameExe);
            if (SourceFiles().Any(f => File.GetLastWriteTimeUtc(f) > exe)) return true;
            File.WriteAllText(BuiltFromFile, SourceFingerprint());
            return false;
        }
        catch (Exception) { return false; }
    }

    public static bool RuntimePresent => File.Exists(Path.Combine(RecompDir, "build.py")) && File.Exists(Path.Combine(RecompDir, "ppu2c.py"));

    /// <summary>Voice chat's codec: already taken out of a system update (firmware/libcelpdec.prx), or a system update file
    /// where the game looks for one (the disc's PS3_UPDATE, or firmware/PS3UPDAT.PUP).</summary>
    public static bool VoiceReady =>
        PathCase.FileExists(Path.Combine(Paths.Root, "firmware", "libcelpdec.prx")) || PathCase.FileExists(Path.Combine(Paths.Root, "extracted", "PS3_UPDATE", "PS3UPDAT.PUP"))
        || PathCase.FileExists(Path.Combine(Paths.Root, "firmware", "PS3UPDAT.PUP"));
    public static bool Complete => DiscDone && UpdateDone && BuildDone;

    /// <summary>The player's PS3 system update file, for voice chat: copied to firmware/PS3UPDAT.PUP (voice_celp.c looks there).</summary>
    public static void UseSystemUpdate(string pup)
    {
        using (var f = File.OpenRead(pup)) { var h = new byte[5]; f.ReadExactly(h); if (h[0] != 'S' || h[1] != 'C' || h[2] != 'E' || h[3] != 'U' || h[4] != 'F') throw new InvalidDataException("That isn't a PS3 system update file (PS3UPDAT.PUP)."); }
        var dir = Path.Combine(Paths.Root, "firmware"); Directory.CreateDirectory(dir);
        File.Copy(pup, Path.Combine(dir, "PS3UPDAT.PUP"), true);
    }

    /// <summary>What an earlier, interrupted setup already put in place (counted against the space needed).</summary>
    public static long BytesAlreadyThere()
    {
        long n = 0;
        foreach (var d in new[] { Path.Combine(Paths.Root, "extracted"), Paths.Hdd0, ToolsDir })
            try { if (Directory.Exists(d)) foreach (var f in Directory.EnumerateFiles(d, "*", SearchOption.AllDirectories)) n += new FileInfo(f).Length; } catch (Exception) { }
        return n;
    }

    /// <summary>The PC runtime (re/recomp's source, the function list and the play profile) from the newest release.</summary>
    public static async Task FetchRuntime(Report report, CancellationToken ct)
    {
        var a = Updater.LoadAccount();
        report("Asking GitHub for the PC runtime…", -1);
        var m = await Updater.FetchManifest(a, ct);
        var p = await Task.Run(() => Updater.Compare(Paths.Root, m), ct);
        p = p with { LauncherUpdate = false };   // (the launcher updates itself from the Updates page)
        if (p.Packs.Count > 0) await Updater.Apply(Paths.Root, a, p, (d, t, text) => report(text, t > 0 ? (double)d / t : -1), ct);
        if (!RuntimePresent) throw new FileNotFoundException("The release has no PC runtime (re/recomp).");
    }

    /// <summary>The title id in a PARAM.SFO (TITLE_ID), or null.</summary>
    static string? TitleId(string sfoPath) => File.Exists(sfoPath) ? PkgInstaller.SfoString(File.ReadAllBytes(sfoPath), "TITLE_ID") : null;

    // ---- 1. disc
    /// <summary>Copies PS3_GAME and the disc metadata from the disc image or folder into extracted/.</summary>
    public static async Task InstallDisc(string source, Report report, CancellationToken ct)
    {
        if (DiscDone) { report("Disc files: already copied.", 1); return; }
        var dest = Path.Combine(Paths.Root, "extracted");
        Directory.CreateDirectory(dest);
        if (File.Exists(source))
        {
            report("Reading the disc image…", -1);
            await Task.Run(() =>
            {
                using var iso = new IsoReader(source);
                var sfo = iso.Entries.Find(e => e.Path.Equals("PS3_GAME/PARAM.SFO", StringComparison.OrdinalIgnoreCase))
                          ?? throw new InvalidDataException("This disc image has no PS3_GAME/PARAM.SFO: is it a PS3 game?");
                var id = PkgInstaller.SfoString(iso.Read(sfo), "TITLE_ID");
                if (DiscProblem(id) is { } why) throw new InvalidDataException(why);
                iso.Extract(dest, (d, t) => report($"Copying the disc ({d / 1e9:0.0} / {t / 1e9:0.0} GB)", (double)d / t), ct);
            }, ct);
        }
        else if (Directory.Exists(source))
        {
            // (names compared ignoring case: a dump copied through a tool that lower-cases them is still a disc dump)
            var root = PathCase.DirExists(Path.Combine(source, "PS3_GAME")) ? source
                     : Path.GetFileName(source).Equals("PS3_GAME", StringComparison.OrdinalIgnoreCase) ? Path.GetDirectoryName(source)! : source;
            if (!PathCase.DirExists(Path.Combine(root, "PS3_GAME", "USRDIR"))) throw new InvalidDataException("That folder has no PS3_GAME/USRDIR: pick the game folder from your disc dump (the one containing PS3_GAME).");
            var id = TitleId(PathCase.Resolve(Path.Combine(root, "PS3_GAME", "PARAM.SFO")));
            if (DiscProblem(id) is { } why) throw new InvalidDataException(why);
            var eb = PathCase.Resolve(Path.Combine(root, "PS3_GAME", "USRDIR", "EBOOT.BIN"));
            using (var f = File.OpenRead(eb)) { var h = new byte[3]; f.ReadExactly(h); if (h[0] != 'S' || h[1] != 'C' || h[2] != 'E') throw new InvalidDataException("The disc's EBOOT.BIN looks encrypted or damaged: use a decrypted dump."); }
            await Task.Run(() =>
            {
                var files = new System.Collections.Generic.List<(string From, string Rel, long Size)>();
                foreach (var f in Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories))
                {
                    var rel = Path.GetRelativePath(root, f).Replace('\\', '/');
                    if (IsoReader.Wanted(rel)) files.Add((f, rel, new FileInfo(f).Length));
                }
                long total = 0, done = 0; foreach (var x in files) total += x.Size;
                foreach (var (from, rel, size) in files)
                {
                    ct.ThrowIfCancellationRequested();
                    var to = Path.Combine(dest, rel.Replace('/', Path.DirectorySeparatorChar));
                    Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                    try { File.Copy(from, to, true); }
                    catch (IOException ex) when (ex is not FileNotFoundException && ex is not DirectoryNotFoundException)
                    {   // (Windows names the destination in copy errors, but a read error like "cyclic redundancy check" is the source's)
                        throw new IOException($"Couldn't copy {rel} from {root} ({ex.Message}). If that's a mounted disc image, the image is damaged at this file: download or rip it again " +
                                              "(or pick the .iso file itself). If it's a disc in a drive, clean the disc and try again.", ex);
                    }
                    done += size;
                    report($"Copying the disc ({done / 1e9:0.0} / {total / 1e9:0.0} GB)", total > 0 ? (double)done / total : 1);
                }
            }, ct);
        }
        else throw new FileNotFoundException("Pick a disc image (.iso) or a game folder.", source);
        if (!DiscDone) throw new InvalidDataException("The disc copy is incomplete (no PS3_GAME/USRDIR/EBOOT.BIN).");
        report("Disc files copied.", 1);
    }

    // ---- 2 + 3. update and executable
    /// <summary>The edition a 1.11 update package is for, when it is one and fits the disc.</summary>
    static Edition UpdateEdition(string pkg)
    {
        if (!File.Exists(pkg)) throw new FileNotFoundException("Pick your ModNation Racers 1.11 update package (.pkg).", pkg);
        var id = PkgInstaller.ContentId(pkg);
        var ed = Array.Find(Editions, e => id.StartsWith(e.UpdatePrefix))
                 ?? throw new InvalidDataException($"That package is {id}, not a ModNation Racers 1.11 update ({string.Join(" or ", Editions.Select(e => e.UpdatePrefix))}).");
        if (DiscEdition is { } disc && disc != ed)
            throw new InvalidDataException($"That's the 1.11 update for the {ed.Name} disc ({ed.TitleId}), but your disc is the {disc.Name} one ({disc.TitleId}): use its update, {disc.UpdatePrefix}-A0111-V0200-PE.pkg.");
        return ed;
    }

    /// <summary>The update's program, decrypted, when it is the 1.11 one.</summary>
    static byte[] UpdateElf(byte[] eboot, Edition ed)
    {
        var elf = SelfDecrypter.Decrypt(eboot);
        return Convert.ToHexString(SHA256.HashData(elf)).ToLowerInvariant() == ed.EbootElfSha ? elf : throw new InvalidDataException("The update's executable isn't the 1.11 one this PC version is made for.");
    }

    /// <summary>Puts changed or missing files of the installed 1.11 update back from its package (PkgInstaller.Repair).</summary>
    public static async Task<PkgInstaller.Repaired> RepairUpdate(string pkg, Report report, CancellationToken ct)
    {
        if (!UpdateDone) throw new InvalidOperationException("The 1.11 update isn't installed yet: do that on the Set up page.");
        var ed = UpdateEdition(pkg); report("Checking the 1.11 update's files...", 0);
        return await Task.Run(() => PkgInstaller.Repair(pkg, Paths.Hdd0, Paths.ModsDir, b => UpdateElf(b, ed), f => report("Checking the 1.11 update's files...", f), ct), ct);
    }

    /// <summary>Installs the 1.11 update package and writes the decrypted EBOOT.elf, verifying its hash.</summary>
    public static async Task InstallUpdate(string pkg, Report report, CancellationToken ct)
    {
        if (UpdateDone) { report("1.11 update: already installed.", 1); return; }
        var ed = UpdateEdition(pkg);
        report("Installing the 1.11 update…", -1);
        await Task.Run(() => PkgInstaller.Install(pkg, Paths.Hdd0), ct);
        report("Decrypting the game's executable…", -1);
        var elf = await Task.Run(() => UpdateElf(File.ReadAllBytes(Path.Combine(Paths.InstalledUsrdir, "EBOOT.BIN")), ed), ct);
        Directory.CreateDirectory(Path.GetDirectoryName(Paths.Eboot)!);
        await File.WriteAllBytesAsync(Paths.Eboot, elf, ct);
        report("1.11 update installed.", 1);
    }

    // ---- 4. tools
    /// <summary>What the build needs and what this PC has (Linux: clang, python3, SDL3, shaderc, Vulkan; Windows: the
    /// downloaded compiler and Python). Runs processes on Linux (about 100 ms): call it off the UI thread.</summary>
    public static ToolchainReport CheckTools() => Plat.Current.Toolchain.Check(ToolsDir);

    /// <summary>Makes the toolchain ready: Windows downloads the compiler and Python if they are missing; Linux only checks
    /// and throws <see cref="ToolchainMissingException"/> (with the report and the install command) when something is missing.</summary>
    public static Task EnsureTools(Report report, CancellationToken ct) =>
        Plat.Current.Toolchain.Provision(ToolsDir, (text, fraction) => report(text, fraction), ct);

    // ---- 5. build
    /// <summary>Runs build.py to recompile the game (incremental, with PGO when the profile is present). If the compiler can't
    /// read the PGO profile (a system clang older than the one that wrote it), builds once more without it.</summary>
    public static async Task Build(Report report, Action<string> log, CancellationToken ct)
    {
        if (!RuntimePresent) throw new FileNotFoundException("The game's PC runtime (re/recomp) is missing: check for updates first.");
        var profile = Path.Combine("..", "mnr_race.profdata");
        bool pgo = File.Exists(Path.Combine(Paths.ReDir, "mnr_race.profdata"));
        for (; ; )
        {
            var (code, tail) = await RunBuild(pgo, profile, report, log, ct);
            if (code == 0 && BuildDone)
            {
                try { File.WriteAllText(BuiltFromFile, SourceFingerprint()); } catch (Exception) { }
                break;
            }
            if (pgo && tail.Contains("profile", StringComparison.OrdinalIgnoreCase))
            {   // e.g. "Unsupported instrumentation profile format version": an older clang than the one that made mnr_race.profdata
                log("[launcher] the compiler can't use the PGO profile; building without it");
                pgo = false; continue;
            }
            throw new InvalidOperationException("The build failed:\n" + tail);
        }
        await PrepareShaders(report, log, ct);
        report("The game is built.", 1);
    }

    /// <summary>Compiles the game's shaders into re/shadercache (mnr --shaders, rsx_gpu_common.c), so that the first race doesn't
    /// have to: the programs come from the player's disc copy. Optional: whatever goes wrong here (or a Cancel) leaves them to
    /// the game, which compiles them as it meets them.</summary>
    static async Task PrepareShaders(Report report, Action<string> log, CancellationToken ct)
    {
        try
        {
            report("Preparing the game's shaders (a minute or two)", 0);
            try { Plat.Current.MakeExecutable(Paths.GameExe); } catch (Exception) { }
            var psi = new ProcessStartInfo { FileName = Paths.GameExe, WorkingDirectory = Paths.ReDir, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
            psi.ArgumentList.Add(Paths.Eboot); psi.ArgumentList.Add("--shaders");
            using var p = Process.Start(psi)!;
            void Line(string? l)
            {
                if (l == null || !l.StartsWith("[shaders]")) return;
                var m = Regex.Match(l, @"^\[shaders\] (\d+) of (\d+)$");
                if (m.Success) report($"Preparing the game's shaders ({m.Groups[1].Value} of {m.Groups[2].Value})", (double)int.Parse(m.Groups[1].Value) / Math.Max(1, int.Parse(m.Groups[2].Value)));
                else log(l);
            }
            p.OutputDataReceived += (_, e) => Line(e.Data); p.ErrorDataReceived += (_, _) => { };
            p.BeginOutputReadLine(); p.BeginErrorReadLine();
            using var limit = CancellationTokenSource.CreateLinkedTokenSource(ct);
            limit.CancelAfter(TimeSpan.FromMinutes(20));
            using (limit.Token.Register(() => { try { p.Kill(true); } catch (Exception) { } }))
                await p.WaitForExitAsync(CancellationToken.None);
            if (p.ExitCode != 0) log($"[launcher] the shaders weren't all prepared (exit code {p.ExitCode}): the game makes the rest while playing");
        }
        catch (Exception ex) { log("[launcher] the shaders weren't prepared: " + ex.Message); }
    }

    static async Task<(int code, string tail)> RunBuild(bool pgo, string profile, Report report, Action<string> log, CancellationToken ct)
    {
        var args = new List<string> { "--game", "v111", "--regen", "--lto" };
        if (pgo) { args.Add("--pgo-use"); args.Add(profile); }
        var psi = Plat.Current.Toolchain.BuildProcess(ToolsDir, RecompDir, args);
        using var p = Process.Start(psi)!;
        var tail = new Queue<string>();
        void Line(string? l)
        {
            if (l == null) return;
            lock (tail) { tail.Enqueue(l); while (tail.Count > 30) tail.Dequeue(); }
            var m = Regex.Match(l, @"^\[compile\] (\d+)/(\d+)");
            if (m.Success) report($"Building the game: compiling ({m.Groups[1].Value} of {m.Groups[2].Value})", 0.15 + 0.6 * int.Parse(m.Groups[1].Value) / int.Parse(m.Groups[2].Value));
            else if (l.StartsWith("[stage] translating the game")) report("Building the game: translating its code (a few minutes)", 0.02);
            else if (l.StartsWith("[stage] translating the SPU")) report("Building the game: translating its SPU programs", 0.12);
            else if (l.StartsWith("[stage] linking")) report("Building the game: linking and optimising (several minutes)", 0.8);
            if (l.StartsWith("[stage]") || l.StartsWith("built ")) log(l);
        }
        p.OutputDataReceived += (_, e) => Line(e.Data); p.ErrorDataReceived += (_, e) => Line(e.Data);
        p.BeginOutputReadLine(); p.BeginErrorReadLine();
        using (ct.Register(() => { try { p.Kill(true); } catch (Exception) { } }))
            await p.WaitForExitAsync(CancellationToken.None);
        ct.ThrowIfCancellationRequested();
        string t; lock (tail) t = string.Join("\n", tail);
        return (p.ExitCode, t);
    }

    // ---- helpers
    /// <summary>Free space on the drive (Linux: the mount) of the MNR folder, in bytes.</summary>
    public static long FreeBytes() { try { return Plat.Current.FreeBytes(Paths.Root); } catch (Exception) { return long.MaxValue; } }
}
