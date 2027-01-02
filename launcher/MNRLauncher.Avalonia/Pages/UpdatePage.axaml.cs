using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Interactivity;
using Avalonia.Threading;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Pages;

/// <summary>Updates page: the installed release and whether there is a newer one, what is new, the DLC, and the install folder.
/// (The repository and access token are in Settings > Advanced.)</summary>
public partial class UpdatePage : UserControl, IRefresh, IUpdatePage
{
    Updater.Plan? plan;
    CancellationTokenSource? cts;

    public UpdatePage() => InitializeComponent();

    /// <summary>Re-reads what is installed, the newest release's notes, the DLC and the install folder (does nothing while busy).</summary>
    public void Refresh()
    {
        if (cts != null) return;   // busy
        Folder.Text = Paths.Root;
        FolderState.Text = Paths.Installed ? "The game is installed here." : "Nothing installed here yet.";
        var s = MainWindow.Settings; var installed = Updater.InstalledRelease(Paths.Root);
        Have.Text = (installed != null ? $"Installed: release {installed}" : Paths.Installed ? "Installed: a release from before this was recorded" : "Not installed yet") + $"   ·   launcher {MainWindow.LauncherVersion}";
        if (plan == null)
        {
            bool newer = MainWindow.Current?.UpdateReady == true || (installed != null && s.LatestRelease.Length > 0 && installed != s.LatestRelease);
            ShowState(!Paths.Installed ? "The game isn't installed yet" : newer ? $"Release {s.LatestRelease} is available" : installed == null ? "Check whether there's a newer release" : MainWindow.ReleaseKnown ? "You have the newest release" : $"Release {installed} is installed");
        }
        ShowNews(s.LatestRelease, s.LatestNotes);
        _ = ShowDlc(); ShowRoadTrip();
    }

    void ShowState(string text) => State.Text = text;
    void ShowNews(string release, string notes)
    {
        NewsPanel.IsVisible = notes.Length > 0;
        NewsTitle.Text = $"WHAT'S NEW IN {release}";
        Services.NotesText.Show(Notes, notes);
    }

    /// <summary>Lists the installed DLC by name.</summary>
    async Task ShowDlc()
    {
        DlcList.Result d;
        try { d = await Task.Run(DlcList.Read); } catch (Exception ex) { DlcState.Text = "Couldn't read the installed DLC: " + ex.Message; return; }
        DlcItems.Children.Clear();
        DlcState.Text = d.Licenses == 0 ? "No DLC installed." : "Installed DLC";
        void Line(string kind, List<string> names)
        {
            if (names.Count == 0) return;
            var g = new Grid { ColumnDefinitions = new ColumnDefinitions("130,*"), Margin = new Thickness(0, 6, 0, 0) };
            var t = new TextBlock { Text = string.Join(", ", names), TextWrapping = Avalonia.Media.TextWrapping.Wrap }; Grid.SetColumn(t, 1);
            g.Children.Add(new TextBlock { Text = $"{kind} ({names.Count})", Classes = { "sub" } }); g.Children.Add(t);
            DlcItems.Children.Add(g);
        }
        Line("Track packs", d.Packs); Line("Characters", d.Characters); Line("Karts", d.Karts);
        if (d.Licenses > 0 && d.Other > 0) DlcItems.Children.Add(new TextBlock { Text = d.Packs.Count + d.Characters.Count + d.Karts.Count > 0 ? $"And {d.Other} more with other parts." : $"{d.Other} licenses.", Classes = { "sub" }, Margin = new Thickness(0, 6, 0, 0) });
    }

    /// <summary>The account updates come from (Settings > Advanced), or null with a note if it is incomplete.</summary>
    Updater.Account? Account()
    {
        var a = Updater.LoadAccount();
        if (a.Ready) return a;
        Status.Text = "Enter the repository and an access token first, in Settings > Advanced.";
        return null;
    }

    /// <summary>The folder in the box as a full path, or null if it is empty, unusable or the one already in use.</summary>
    string? NewFolder()
    {
        var want = (Folder.Text ?? "").Trim().Trim('"');
        if (want.Length == 0) return null;
        try { want = Path.TrimEndingDirectorySeparator(Path.GetFullPath(want)); } catch (Exception) { return null; }
        return string.Equals(want, Path.TrimEndingDirectorySeparator(Paths.Root), Plat.Current.PathComparison) ? null : want;
    }

