using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Interactivity;
using Avalonia.Threading;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Pages;

/// <summary>Install &amp; updates page: checks GitHub releases, downloads and applies updates, and installs DLC packages.</summary>
public partial class UpdatePage : UserControl, IRefresh, IUpdatePage
{
    Updater.Plan? plan;
    CancellationTokenSource? cts;

    /// <summary>Creates the page; the public edition explains the public repository and shrinks the token fields' help.</summary>
    public UpdatePage()
    {
        InitializeComponent();
        if (Plat.Current.Os == OsKind.Windows) TokenHelp.Text = TokenHelp.Text!.Replace("this user", "this Windows user");
#if PUBLIC_EDITION
        Intro.Text = "The PC runtime's source and this launcher come from the releases of the public repository " + Updater.PublicRepo + ". After an update the game is rebuilt on this PC (Setup). The game itself comes from your own files (Setup).";
        Repo.IsReadOnly = true;
        TokenState.IsVisible = false;
        TokenHelp.Text = "The access token is only needed while the repository is private (testing): a fine-grained token with Contents: Read-only on it. Leave it empty once the repository is public.";
#endif
    }

    /// <summary>Re-reads the saved GitHub account, install folder and install state (does nothing while busy).</summary>
    public void Refresh()
    {
        if (cts != null) return;   // busy
        var a = Updater.LoadAccount();
        Repo.Text = a.Repo;
        Token.Text = "";
        TokenState.Text = a.TokenProtected.Length > 0 ? "A token is saved (leave the box empty to keep it)." : "No token saved yet.";
        Folder.Text = Paths.Root;
        FolderState.Text = Paths.Installed ? "The game is installed here." : "Nothing installed here yet.";
    }

    /// <summary>Stores the repository and (if entered) token from the form; returns the account, or null if incomplete.</summary>
    Updater.Account? SaveAccount()
    {
        var a = Updater.LoadAccount();
        a.Repo = (Repo.Text ?? "").Trim().Trim('/');
        if (a.Repo.StartsWith("https://github.com/", StringComparison.OrdinalIgnoreCase)) a.Repo = a.Repo[19..];
        var token = Token.Text ?? "";
        if (token.Length > 0) { a.Token = token.Trim(); Token.Text = ""; }
        Updater.SaveAccount(a);
        TokenState.Text = a.TokenProtected.Length > 0 ? "A token is saved (leave the box empty to keep it)." : "No token saved yet.";
        if (!a.Ready) { Status.Text = "Enter the repository (owner/name) and an access token."; return null; }
        return a;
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
        var a = SaveAccount();
        if (a == null) return;
        Busy(true); ApplyButton.IsEnabled = false; plan = null;
        try
        {
            Status.Text = "Asking GitHub for the latest release...";
            var m = await Updater.FetchManifest(a, cts!.Token);
            var root = Paths.Root;
            var p = await Task.Run(() => Updater.Compare(root, m, s => Dispatcher.UIThread.Post(() => Status.Text = s)));
            plan = p;
            Services.NotesText.Show(Notes, m.AllNotes, $"Release {m.Version}");
            if (p.UpToDate) Status.Text = "Everything is up to date.";
            else
            {
                var parts = p.Packs.Select(x => x.Name).ToList();
                if (p.LauncherUpdate) parts.Add("launcher");
                Status.Text = $"{(Paths.Installed ? "Update" : "Install")}: {p.DownloadBytes / 1e9 + p.LauncherBytes / 1e9:0.00} GB to download ({string.Join(", ", parts)}).";
                ApplyButton.IsEnabled = true;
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
        var a = SaveAccount();
        if (a == null || plan == null) return;
        if (GameRunner.IsRunning) { Status.Text = "Close the game first."; return; }
        Busy(true); ApplyButton.IsEnabled = false;
        var p = plan;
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
            FolderState.Text = Paths.Installed ? "The game is installed here." : "Nothing installed here yet.";
        }
        catch (OperationCanceledException) { Status.Text = "Cancelled (finished parts are kept; Check for updates continues)."; }
        catch (Exception ex) { Status.Text = ex.Message; }
        finally { Busy(false); }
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
