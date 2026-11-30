using System.Diagnostics;
using System.Security.Cryptography;
using MNRLauncher.Core;

// MNR PC setup for the command line (Linux port).
//
// The same stages as the Windows launcher's GameSetup.cs (disc, 1.11 update, executable, voice firmware), with the same
// output layout and checks, calling the launcher's own Core classes (IsoReader, PkgInstaller, SelfDecrypter) that are
// linked in by the project. GameSetup.cs and Paths.cs themselves can't be linked (they depend on Updater.cs, which uses
// WPF and DPAPI), so the thin orchestration is repeated here; keep it in step with GameSetup.cs.
//
// Not done here (the Windows launcher's stages 4 and 5): tools download and build. Build with re/recomp/build.py.

return await Cli.Run(args);

static class Cli
{
    // GameSetup.EbootElfSha: SHA-256 of the decrypted 1.11 EBOOT.elf
    const string EbootElfSha = "1da79f0955289357ec36a5684085009b549f1da8bb390e304d27dd7796d4c3b2";
    const string TitleId = "BCUS98167";
    const string UpdateContentIdPrefix = "UP9000-BCUS98167_00-MODNATIONKART002";

    static string root = "", GameData = "", Hdd0 = "", InstalledUsrdir = "", Eboot = "";

    const string Usage = """
        MNR PC setup (command line)

        dotnet run --project launcher/MNRSetupCli -- --root <repo root> --disc "<disc folder or .iso>" --update "<1.11 update .pkg>" [--pup "<PS3UPDAT.PUP>"]

          --root    the MNR folder (the repo root): extracted/, hdd0/, re/bin_v111/ and firmware/ are made inside it
          --disc    the US disc (BCUS98167): a decrypted .iso, or the folder that contains PS3_GAME
          --update  the 1.11 update package (UP9000-BCUS98167_00-MODNATIONKART002-...pkg)
          --pup     optional PS3 system update (PS3UPDAT.PUP) for voice chat, copied to firmware/PS3UPDAT.PUP
                    (not needed when the disc has PS3_UPDATE/PS3UPDAT.PUP)

        Stages already done are skipped. Tools and the build are not part of this: run re/recomp/build.py afterwards.
        """;

    public static async Task<int> Run(string[] args)
    {
        string? rootArg = null, disc = null, pkg = null, pup = null;
        for (int i = 0; i < args.Length; i++)
        {
            string a = args[i];
            string Next() => i + 1 < args.Length ? args[++i] : throw new ArgumentException($"{a} needs a value.");
            switch (a)
            {
                case "--root": rootArg = Next(); break;
                case "--disc": disc = Next(); break;
                case "--update": pkg = Next(); break;
                case "--pup": pup = Next(); break;
                case "-h": case "--help": Console.WriteLine(Usage); return 0;
                default: Console.Error.WriteLine($"Unknown argument: {a}\n\n{Usage}"); return 2;
            }
        }
        if (rootArg == null) { Console.Error.WriteLine("--root is required.\n\n" + Usage); return 2; }
        root = Path.GetFullPath(rootArg);
        if (!Directory.Exists(root)) { Console.Error.WriteLine($"The root folder doesn't exist: {root}"); return 2; }
        GameData = Path.Combine(root, "extracted", "PS3_GAME");
        Hdd0 = Path.Combine(root, "hdd0");
        InstalledUsrdir = Path.Combine(Hdd0, "game", TitleId, "USRDIR");
        Eboot = Path.Combine(root, "re", "bin_v111", "EBOOT.elf");

        var sw = Stopwatch.StartNew();
        try
        {
            // order as the launcher's SetupPage: system update file, disc, update
            if (pup != null) UseSystemUpdate(pup); else Voice();
            if (DiscDone) Log("Disc files: already copied.");
            else if (disc == null) throw new ArgumentException("--disc is required (the disc isn't copied yet).");
            else InstallDisc(disc);
            if (UpdateDone) Log("1.11 update: already installed.");
            else if (pkg == null) throw new ArgumentException("--update is required (the update isn't installed yet).");
            else InstallUpdate(pkg);
            Log($"Done in {sw.Elapsed:hh\\:mm\\:ss}. Tools and build: not part of this tool (re/recomp/build.py).");
            return 0;
        }
        catch (Exception e) when (e is IOException or InvalidDataException or ArgumentException or UnauthorizedAccessException)
        {
            Console.Error.WriteLine($"\nSetup failed: {e.Message}");
            return 1;
        }
    }

