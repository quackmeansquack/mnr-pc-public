using MNRLauncher.Core;

namespace MNRLauncher;

/// <summary>The command-line test modes of the WPF launcher's App.OnStartup, with the same arguments and the same output
/// files. They run from Program.Main before Avalonia starts (no window, no dispatcher: the WPF versions that had to hop
/// to the UI thread, like --play's exit handling, are plain blocking code here). Run returns the process exit code, or
/// null when args are not a test mode (start the app). --shot is the one mode that needs the UI: Run returns null for it
/// and App starts the window and calls MainWindow.SaveShots (see ShotOptions.Parse).
///
///   --play                                      start the game as PLAY would (saved settings), game output in logs/last_run.txt; exits with the game's code
///   --install-pkg|--list-pkg &lt;pkg&gt;               install / list a DLC package; output in pkg_install.txt (launcher data folder)
///   --mod-pkg &lt;pkg&gt; &lt;mods folder&gt;              import a mod package into the given folder; output as above
///   --install-creation &lt;out.txt&gt; &lt;id[,id...]&gt;   CreationDownload.Install with the saved settings
///   --prepare &lt;out.txt&gt;                          CreationSync.Prepare with the saved settings
///   --public-setup &lt;disc&gt; &lt;update.pkg&gt; &lt;log&gt;    the Setup page's steps without the window (MNR_ROOT: the install)
///   --iso-extract &lt;disc.iso&gt; &lt;folder&gt;           copy PS3_GAME, PS3_UPDATE and PS3_DISC.SFB out of an image
///   --pkg-install &lt;pkg&gt; &lt;hdd0 folder&gt;           install a package as the public edition's setup does
///   --unself &lt;EBOOT.BIN&gt; &lt;out.elf&gt;              decrypt the game's executable
///   --rpcn-friends &lt;out.txt&gt; [npid...]           the saved account's RPCN friends, after sending a friend request to each npid
///   --selftest &lt;out.txt&gt;                         creation check, bug report, save backup, crash check, installed release, voice codec
///   --import-save &lt;out.txt&gt; &lt;zip|folder&gt; &lt;name&gt;  import a PS3 save into a new save profile &lt;name&gt; (not switched to)
///   --shot &lt;folder&gt; [theme]                      (UI) every page drawn to PNG files; no theme: every theme, one sub-folder each</summary>
public static class TestModes
{
    public static int? Run(string[] args)
    {
        if (args.Length == 0) return null;
        var a = args;
        try
        {
            if (a.Length >= 2 && (a[0] == "--install-pkg" || a[0] == "--list-pkg"))
                return ToPkgLog(w =>
                {
                    var r = PkgInstaller.Install(a[1], Paths.Hdd0, a[0] == "--list-pkg");
                    w.WriteLine($"{r.ContentId} -> {r.TitleId}: {r.Files} files");
                });
            if (a.Length >= 3 && a[0] == "--mod-pkg")
                return ToPkgLog(w =>
                {
                    var r = PkgInstaller.ExtractMod(a[1], a[2]);
                    w.WriteLine($"{r.Name}: {r.Files} files in {r.Folder}");
                    foreach (var s in r.Skipped) w.WriteLine("skipped " + s);
                    w.WriteLine("dlc=" + PkgInstaller.IsDlc(a[1]));
                });
            if (a.Contains("--play")) return Play();
            if ((a.Length >= 3 && a[0] == "--install-creation") || (a.Length >= 2 && a[0] == "--prepare")) return CreationTest(a);
            if (a.Length == 4 && a[0] == "--public-setup") return PublicSetup(a);
            if (a.Length == 3 && a[0] == "--iso-extract")
            {
                try { using var iso = new IsoReader(a[1]); iso.Extract(a[2], null, default); }
                catch (Exception ex) { File.WriteAllText(Path.Combine(a[2], "error.txt"), ex.ToString()); }
                return 0;
            }
            if (a.Length == 3 && a[0] == "--pkg-install")
            {
                try { var r = PkgInstaller.Install(a[1], a[2]); File.WriteAllText(Path.Combine(a[2], "result.txt"), $"{r.ContentId} {r.TitleId} {r.Files} files"); }
                catch (Exception ex) { File.WriteAllText(Path.Combine(a[2], "error.txt"), ex.ToString()); }
                return 0;
            }
            if (a.Length == 3 && a[0] == "--unself")
            {
                try { File.WriteAllBytes(a[2], SelfDecrypter.Decrypt(File.ReadAllBytes(a[1]))); }
                catch (Exception ex) { File.WriteAllText(a[2] + ".error.txt", ex.ToString()); }
                return 0;
            }
            if (a.Length >= 2 && a[0] == "--rpcn-friends") return RpcnFriends(a);
            if (a.Length >= 2 && a[0] == "--selftest") return SelfTest(a);
            if (a.Length == 3 && a[0] == "--add-roadtrip")   // the Updates page's Add my Road Trip files
            {
                var o = new StringWriter(); var clock = System.Diagnostics.Stopwatch.StartNew();
                try { var p = RoadTrip.Add(a[2]); o.WriteLine($"added in {clock.ElapsedMilliseconds} ms, ready {RoadTrip.Ready}; problems {p.Count}"); foreach (var x in p) o.WriteLine(x); }
                catch (Exception ex) { o.WriteLine("ERROR " + ex); }
                File.WriteAllText(a[1], o.ToString());
                return 0;
            }
            if (a.Length == 3 && a[0] == "--import-vita")   // the My creations page's Import Vita tracks
            {
                var o = new StringWriter();
                try { var r = VitaImport.Import(a[2]); o.WriteLine($"added {string.Join(" / ", r.Added)}; had {r.Had.Count}; others {r.Others}"); foreach (var f in r.Failed) o.WriteLine("failed " + f); foreach (var i in CreationLibrary.Scan([])) o.WriteLine($"{i.Id} {i.Name} by {i.Creator}, {i.Files.Count} files, picture {i.Picture != null}: {(i.Problems.Count == 0 ? "in order" : string.Join(" ", i.Problems))}"); }
                catch (Exception ex) { o.WriteLine("ERROR " + ex.Message); }
                File.WriteAllText(a[1], o.ToString());
                return 0;
            }
            if (a.Length == 4 && a[0] == "--import-save")   // the Save profiles page's Import PS3 save, into a new profile (not switched to)
            {
                var o = new StringWriter();
                try
                {
                    var save = SaveImport.Read(a[2]);
                    var dir = Profiles.Create(a[3], null);
                    o.WriteLine($"{save.Title} / {save.Detail}: {save.Files.Count} files, protected {string.Join(" ", save.Protected)}");
                    o.WriteLine("installed " + SaveImport.Install(save, dir));
                }
                catch (Exception ex) { o.WriteLine("ERROR " + ex.Message); }
                File.WriteAllText(a[1], o.ToString());
                return 0;
            }
        }
        catch (Exception ex) { Console.Error.WriteLine(ex); return 1; }
        return null;   // --shot, or a normal start
    }

