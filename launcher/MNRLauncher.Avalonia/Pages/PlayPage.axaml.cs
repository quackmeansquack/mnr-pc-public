using Avalonia;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Threading;
using MNRLauncher.Core;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Pages;

/// <summary>Play page: shows the session summary, news, crash notice and game state, and starts the game.</summary>
public partial class PlayPage : UserControl, IRefresh
{
    /// <summary>The servers the picker offers: the Settings > Online tab's list (any other address in the settings is added to
    /// the picker as it is).</summary>
    static (string name, string address)[] Servers => OnlineSettings.Servers;

    readonly DispatcherTimer timer = new() { Interval = TimeSpan.FromSeconds(1) };

    /// <summary>Creates the Play page: the game's art as background, and a one-second timer (running while the page is shown)
    /// that keeps the PLAY button in step with the game.</summary>
    public PlayPage()
    {
        InitializeComponent();
        var bmp = Images.Load(Path.Combine(Paths.GameData, "PIC1.PNG"));
        if (bmp != null) Art.Background = new ImageBrush(bmp) { Stretch = Stretch.UniformToFill, AlignmentX = AlignmentX.Right };
        timer.Tick += (_, _) => UpdateRunning();
        onlineTimer.Tick += (_, _) => { _ = UpdateOnline(); _ = UpdatePower(); };
        AttachedToVisualTree += (_, _) => { timer.Start(); onlineTimer.Start(); _ = UpdateOnline(); };
        DetachedFromVisualTree += (_, _) => { timer.Stop(); onlineTimer.Stop(); };
    }

    readonly DispatcherTimer onlineTimer = new() { Interval = TimeSpan.FromSeconds(30) };
    bool fetchingOnline;
    /// <summary>Who's online on the server (the website's /api/online), every 30 s while the page shows; hidden when the
    /// server has no list or can't be reached.</summary>
    async Task UpdateOnline()
    {
        if (fetchingOnline) return;
        fetchingOnline = true;
        try
        {
            var list = await OnlinePlayers.Fetch(MainWindow.Settings);
            OnlineCard.IsVisible = list != null;
            if (list != null) OnlineText.Text = OnlinePlayers.Describe(list);
        }
        finally { fetchingOnline = false; }
    }

    bool readingPower;
    /// <summary>The note that the PC is on battery or saving power, checked with the page and every 30 s; never again once dismissed.</summary>
    async Task UpdatePower()
    {
        if (readingPower) return;
        if (MainWindow.Settings.PowerNoteDismissed) { PowerCard.IsVisible = false; return; }
        readingPower = true;
        try
        {
            var note = await Task.Run(() => { try { return Plat.Current.Power().Note(Plat.Current.Os); } catch (Exception) { return null; } });
            PowerCard.IsVisible = note != null && !MainWindow.Settings.PowerNoteDismissed;
            if (note is { } n) { PowerTitle.Text = n.title; PowerText.Text = n.text; }
        }
        finally { readingPower = false; }
    }

    /// <summary>Hides the battery / power-saving note for good.</summary>
    void PowerDismiss_Click(object? sender, RoutedEventArgs e)
    {
        MainWindow.Settings.PowerNoteDismissed = true; MainWindow.Settings.Save();
        PowerCard.IsVisible = false;
    }