    // GameSetup.DiscDone / UpdateDone / VoiceReady
    static bool DiscDone => File.Exists(Path.Combine(GameData, "USRDIR", "EBOOT.BIN")) && File.Exists(Path.Combine(GameData, "PARAM.SFO"));
    static bool UpdateDone => File.Exists(Eboot) && File.Exists(Path.Combine(InstalledUsrdir, "EBOOT.BIN"));
    static bool VoiceReady =>
        File.Exists(Path.Combine(root, "firmware", "libcelpdec.prx")) || File.Exists(Path.Combine(root, "extracted", "PS3_UPDATE", "PS3UPDAT.PUP"))
        || File.Exists(Path.Combine(root, "firmware", "PS3UPDAT.PUP"));

    static void Log(string s) => Console.WriteLine(s);

    static long lastTick;
    static void Progress(string what, long done, long total)
    {
        long now = Environment.TickCount64;
        if (done < total && now - lastTick < 2000) return;   // a line every 2 s
        lastTick = now;
        Log($"{what} ({done / 1e9:0.0} / {total / 1e9:0.0} GB)");
    }

    static void Voice() =>
        Log(VoiceReady ? "Voice firmware: found (the game takes libcelpdec/libcelpenc out of the system update on first use)."
                       : "Voice firmware: not found (the game still runs; voice chat stays off until a PS3UPDAT.PUP is given with --pup).");

    // GameSetup.UseSystemUpdate: check the "SCEUF" header, copy to firmware/PS3UPDAT.PUP. (voice_celp.c extracts the codec from it at run time.)
    static void UseSystemUpdate(string pup)
    {
        var to = Path.Combine(root, "firmware", "PS3UPDAT.PUP");
        if (File.Exists(to) && new FileInfo(to).Length == new FileInfo(pup).Length) { Log("System update file: already in firmware/."); return; }
        using (var f = File.OpenRead(pup)) { var h = new byte[5]; f.ReadExactly(h); if (h[0] != 'S' || h[1] != 'C' || h[2] != 'E' || h[3] != 'U' || h[4] != 'F') throw new InvalidDataException("That isn't a PS3 system update file (PS3UPDAT.PUP)."); }
        Directory.CreateDirectory(Path.GetDirectoryName(to)!);
        File.Copy(pup, to, true);
        Log("System update file copied (voice chat).");
    }

    static string? TitleIdOf(string sfoPath) => File.Exists(sfoPath) ? PkgInstaller.SfoString(File.ReadAllBytes(sfoPath), "TITLE_ID") : null;