    /// <summary>Runs body with a log written to pkg_install.txt in the launcher data folder (ERROR line on failure).</summary>
    static int ToPkgLog(Action<StringWriter> body)
    {
        var log = new StringWriter();
        try { body(log); }
        catch (Exception ex) { log.WriteLine("ERROR " + ex.Message); }
        Directory.CreateDirectory(Paths.LauncherData);
        File.WriteAllText(Path.Combine(Paths.LauncherData, "pkg_install.txt"), log.ToString());
        return 0;
    }

    /// <summary>--play: no window; starts the game as PLAY would, with the saved settings (online sign-in and its ticket
    /// service included), and returns its exit code. MNR_HEADLESS=1, MNR_PAD_SCRIPT=... set for the launcher reach the game.</summary>
    static int Play()
    {
        var s = Settings.Load();
        s.KeepConsole = false;   // (not saved) no console window: the log goes to the file
        var mods = ModManager.Scan(s).Where(m => m.Enabled).OrderBy(m => s.EnabledMods.IndexOf(m.Id)).ToList();
        try { foreach (var n in Task.Run(() => CreationSync.Prepare(s)).GetAwaiter().GetResult()) Console.WriteLine("[creations] " + n); } catch (Exception) { }
        try { if (Task.Run(() => ModSpotServer.Update(s)).GetAwaiter().GetResult() is { } n) Console.WriteLine("[modspot] " + n); } catch (Exception) { }
        var p = GameRunner.Start(s, mods);
        p.WaitForExit();
        Thread.Sleep(1500);   // (the game's output files settle)
        return p.ExitCode;
    }

    /// <summary>--install-creation &lt;out.txt&gt; &lt;id,...&gt; and --prepare &lt;out.txt&gt;.</summary>
    static int CreationTest(string[] a)
    {
        var o = new StringWriter();
        try
        {
            var s = Settings.Load();
            if (a[0] == "--prepare") foreach (var n in Task.Run(() => CreationSync.Prepare(s, t => o.WriteLine("  " + t))).GetAwaiter().GetResult()) o.WriteLine(n);
            else foreach (var id in a[2].Split(','))
                    o.WriteLine($"{id}: {Task.Run(() => CreationDownload.Install(s, int.Parse(id), t => o.WriteLine("  " + t))).GetAwaiter().GetResult()}");
        }
        catch (Exception ex) { o.WriteLine("ERROR " + ex.Message); }
        File.WriteAllText(a[1], o.ToString());
        return 0;
    }