    /// <summary>Updates the Play page UI: shows current settings, active accounts/profiles, server status,
    /// crash notifications, release notes, and game running state.</summary>
    public void Refresh()
    {
        var s = MainWindow.Settings;
        var enabled = ModManager.Scan(s).Where(m => m.Enabled).ToList();
        var mods = ModManager.ForPlay(s, enabled); var left = ModManager.LeftOut(s, enabled);
        LeftOut.IsVisible = left.Count > 0;
        LeftOut.Text = left.Count == 0 ? "" : $"Left out while Play online is on: {string.Join(", ", left.Take(4).Select(m => m.DisplayName))}{(left.Count > 4 ? $" and {left.Count - 4} more" : "")} ({(left.Count == 1 ? "it changes" : "they change")} gameplay).";
        var bits = new List<string> { "Version 1.11", s.FpsCap == 30 ? "30 fps (as on the console)" : s.FpsCap <= 0 ? "unlocked fps (experimental)" : $"{s.FpsCap} fps cap (experimental)" };
        bits.Add(mods.Count == 0 ? "no mods" : mods.Count == 1 ? "1 mod: " + mods[0].DisplayName : $"{mods.Count} mods");
        var prof = Profiles.Active(s);
        bits.Add(prof.IsDefault ? "default saves" : "save profile: " + prof.Name);
        if (s.Mute) bits.Add("muted");
        if (s.Resolution > 720) bits.Add($"{s.Resolution}p");
        Status.Text = string.Join("   ·   ", bits);
        loadingAccounts = true;
        try
        {
            var accounts = Accounts.List(s);
            AccountPick.ItemsSource = accounts;
            AccountPick.SelectedItem = accounts.FirstOrDefault(a => a.Active);
            AccountRow.IsVisible = accounts.Count > 0;
            var profiles = Profiles.List(s);
            ProfilePick.ItemsSource = profiles;
            ProfilePick.SelectedItem = profiles.FirstOrDefault(p => p.Active);
            var names = Servers.Select(x => x.name).ToList();
            int si = Array.FindIndex(Servers, x => x.address == s.ServerAddress.Trim());
            if (si < 0) { names.Add(s.ServerAddress.Trim()); si = names.Count - 1; }
            ServerPick.ItemsSource = names;
            ServerPick.SelectedIndex = si;
        }
        finally { loadingAccounts = false; }

        var crash = BugReport.LastCrash();
        CrashCard.IsVisible = crash != null && crash.Value.file != s.CrashSeen;
        if (crash != null) CrashText.Text = $"The session of {crash.Value.when:d MMM, HH:mm} ended in a crash. A bug report gathers its log and settings (no passwords) in a zip to send.";
        var installed = Updater.InstalledRelease(Paths.Root);
        NewsCard.IsVisible = s.LatestNotes.Length > 0;
        NewsTitle.Text = installed != null && installed != s.LatestRelease ? $"New: release {s.LatestRelease}" : $"What's new in {s.LatestRelease}";
        Services.NotesText.Show(NewsText, s.LatestNotes);
        var problem = GameRunner.Problem();
        Problem.Text = problem ?? "";
        Problem.IsVisible = problem != null;
        UpdateRunning();
        _ = UpdatePower();
    }

    bool loadingAccounts;
    /// <summary>Switches to the selected account, showing a warning if the game is running.</summary>
    async void AccountPick_Changed(object? sender, SelectionChangedEventArgs e)
    {
        if (loadingAccounts || AccountPick.SelectedItem is not Account a || a.Active) return;
        if (GameRunner.IsRunning)
        {
            Refresh();
            await Dialogs.Message("Close the game first: it is signed in with the current account.", "Accounts", DialogIcon.Information);
            return;
        }
        Accounts.Use(a, MainWindow.Settings); MainWindow.Settings.Save();
        Refresh();
    }

    /// <summary>Switches to the selected save profile, showing a warning if the game is running.</summary>
    async void ProfilePick_Changed(object? sender, SelectionChangedEventArgs e)
    {
        if (loadingAccounts || ProfilePick.SelectedItem is not Profile p || p.Active) return;
        if (GameRunner.IsRunning) { Refresh(); await Dialogs.Message("Close the game first: it is using the current saves.", "Saves"); return; }
        SaveBackup.Active(MainWindow.Settings, "before-switch");
        MainWindow.Settings.ActiveProfile = p.IsDefault ? "" : p.Name; MainWindow.Settings.Save();
        Refresh();
    }

    /// <summary>Switches the online server address based on the selected server in the dropdown.</summary>
    void ServerPick_Changed(object? sender, SelectionChangedEventArgs e)
    {
        if (loadingAccounts || ServerPick.SelectedIndex < 0 || ServerPick.SelectedIndex >= Servers.Length) return;
        MainWindow.Settings.ServerAddress = Servers[ServerPick.SelectedIndex].address; MainWindow.Settings.Save();
        _ = UpdateOnline();
    }

    /// <summary>Creates a bug report zip and shows it in the file manager.</summary>
    async void Report_Click(object? sender, RoutedEventArgs e)
    {
        try
        {
            var zip = BugReport.Make();
            try { Plat.Current.RevealFile(zip); } catch (Exception) { }
            await Dialogs.Message($"The bug report is ready to send:\n{zip}\n\nWhen you send it, say what you were doing and what went wrong.", "Bug report", DialogIcon.Information);
        }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Couldn't make the bug report", DialogIcon.Error); }
    }

    /// <summary>Dismisses the crash notification by recording the crash file name.</summary>
    void Dismiss_Click(object? sender, RoutedEventArgs e)
    {
        var c = BugReport.LastCrash();
        if (c != null) { MainWindow.Settings.CrashSeen = c.Value.file; MainWindow.Settings.Save(); }
        CrashCard.IsVisible = false;
    }