    /// <summary>A different install folder in the box: after a yes it is remembered and the launcher restarts there. True if
    /// the caller must stop: the launcher is closing, or the folder in the box is not the one in use.</summary>
    async Task<bool> FolderChanged()
    {
        var want = NewFolder();
        if (want == null) return false;
        if (cts != null || SetupPage.Running || GameRunner.IsRunning)
        {
            await Dialogs.Message("Wait for the setup, the update or the game to finish before changing the install folder.", "Install folder", DialogIcon.Information);
            return true;
        }
        var text = $"Use this install folder?\n{want}\n\nThe launcher restarts to use it."
                 + (Paths.Installed ? $"\n\nNothing is moved: the game, saves and settings stay in\n{Paths.Root}\nTo keep them, move that folder's contents to the new one while the launcher is closed. Otherwise the game is set up again there." : "");
        if (!await Dialogs.Confirm(text, "Install folder")) return true;
        try
        {
            Directory.CreateDirectory(want);
            Paths.SetChosenRoot(want, Paths.Root);
        }
        catch (Exception ex) { await Dialogs.Message($"That folder can't be used: {ex.Message}", "Install folder", DialogIcon.Warning); return true; }
        RestartLauncher();
        return true;
    }

    /// <summary>"Use this folder" is only there to press while the box holds another folder.</summary>
    void Folder_TextChanged(object? sender, TextChangedEventArgs e) => UseFolderButton.IsEnabled = NewFolder() != null;

    async void UseFolder_Click(object? sender, RoutedEventArgs e) => await FolderChanged();