    // ---- 1. disc: GameSetup.InstallDisc
    static void InstallDisc(string source)
    {
        var dest = Path.Combine(root, "extracted");
        Directory.CreateDirectory(dest);
        if (File.Exists(source))
        {
            Log("Reading the disc image...");
            using var iso = new IsoReader(source);
            var sfo = iso.Entries.Find(e => e.Path.Equals("PS3_GAME/PARAM.SFO", StringComparison.OrdinalIgnoreCase))
                      ?? throw new InvalidDataException("This disc image has no PS3_GAME/PARAM.SFO: is it a PS3 game?");
            var id = PkgInstaller.SfoString(iso.Read(sfo), "TITLE_ID");
            if (id != TitleId) throw new InvalidDataException($"This is {id ?? "an unknown disc"}, not the US ModNation Racers disc ({TitleId}): the PC version is made from the US game and its 1.11 update.");
            iso.Extract(dest, (d, t) => Progress("Copying the disc", d, t), CancellationToken.None);
        }
        else if (Directory.Exists(source))
        {
            var dir = Directory.Exists(Path.Combine(source, "PS3_GAME")) ? source
                    : Path.GetFileName(source.TrimEnd('/')).Equals("PS3_GAME", StringComparison.OrdinalIgnoreCase) ? Path.GetDirectoryName(source.TrimEnd('/'))! : source;
            if (!Directory.Exists(Path.Combine(dir, "PS3_GAME", "USRDIR"))) throw new InvalidDataException("That folder has no PS3_GAME/USRDIR: give the game folder from your disc dump (the one containing PS3_GAME).");
            var id = TitleIdOf(Path.Combine(dir, "PS3_GAME", "PARAM.SFO"));
            if (id != TitleId) throw new InvalidDataException($"This is {id ?? "an unknown game"}, not the US ModNation Racers ({TitleId}).");
            var eb = Path.Combine(dir, "PS3_GAME", "USRDIR", "EBOOT.BIN");
            using (var f = File.OpenRead(eb)) { var h = new byte[3]; f.ReadExactly(h); if (h[0] != 'S' || h[1] != 'C' || h[2] != 'E') throw new InvalidDataException("The disc's EBOOT.BIN looks encrypted or damaged: use a decrypted dump."); }
            var files = new List<(string From, string Rel, long Size)>();
            foreach (var f in Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories))
            {
                var rel = Path.GetRelativePath(dir, f).Replace('\\', '/');
                if (IsoReader.Wanted(rel)) files.Add((f, rel, new FileInfo(f).Length));
            }
            long total = 0, done = 0; foreach (var x in files) total += x.Size;
            foreach (var (from, rel, size) in files)
            {
                var to = Path.Combine(dest, rel.Replace('/', Path.DirectorySeparatorChar));
                Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                File.Copy(from, to, true); done += size;
                Progress("Copying the disc", done, total);
            }
        }
        else throw new FileNotFoundException("Give a disc image (.iso) or a game folder.", source);
        if (!DiscDone) throw new InvalidDataException("The disc copy is incomplete (no PS3_GAME/USRDIR/EBOOT.BIN).");
        Log("Disc files copied.");
    }

    // ---- 2 + 3. update and executable: GameSetup.InstallUpdate
    static void InstallUpdate(string pkg)
    {
        if (!File.Exists(pkg)) throw new FileNotFoundException("Give your ModNation Racers 1.11 update package (.pkg).", pkg);
        var id = PkgInstaller.ContentId(pkg);
        if (!id.StartsWith(UpdateContentIdPrefix)) throw new InvalidDataException($"That package is {id}, not the ModNation Racers 1.11 update ({UpdateContentIdPrefix}).");
        Log($"Installing the 1.11 update ({id})...");
        var r = PkgInstaller.Install(pkg, Hdd0);
        Log($"  {r.Files} files written under hdd0/game/{r.TitleId}/");
        Log("Decrypting the game's executable...");
        var elf = SelfDecrypter.Decrypt(File.ReadAllBytes(Path.Combine(InstalledUsrdir, "EBOOT.BIN")));
        var sha = Convert.ToHexString(SHA256.HashData(elf)).ToLowerInvariant();
        if (sha != EbootElfSha) throw new InvalidDataException("The update's executable isn't the 1.11 one this PC version is made for.");
        Log($"  EBOOT.elf SHA-256 matches the 1.11 executable ({elf.Length} bytes).");
        Directory.CreateDirectory(Path.GetDirectoryName(Eboot)!);
        File.WriteAllBytes(Eboot, elf);
        Log("1.11 update installed.");
    }
}