    /// <summary>Updates the Play button text and enabled state based on whether the game is running.</summary>
    void UpdateRunning()
    {
        bool running = GameRunner.IsRunning;
        PlayButton.Content = running ? "RUNNING" : "PLAY";
        PlayButton.IsEnabled = !running && GameRunner.Problem() == null;
    }

    /// <summary>Starts the game: synchronizes published creations with the server, checks for mod conflicts,
    /// hooks the early-exit callback, and launches the game. Shows a dialog if the game crashes right after starting.</summary>
    async void Play_Click(object? sender, RoutedEventArgs e)
    {
        var s = MainWindow.Settings;
        PlayButton.IsEnabled = false; PlayButton.Content = "…";
        try
        {   // the published creations on disk made to match the server the game is about to check them with
            var notes = await CreationSync.Prepare(s, t => Dispatcher.UIThread.Post(() => Status.Text = t));
            if (notes.Count > 0) await Dialogs.Message(string.Join("\n\n", notes.Take(12)) + (notes.Count > 12 ? $"\n\n…and {notes.Count - 12} more." : ""), "Your creations on this server");
        }
        catch (Exception ex) { Status.Text = "Couldn't check your creations with the server: " + ex.Message; }
        finally { UpdateRunning(); }
        string? hub = null;
        if (s.OnlineEnabled)
        {   // the ModSpot everyone is in online, if the server has a new one
            PlayButton.IsEnabled = false; PlayButton.Content = "…";
            try { hub = await ModSpotServer.Update(s, t => Dispatcher.UIThread.Post(() => Status.Text = t)); } finally { UpdateRunning(); }
        }
        var mods = ModManager.Scan(s).Where(m => m.Enabled).OrderBy(m => s.EnabledMods.IndexOf(m.Id)).ToList();
        var conflicts = ModManager.Conflicts(ModManager.ForPlay(s, mods));
        if (conflicts.Count > 0 && !await Dialogs.Confirm($"{conflicts.Count} file(s) are replaced by more than one mod; the first in load order wins:\n\n" +
                string.Join("\n", conflicts.Take(8)) + (conflicts.Count > 8 ? "\n..." : "") + "\n\nPlay anyway?", "Mod conflicts", DialogIcon.Warning)) return;
        HookEarlyExit();
        if (ModSpotHub.ToMake(s))
        {   // once: the ModSpot is made from the player's own game files
            PlayButton.IsEnabled = false; Status.Text = "Making the ModSpot from your game files…";
            try { hub = await Task.Run(() => ModSpotHub.Ensure(s)) ?? hub; } finally { PlayButton.IsEnabled = true; Status.Text = ""; }
        }
        try { s.Save(); GameRunner.Start(s, mods); UpdateRunning(); if (hub != null) Status.Text = hub; }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Couldn't start the game", DialogIcon.Error); }
    }

    /// <summary>Starts the game to join a player from Discord (MainWindow.JoinFromDiscord wrote whom).</summary>
    public void PlayToJoin(string npid)
    {
        if (GameRunner.IsRunning || !PlayButton.IsEnabled) return;
        Play_Click(null, new RoutedEventArgs());
        Status.Text = $"Joining {npid} from Discord: the game joins them once you're online in the Modspot.";
    }

    /// <summary>Starts the game for the track editor's Test Drive.</summary>
    public void PlayFromEditor()
    {
        if (!GameRunner.IsRunning && PlayButton.IsEnabled) Play_Click(null, new RoutedEventArgs());
    }

    static bool earlyHooked;
    /// <summary>Registers the early-exit callback once. Shows a dialog if the game crashes right after starting.</summary>
    void HookEarlyExit()
    {
        if (earlyHooked) return;
        earlyHooked = true;
        GameRunner.EarlyExit += msg => Dispatcher.UIThread.Post(async () =>
        {
            UpdateRunning();
            await Dialogs.Message(msg, "The game stopped right after starting", DialogIcon.Error);
        });
    }

    /// <summary>Opens the logs folder in the file manager.</summary>
    void Logs_Click(object? sender, RoutedEventArgs e) { Directory.CreateDirectory(Paths.LogsDir); Plat.Current.OpenFolder(Paths.LogsDir); }
    /// <summary>Opens the photos folder (Photo Mode's photos, F12 pictures) in the file manager.</summary>
    void Photos_Click(object? sender, RoutedEventArgs e) { Directory.CreateDirectory(Paths.PhotosDir); Plat.Current.OpenFolder(Paths.PhotosDir); }
    /// <summary>Opens the install root folder in the file manager.</summary>
    void Folder_Click(object? sender, RoutedEventArgs e) => Plat.Current.OpenFolder(Paths.Root);
}