    /// <summary>Starts a new launcher and closes this one (Updater.Restart only starts the new one).</summary>
    static void RestartLauncher()
    {
        Updater.Restart();
        (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.Shutdown();
    }

    /// <summary>Lets the player choose the install folder (appending MNR unless the folder is already named so).</summary>
    async void Browse_Click(object? sender, RoutedEventArgs e)
    {
        var d = await Dialogs.OpenFolder("Install folder (about 17 GB)");
        if (d == null) return;
        Folder.Text = Path.Combine(d, d.TrimEnd(Path.DirectorySeparatorChar).EndsWith("MNR", StringComparison.OrdinalIgnoreCase) ? "" : "MNR");
        await FolderChanged();
    }

    /// <summary>Starts a check, as the button does (the sidebar's "Update available" notice).</summary>
    public void CheckNow() { if (cts == null) Check_Click(this, new RoutedEventArgs()); }

    /// <summary>Fetches the latest release and compares it with the installed files, enabling Apply when something is missing.</summary>
    async void Check_Click(object? sender, RoutedEventArgs e)
    {
        if (await FolderChanged()) return;
        var a = Account();
        if (a == null) return;
        Busy(true); ApplyButton.IsVisible = false; plan = null;
        try
        {
            Status.Text = "Asking GitHub for the latest release...";
            var m = await Updater.FetchManifest(a, cts!.Token);
            var root = Paths.Root;
            var p = await Task.Run(() => Updater.Compare(root, m, s => Dispatcher.UIThread.Post(() => Status.Text = s)));
            plan = p;
            MainWindow.Settings.LatestRelease = m.Version; MainWindow.Settings.LatestNotes = m.AllNotes; MainWindow.Settings.Save(); MainWindow.ReleaseKnown = true;
            ShowNews(m.Version, m.AllNotes);
            if (p.UpToDate) { ShowState("You have the newest release"); Status.Text = "Checked just now: everything is up to date."; }
            else
            {
                var parts = p.Packs.Select(x => x.Name).ToList();
                if (p.LauncherUpdate) parts.Add("launcher");
                Status.Text = $"{(Paths.Installed ? "Update" : "Install")}: {p.DownloadBytes / 1e9 + p.LauncherBytes / 1e9:0.00} GB to download ({string.Join(", ", parts)}).";
                ApplyButton.Content = Paths.Installed ? "Install update" : "Install"; ApplyButton.IsVisible = true;
                ShowState($"Release {m.Version} is available");
            }
        }
        catch (OperationCanceledException) { Status.Text = "Cancelled."; }
        catch (Exception ex) { Status.Text = ex.Message; }
        finally { Busy(false); }
    }

    /// <summary>Backs up saves, downloads and applies the planned update, then restarts the launcher or rebuilds the game.</summary>
    async void Apply_Click(object? sender, RoutedEventArgs e)
    {
        if (await FolderChanged()) return;
        var a = Account();
        if (a == null || plan == null) return;
        if (GameRunner.IsRunning) { Status.Text = "Close the game first."; return; }
        Busy(true); ApplyButton.IsVisible = false;
        var p = plan; bool updated = false;
        try
        {
            var root = Paths.Root;
            var settings = MainWindow.Settings;
            if (Paths.Installed) { Status.Text = "Backing up your saves…"; await Task.Run(() => SaveBackup.Active(settings, "before-update")); }
            await Task.Run(() => Updater.Apply(root, a, p, (done, total, text) => Dispatcher.UIThread.Post(() =>
            {
                Bar.Value = total > 0 ? 1000.0 * done / total : 0; Status.Text = text;
            }), cts!.Token));
            plan = null;
            Status.Text = "Installed and up to date.";
            var notBuilt = "";
#if PUBLIC_EDITION
            if (p.Packs.Count > 0 && GameSetup.DiscDone && GameSetup.UpdateDone)
            {   // new runtime source: the game is built again (only what changed is recompiled), before a launcher update
                // restarts the launcher (launchers up to v2026.12.11.2241 restarted first and never rebuilt)
                try
                {
                    await GameSetup.EnsureTools((t, f) => Dispatcher.UIThread.Post(() => Status.Text = t), cts!.Token);
                    await GameSetup.Build((t, f) => Dispatcher.UIThread.Post(() => { Status.Text = t; if (f >= 0) Bar.Value = 1000 * f; }), _ => { }, cts!.Token);
                    Status.Text = "Updated and rebuilt.";
                }
                catch (ToolchainMissingException)
                {   // Linux: the build tools are checked on the Setup page, which lists what to install
                    Status.Text = "Updated. The game can't be rebuilt yet: some tools the build needs aren't installed. Open Setup to see what to install, then press Set up.";
                }
                catch (Exception ex) when (p.LauncherUpdate)
                {   // the new launcher is still put in place, and offers the rebuild at its start
                    notBuilt = $"\n\n{(ex is OperationCanceledException ? "The game's rebuild was cancelled." : $"The game couldn't be rebuilt: {ex.Message}")} The new launcher offers to rebuild it.";
                }
                MainWindow.SetupChanged();
            }
#endif
            if (p.LauncherUpdate)
            {
                await Dialogs.Message("The launcher was updated and restarts now." + notBuilt, "Updated", DialogIcon.Information);
                RestartLauncher();
                return;
            }
            updated = true;
        }
        catch (OperationCanceledException) { Status.Text = "Cancelled (finished parts are kept; Check for updates continues)."; }
        catch (Exception ex) { Status.Text = ex.Message; }
        finally { Busy(false); }
        if (updated) { MainWindow.Current?.UpdateDone(); Refresh(); }
    }

    /// <summary>Cancels the running check or update.</summary>
    void Cancel_Click(object? sender, RoutedEventArgs e) => cts?.Cancel();

    /// <summary>Installs the player's own DLC packages (PkgInstaller): their license files go into the game's folder.</summary>
    async void InstallPkg_Click(object? sender, RoutedEventArgs e)
    {
        var files = await Dialogs.OpenFiles("Install DLC packages", [("PS3 packages", ["*.pkg"])], multiple: true);
        if (files.Count == 0) return;
        var lines = new List<string>();
        foreach (var f in files)
        {
            try
            {
                var id = PkgInstaller.ContentId(f);
                if (!id.Contains("BCUS98167") && !id.Contains("BCES00701") && !id.Contains("BCES00764") && !id.Contains("BCAS20112") && !id.Contains("BCJS30040"))
                { lines.Add($"{Path.GetFileName(f)}: not a ModNation Racers package ({id})."); continue; }
                if (!await Task.Run(() => PkgInstaller.IsDlc(f)))
                { lines.Add($"{Path.GetFileName(f)}: not DLC (no licenses); a mod package goes in with Import on the Mods page."); continue; }
                PkgStatus.Text = $"Installing {id}...";
                var r = await Task.Run(() => PkgInstaller.Install(f, Paths.Hdd0, force: true));
                lines.Add($"{r.ContentId}: {(r.Files > 0 ? $"{r.Files} file(s) added" : "already installed")}.");
            }
            catch (Exception ex) { lines.Add($"{Path.GetFileName(f)}: {ex.Message}"); }
        }
        PkgStatus.Text = string.Join("\n", lines);
        await ShowDlc();
    }

    /// <summary>Puts changed or missing files of the 1.11 update back from the player's own package.</summary>
    async void Repair_Click(object? sender, RoutedEventArgs e)
    {
        if (GameRunner.IsRunning) { RepairNote.Text = "Close the game first."; return; }
        var files = await Dialogs.OpenFiles("Your ModNation Racers 1.11 update package", [("PS3 packages", ["*.pkg"])]); if (files.Count == 0) return;
        RepairButton.IsEnabled = false;
        try
        {
            var r = await GameSetup.RepairUpdate(files[0], (t, f) => Dispatcher.UIThread.Post(() => { if (!RepairButton.IsEnabled) RepairNote.Text = $"{t} {f * 100:0}%"; }), default);
            RepairButton.IsEnabled = true; RepairNote.Text = RepairText(r);
        }
        catch (Exception ex) { RepairButton.IsEnabled = true; RepairNote.Text = "Not repaired: " + ex.Message; }
    }

    static string RepairText(PkgInstaller.Repaired r)
    {
        static string Names(List<string> l) => string.Join(", ", l.Take(5).Select(n => Path.GetFileName(n))) + (l.Count > 5 ? $" and {l.Count - 5} more" : "");
        if (r.Missing.Count + r.Changed.Count == 0) return $"All {r.Checked} files are as they should be.";
        return $"Checked {r.Checked} files." + (r.Missing.Count > 0 ? $"\nMissing, put back: {Names(r.Missing)}." : "") + (r.Changed.Count > 0 ? $"\nChanged, put back: {Names(r.Changed)}. Yours are kept on the Mods page as \"{Path.GetFileName(r.Mod)}\", switched off." : "");
    }

    /// <summary>The Road Trip card: whether the player's files are here, and whether the game gets them.</summary>
    void ShowRoadTrip()
    {
        bool ready = RoadTrip.Ready, old = RoadTrip.Outdated;
        RtState.Text = ready ? "Your Road Trip files are here." : old ? "This launcher needs your Road Trip files again." : "No Road Trip files added.";
        RtRemove.IsVisible = ready || old;
    }

    /// <summary>Converts the tracks, landmarks and weapons of the player's own Road Trip game (RoadTrip.cs).</summary>
    async void RtAdd_Click(object? sender, RoutedEventArgs e)
    {
        if (GameRunner.IsRunning) { RtNote.Text = "Close the game first."; return; }
        var folder = await Dialogs.OpenFolder("Your decrypted Road Trip game"); if (string.IsNullOrEmpty(folder)) return;
        RtAdd.IsEnabled = RtRemove.IsEnabled = false; RtNote.Text = "Reading your Road Trip files...";
        try
        {
            var problems = await Task.Run(() => RoadTrip.Add(folder));
            RtNote.Text = problems.Count == 0 ? "Added. Restart the game if it is running. The tracks are at the end of the game's own list, the weapons are under Weapons in the race setup." : "Added, but some of it couldn't be converted:\n" + string.Join("\n", problems.Take(8));
        }
        catch (Exception ex) when (ex is InvalidDataException or IOException or UnauthorizedAccessException) { RtNote.Text = "Nothing was added. " + ex.Message; }
        finally { RtAdd.IsEnabled = RtRemove.IsEnabled = true; ShowRoadTrip(); }
    }

    /// <summary>Takes out what was converted; the player's own Road Trip files stay where they are.</summary>
    void RtRemove_Click(object? sender, RoutedEventArgs e)
    {
        if (GameRunner.IsRunning) { RtNote.Text = "Close the game first."; return; }
        try { RoadTrip.Remove(); RtNote.Text = "Removed. Your own Road Trip files weren't touched."; }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { RtNote.Text = ex.Message; }
        ShowRoadTrip();
    }

    /// <summary>Switches the page between busy (progress bar and Cancel shown) and idle states.</summary>
    void Busy(bool on)
    {
        if (on) cts = new CancellationTokenSource(); else { cts?.Dispose(); cts = null; }
        CheckButton.IsEnabled = !on;
        CancelButton.IsVisible = on;
        Bar.IsVisible = on;
        if (on) Bar.Value = 0;
    }
}