    /// <summary>--public-setup &lt;disc&gt; &lt;update.pkg&gt; &lt;log.txt&gt;.</summary>
    static int PublicSetup(string[] a)
    {
        var log = new StringWriter(); var t0 = DateTime.Now;
        void Rep(string s, double f) { lock (log) log.WriteLine($"{(DateTime.Now - t0).TotalSeconds,6:0}s {s}"); }
        try
        {
            Task.Run(async () =>
            {
                Paths.EnsureFolders();
                if (!GameSetup.RuntimePresent) await GameSetup.FetchRuntime(Rep, default);
                await GameSetup.InstallDisc(a[1], Rep, default);
                await GameSetup.InstallUpdate(a[2], Rep, default);
                await GameSetup.EnsureTools(Rep, default);
                await GameSetup.Build(Rep, s => Rep(s, -1), default);
                Rep("complete: " + GameSetup.Complete, 1);
            }).GetAwaiter().GetResult();
        }
        catch (Exception ex) { Rep("FAILED: " + ex, -1); }
        lock (log) File.WriteAllText(a[3], log.ToString());
        return 0;
    }

    /// <summary>--rpcn-friends &lt;out.txt&gt; [npid...].</summary>
    static int RpcnFriends(string[] a)
    {
        var o = new StringWriter();
        try
        {
            var s = Settings.Load();
            using var c = RpcnClient.Connect(string.IsNullOrWhiteSpace(s.RpcnHost) ? RpcnClient.DefaultHost : s.RpcnHost);
            c.Login(s.RpcnUser.Trim(), s.RpcnPassword, s.RpcnToken.Trim());
            o.WriteLine("signed in as " + c.OnlineName);
            foreach (var n in a.Skip(2)) o.WriteLine($"friend request to {n}: {RpcnClient.ErrorName(c.AddFriend(n))}");
            lock (c.Friends)
            {
                foreach (var (n, f) in c.Friends) o.WriteLine($"friend {n} {RpcnClient.PresenceLine(f)}");
                foreach (var n in c.RequestsReceived) o.WriteLine("request from " + n);
                foreach (var n in c.RequestsSent) o.WriteLine("request to " + n);
            }
        }
        catch (Exception ex) { o.WriteLine("ERROR " + ex.Message); }
        File.WriteAllText(a[1], o.ToString());
        return 0;
    }

    /// <summary>--selftest &lt;out.txt&gt;.</summary>
    static int SelfTest(string[] a)
    {
        var o = new StringWriter();
        try
        {
            var s = Settings.Load();
            o.WriteLine("== check"); foreach (var l in CreationInstaller.Check()) o.WriteLine(l);
            o.WriteLine("== bug report " + BugReport.Make());
            o.WriteLine("== backup " + SaveBackup.Make(Profiles.Active(s), "test"));
            var c = BugReport.LastCrash();
            o.WriteLine("== last crash " + (c == null ? "none" : $"{c.Value.file} {c.Value.when}"));
            o.WriteLine("== installed release " + Updater.InstalledRelease(Paths.Root));
            o.WriteLine("== codec " + PcSettings.VoiceCodec().state + "; mics: " + string.Join(" | ", PcSettings.Microphones()));
        }
        catch (Exception ex) { o.WriteLine("ERROR " + ex); }
        File.WriteAllText(a[1], o.ToString());
        return 0;
    }
}

/// <summary>The arguments of --shot: <c>--shot &lt;folder&gt; [theme]</c>. Without a theme every theme is drawn, each into
/// its own sub-folder of the folder; with one, only that theme, straight into the folder.</summary>
public sealed record ShotOptions(string Folder, string? Theme)
{
    public static ShotOptions? Parse(string[] args)
    {
        int i = Array.IndexOf(args, "--shot");
        if (i < 0 || i + 1 >= args.Length) return null;
        string? theme = null;
        if (i + 2 < args.Length)
        {   // the theme's name, case-insensitive, "_" for a space ("Studio_light")
            static string Norm(string x) => x.Replace('_', ' ').Trim().ToLowerInvariant();
            theme = Themes.All.FirstOrDefault(t => Norm(t.Name) == Norm(args[i + 2]))?.Name
                    ?? throw new ArgumentException($"Unknown theme '{args[i + 2]}'. Themes: {string.Join(", ", Themes.All.Select(t => t.Name))}");
        }
        return new ShotOptions(args[i + 1], theme);
    }
}
