using Avalonia;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;
using MNRLauncher.Pages;

namespace MNRLauncher;

// =====================================================================================================================
// HOW PAGES PLUG INTO THE SHELL  (read this before porting a page; 5.3b-1/2/3)
//
// The window is a sidebar (eight RadioButtons: Play, Creations, Track editor, Mods, Profiles, Settings, Updates, and in the public
// edition Setup) and one page area. A sidebar entry owns ONE page Control; the page is made the first time the entry is
// shown and kept (so its state survives navigation), and is refreshed every time it is shown again.
//
//  1. A page is any Avalonia Control, normally a UserControl in MNRLauncher.Pages (Pages/PlayPage.axaml + .axaml.cs).
//     Put "x:Class="MNRLauncher.Pages.PlayPage"" in the .axaml. Pages are code-behind, no view-models (design, section 2).
//  2. Register it in BuildPages() below: replace the Placeholder(...) call of its entry, e.g.
//         [NavPlay] = () => new PlayPage(),
//     A sidebar entry with several pages uses TabsPage (Pages/TabsPage.cs): one factory per tab, each tab's page made when
//     its tab is first opened. Every tab has its own line in BuildPages so the three 5.3b tasks edit different lines:
//         ("Graphics", () => new GraphicsSettings()),
//  3. Implement IRefresh on the page if it shows the state of the disk (installed files, mods, profiles ...): Refresh() is
//     called each time the page (or its tab) is shown, after it is made. Constructor: build the UI; Refresh(): read the disk.
//  4. Optional interfaces a page can implement:
//         IUpdatePage.CheckNow()     UpdatePage: the "Update available" button calls it after switching to Updates.
//         IShotPage.PrepareForShot() a page that fills itself asynchronously (BrowsePage's listing and pictures from the
//                                    internet) waits here until it looks finished, for --shot.
//  5. What a page can reach in the shell (all static / on MainWindow.Current):
//         MainWindow.Settings           the loaded Settings, saved when the window closes (call Settings.Save() for an
//                                       immediate save, as the WPF pages did)
//         MainWindow.LauncherVersion    the release the launcher was built for
//         MainWindow.Current            the window (null in test modes): Navigate(NavPage.Updates) switches page,
//                                       MadePage(NavPage.Play) the page if it exists already
//         MainWindow.SetupChanged()     (public edition) Setup finished or changed what is installed: re-reads the pages
//                                       that implement IRefresh (except Setup itself)
//  6. Things to use instead of WPF's:   Dialogs.Message/Confirm/Ask/OpenFiles/SaveFile/OpenFolder (Services/Dialogs.cs; all
//     awaitable), Images.Load and Converters.PathToBitmap (Services/Converters.cs), KeyMap.ToVirtualKey (key binding),
//     style classes h1 h2 sub card primary nav (Styles/Launcher.axaml, the table in its header), PathIcon with the Icon.*
//     geometries (Styles/Icons.axaml), the colour brushes as DynamicResource Bg/Panel/PanelHi/Line/Text/SubText/Accent/
//     AccentHi/OnAccent/Accent2/Good/Warn, fonts DynamicResource TitleFont/BodyFont.
//  7. Test: dotnet run --project launcher/MNRLauncher.Avalonia -- --shot <folder> [theme]  draws every page (and every tab)
//     in every theme to PNG files (Services/TestModes.cs).
// =====================================================================================================================

/// <summary>A page that shows the current state of the disk each time it is shown (WPF MainWindow's IRefresh).</summary>
public interface IRefresh { void Refresh(); }

/// <summary>The Updates page: the sidebar's "Update available" button switches to it and asks it to check at once.</summary>
public interface IUpdatePage { void CheckNow(); }

/// <summary>A page whose content arrives asynchronously: --shot waits for this before taking its picture.</summary>
public interface IShotPage { Task PrepareForShot(); }

/// <summary>The sidebar entries.</summary>
public enum NavPage { Play, Creations, Editor, Hub, Replays, Mods, Profiles, Settings, Updates, Setup }

/// <summary>The launcher's main window: sidebar navigation, shared settings, and the update notice. How pages plug in:
/// see the comment above.</summary>
public partial class MainWindow : Window
{
    public static Settings Settings { get; private set; } = new();
    /// <summary>The window, once made (null in the command-line test modes).</summary>
    public static MainWindow? Current { get; private set; }

    readonly Dictionary<RadioButton, Func<Control>> pages;
    readonly Dictionary<RadioButton, Control> made = new();
    readonly bool shot;

    public MainWindow() : this(false) { }

    /// <summary>Join pressed on a player's Discord status: the game joins them once the player is online in the Modspot
    /// (JoinTarget.File, host.c npb_join_check); the game is started if it isn't running.</summary>
    async void JoinFromDiscord(JoinTarget t)
    {
        var s = Settings;
        if (string.Equals(t.Npid, s.RpcnUser.Trim(), StringComparison.OrdinalIgnoreCase)) return;
        if (!s.OnlineEnabled || s.RpcnUser.Trim().Length == 0)
        {
            Activate();
            await Dialogs.Message($"To join {t.Npid}, turn on online play and sign in with your RPCN account in Settings > Online.", "Join from Discord");
            return;
        }
        try { File.WriteAllText(JoinTarget.File, t.FileLine); }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Join from Discord", DialogIcon.Error); return; }
        if (GameRunner.IsRunning) return;   // the game joins them once the player is in the Modspot
        Activate();
        Navigate(NavPage.Play);
        if (AnyPage(NavPage.Play) is PlayPage p) p.PlayToJoin(t.Npid);
    }

    /// <param name="shotMode">--shot: no update check (no network), nothing else differs.</param>
    public MainWindow(bool shotMode)
    {
        InitializeComponent();
        Current = this; shot = shotMode;
        // first-run work (WPF MainWindow constructor)
        Paths.EnsureFolders();
        Settings = GraphicsAuto.LoadSettings();   // (a first run starts with the preset for this PC's graphics chip)
        Accounts.Migrate(Settings);   // the sign-in from before accounts existed becomes the first account
        try { CreationLibrary.ForgetCleared(); } catch (Exception) { }   // racing downloads cleared last time (kept for Undo)
        try { CreationInstaller.FixSmallThumbnails(); } catch (Exception) { }   // 64x64 menu pictures from earlier versions
        try { CreationInstaller.FixCutNames(); } catch (Exception) { }   // names cut to 24 characters by earlier versions
        if (Settings.CompositeCacheReset < 1)
        {   // once: the game's cache of composited racer and kart textures (USRDIR/DATA/COMPOSITES/LOCAL_2) held entries
            // saved incomplete by earlier builds (kart paint as a grid, odd reflections); the game rebuilds what is missing
            try
            {
                var dir = Path.Combine(Paths.InstalledUsrdir, "DATA", "COMPOSITES", "LOCAL_2", "COMPRESSED");
                if (Directory.Exists(dir)) foreach (var f in Directory.GetFiles(dir)) File.Delete(f);
                Settings.CompositeCacheReset = 1; Settings.Save();
            }
            catch (Exception) { }
        }
        Version.Text = $"Launcher {LauncherVersion}\n{Paths.Root}";

        pages = BuildPages();
        bool quiet = shotMode || Environment.GetEnvironmentVariable("MNR_LAUNCHER_OFFSCREEN") == "1";   // (tests)
        if (!quiet)
            try
            {   // the Discord status, and Join pressed on someone's status (also when Discord started the launcher for it)
                if (DiscordPresence.Start(() => Settings, register: true) is { } dp) dp.JoinRequested += t => Dispatcher.UIThread.Post(() => JoinFromDiscord(t));
            }
            catch (Exception) { }
#if PUBLIC_EDITION
        pages[NavSetup] = () => new SetupPage();   // the player's own game files, and the build made on this PC (5.3b-1)
        NavSetup.IsVisible = true;
#endif
        Updater.CleanUpOldLauncher();
        foreach (var rb in pages.Keys) rb.IsCheckedChanged += Nav_Checked;
#if PUBLIC_EDITION
        if (GameSetup.Complete) NavPlay.IsChecked = true; else NavSetup.IsChecked = true;   // something missing: start at Setup
#else
        if (Paths.Installed) NavPlay.IsChecked = true; else NavUpdate.IsChecked = true;   // nothing installed yet: start at the installer
#endif
        Closing += async (_, e) =>
        {
            if (!closeAnyway && !e.IsProgrammatic && e.CloseReason != WindowCloseReason.OSShutdown && (OpenEditor ?? Editors.FirstOrDefault(p => p.InBrowser) ?? Editors.FirstOrDefault()) is { } ed)
            {
                e.Cancel = true;
                if (closing) return;
                closing = true;
                try
                {
                    closeAnyway = (Editors.FirstOrDefault(p => p.InBrowser) is not { } there || await Dialogs.Confirm($"The {there.Title.ToLowerInvariant().Replace("modspot", "ModSpot")} is still open in the browser, and it can't save anything once the launcher is closed.\n\nClose the launcher anyway?", there.Title, DialogIcon.Warning))
                        && !leavingEditor && await LeaveEditor(ed);
                }
                finally { closing = false; }
                if (closeAnyway) Close();
                return;
            }
            try { Settings.Save(); } catch (Exception) { }
        };
        if (!quiet) Opened += async (_, _) =>
        {
#if PUBLIC_EDITION
            await RebuildIfOutdated();
#endif
            await CheckForUpdatesQuietly();
        };
    }

    bool closeAnyway, closing;
    string? openTrack;
    /// <summary>Shows the track editor with one of the player's tracks.</summary>
    /// <param name="track">"mine-5001" or "downloaded-10000005".</param>
    public void OpenTrackEditor(string track) { openTrack = track; NavEditor.IsChecked = true; openTrack = null; }

    /// <summary>Shows Creations &gt; Browse online with a search for a creation.</summary>
    public void FindOnline(string name)
    {
        Navigate(NavPage.Creations);
        if (AnyPage(NavPage.Creations) is TabsPage t) { t.Select(0); (t.Current as BrowsePage)?.Find(name); }
    }

    /// <summary>The track editor and the ModSpot editor, those of them that were opened.</summary>
    IEnumerable<EditorPage> Editors => new[] { NavPage.Editor, NavPage.Hub }.Select(MadePage).OfType<EditorPage>();
    /// <summary>The one of the two that is on the screen, or null.</summary>
    public EditorPage? OpenEditor => EditorPlace.IsVisible ? EditorPlace.Content as EditorPage : null;
    RadioButton NavOf(EditorPage ed) => ed.Hub ? NavHub : NavEditor;

    /// <summary>Another page is wanted, or the window is about to close: the editor asks about changes that aren't saved.
    /// False when the player stays.</summary>
    async Task<bool> LeaveEditor(EditorPage ed)
    {
        TrackEditor.Left left;
        try { left = await ed.Leave(() => { asking = true; Activate(); NavOf(ed).IsChecked = true; }); } finally { asking = false; }
        if (left.Ok) return !left.Stay;
        NavOf(ed).IsChecked = true;
        if (!await Dialogs.Confirm($"The editor doesn't answer, so changes that aren't saved may be lost.\n{left.Error}\n\nLeave it anyway?", ed.Title, DialogIcon.Warning)) return false;
        ed.Unload(); return true;
    }
    bool leavingEditor, asking;
    RadioButton? wanted;

    void SlimSidebar(bool on)
    {
        Side.Classes.Set("slim", on);
        Brand.IsVisible = Version.IsVisible = !on; NavPlay.Margin = new Thickness(8, on ? 12 : 1, 8, 1);
        UpdateNotice.IsVisible = update && !on;
        foreach (var rb in pages.Keys) ToolTip.SetTip(rb, on ? rb.Content : null);
    }
    bool update;

    bool full; WindowState before;
    /// <summary>The track editor or a replay fills the whole screen, without the sidebar and the title bar. Any other page ends it.</summary>
    /// <param name="on">null: the other way round.</param>
    public void SetFull(bool? on)
    {
        var editor = OpenEditor; var replays = Page.Content as ReplaysPage;
        bool to = (on ?? !full) && (editor?.Shown == true || replays?.Shown == true);
        if (to == full) return;
        full = to; Side.IsVisible = !to;
        if (to) { before = WindowState; WindowState = WindowState.FullScreen; } else if (WindowState == WindowState.FullScreen) WindowState = before;
        if (editor?.Shown == true) editor.FocusView(); else if (replays?.Shown == true) replays.FocusView();
    }
    /// <summary>The system ended the full screen (macOS has a button of its own for it): the sidebar comes back.</summary>
    protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
    {
        base.OnPropertyChanged(change);
        if (change.Property == WindowStateProperty && full && WindowState != WindowState.FullScreen) { full = false; Side.IsVisible = true; }
    }

#if PUBLIC_EDITION
    /// <summary>At start: an update brought new game source but the game wasn't rebuilt from it; offer the rebuild (Setup page).</summary>
    async Task RebuildIfOutdated()
    {
        if (!await Task.Run(GameSetup.BuildOutdated)) return;
        if (!await Dialogs.Confirm("An update brought new game code, but the game wasn't rebuilt from it, so it's still the old version.\n\nRebuild it now? It takes a few minutes.", "Rebuild the game")) return;
        NavSetup.IsChecked = true;
        if (made.GetValueOrDefault(NavSetup) is SetupPage sp) sp.StartRebuild();
    }
#endif

    /// <summary>The page factories of the sidebar entries (see the comment at the top of this file). The '// ----' rows keep each
    /// task's lines apart, so merging the three page ports doesn't conflict.</summary>
    Dictionary<RadioButton, Func<Control>> BuildPages() => new()
    {
        // ---- 5.3b-1
        [NavPlay] = () => new PlayPage(),
        // ---- 5.3b-3
        [NavCreations] = () =>
        {
            TabsPage? t = null;
            void Count(int mine, int racing) { t!.SetCount(1, mine); t.SetCount(2, racing); }
            return t = new TabsPage(
                ("Browse online", () => new BrowsePage()),
                ("My creations", () => new CreationsPage(Count)),
                ("From racing online", () => new RacingPage(Count)));
        },
        [NavEditor] = () =>
        {
            var p = new EditorPage(shot);
            p.Editing += on => SlimSidebar(on && NavEditor.IsChecked == true);
            return p;
        },
        [NavHub] = () =>
        {
            var p = new EditorPage(shot, hub: true);
            p.Editing += on => SlimSidebar(on && NavHub.IsChecked == true);
            return p;
        },
        [NavReplays] = () =>
        {
            var p = new ReplaysPage(shot);
            p.Watching += on => SlimSidebar(on && NavReplays.IsChecked == true);
            return p;
        },
        // ---- 5.3b-3
        [NavMods] = () => new ModsPage(),
        // ---- 5.3b-3
        [NavProfiles] = () => new TabsPage(
            ("Accounts", () => new AccountsPage()),
            ("Save profiles", () => new SavesPage()),
            ("Achievements", () => new AchievementsPage())),
        // ---- 5.3b-2
        [NavSettings] = () => new TabsPage(
            ("Game", () => new GameSettings()),   // new GameSettings()
            ("Graphics", () => new GraphicsSettings()),   // new GraphicsSettings()
            ("Audio and voice", () => new AudioSettings()),   // new AudioSettings()
            ("Controls", () => new ControlsPage()),   // new ControlsPage()
            ("Online", () => new OnlineSettings()),   // new OnlineSettings()
            ("Appearance", () => new AppearanceSettings()),   // new AppearanceSettings()
            ("Advanced", () => new AdvancedSettings())),   // new AdvancedSettings()
        // ---- 5.3b-1
        [NavUpdate] = () => new UpdatePage(),
    };

    /// <summary>The page shown until its work item ports it: a title and a sample of the launcher's styles, so --shot shows
    /// that themes, cards, buttons and lists work.</summary>
    static Control Placeholder(string name, string item)
    {
        var card = new Border { Classes = { "card" } };
        var inner = new StackPanel { Spacing = 6 };
        inner.Children.Add(new TextBlock { Text = "Style check", Classes = { "h2" }, Margin = new Thickness(0, 0, 0, 6) });
        inner.Children.Add(new CheckBox { Content = "A check box", IsChecked = true });
        inner.Children.Add(new StackPanel { Orientation = Orientation.Horizontal, Children = { new RadioButton { Content = "One", IsChecked = true, GroupName = name }, new RadioButton { Content = "Two", GroupName = name } } });
        inner.Children.Add(new StackPanel { Orientation = Orientation.Horizontal, Children = { new Button { Content = "Primary", Classes = { "primary" } }, new Button { Content = "Normal" }, new Button { Content = "Primary, disabled", Classes = { "primary" }, IsEnabled = false } } });
        inner.Children.Add(new ToggleSwitch { Content = "A toggle switch", IsChecked = true });
        inner.Children.Add(new ListBox { ItemsSource = new[] { "A list row (card)", "A selected row" }, SelectedIndex = 1, Height = 110 });
        card.Child = inner;
        return new StackPanel
        {
            Margin = new Thickness(24, 14), MaxWidth = 700, HorizontalAlignment = HorizontalAlignment.Left,
            Children =
            {
                new TextBlock { Text = name, Classes = { "h1" } },
                new TextBlock { Text = $"Not ported yet (work item {item}).", Classes = { "sub" }, Margin = new Thickness(0, 0, 0, 14) },
                card,
            },
        };
    }

    RadioButton Button_(NavPage p) => p switch
    {
        NavPage.Play => NavPlay, NavPage.Creations => NavCreations, NavPage.Editor => NavEditor, NavPage.Hub => NavHub, NavPage.Replays => NavReplays, NavPage.Mods => NavMods, NavPage.Profiles => NavProfiles,
        NavPage.Settings => NavSettings, NavPage.Updates => NavUpdate, _ => NavSetup,
    };

    /// <summary>Switches to a sidebar entry (making its page when needed; Setup exists in the public edition only).</summary>
    public void Navigate(NavPage page) => Button_(page).IsChecked = true;

    /// <summary>The entry's page if it has been made already (a TabsPage for the entries with tabs), else null.</summary>
    public Control? MadePage(NavPage page) => made.GetValueOrDefault(Button_(page));

    /// <summary>The entry's page, made now if need be (it may not be on the screen yet: the track editor can be asking about changes).</summary>
    public Control AnyPage(NavPage page)
    {
        var rb = Button_(page);
        if (made.TryGetValue(rb, out var p)) return p;
        made[rb] = p = pages[rb]();
        if (p is IRefresh r) r.Refresh();
        return p;
    }

    /// <summary>(public edition) Setup finished or changed what is installed: the pages that show it re-read the disk.</summary>
    public static void SetupChanged()
    {
        if (Current == null) return;
        foreach (var (rb, p) in Current.made)
            if (rb != Current.NavSetup && p is IRefresh r) r.Refresh();
    }

    /// <summary>The release the launcher was built for (set by publish_release.py), else the assembly version.</summary>
    public static string LauncherVersion
    {
        get
        {
            var asm = typeof(MainWindow).Assembly;
            var info = (Attribute.GetCustomAttribute(asm, typeof(System.Reflection.AssemblyInformationalVersionAttribute)) as System.Reflection.AssemblyInformationalVersionAttribute)?.InformationalVersion;
            if (!string.IsNullOrEmpty(info)) { var plus = info.IndexOf('+'); return plus > 0 ? info[..plus] : info; }
            return asm.GetName().Version?.ToString() ?? "?";
        }
    }

    /// <summary>Whether the check at start found something newer (the "Update available" button).</summary>
    public bool UpdateReady => update;
    /// <summary>Whether GitHub told the newest release since the launcher started (Settings.LatestRelease may be old otherwise).</summary>
    public static bool ReleaseKnown { get; set; }
    /// <summary>The update was installed: the button goes.</summary>
    public void UpdateDone() { update = false; UpdateNotice.IsVisible = false; }

    /// <summary>At start: ask GitHub whether the game or the launcher has a newer release; if so, a button in the sidebar
    /// leads to Updates. Silent when there is no repository/token or no connection.</summary>
    async Task CheckForUpdatesQuietly()
    {
        var a = Updater.LoadAccount();
        if (!a.Ready || !Paths.Installed) return;
        try
        {
            var m = await Updater.FetchManifest(a);
            var root = Paths.Root;
            Settings.LatestRelease = m.Version; Settings.LatestNotes = m.AllNotes; Settings.Save(); ReleaseKnown = true;
            if (NavPlay.IsChecked == true && made.TryGetValue(NavPlay, out var pp) && pp is IRefresh play) play.Refresh();
            // a newer release than the one installed (files the game changes while playing don't count); without a record
            // of the installed release yet (older launchers), one full check of the files decides and records it
            var installed = Updater.InstalledRelease(root);
            bool game, launcher = await Task.Run(() => Updater.LauncherOutdated(m));
            if (installed != null) game = installed != m.Version;
            else game = (await Task.Run(() => Updater.Compare(root, m))).Packs.Count > 0;
            if (!game && !launcher) { if (made.TryGetValue(NavUpdate, out var page) && page is IRefresh now) now.Refresh(); return; }
            var what = game && launcher ? "game and launcher" : launcher ? "launcher" : "game";
            UpdateNotice.Content = "Update available";
            ToolTip.SetTip(UpdateNotice, $"New {what}: release {m.Version}" + (m.Notes.Length > 0 ? "\n" + m.Notes : ""));
            update = true; UpdateNotice.IsVisible = !Side.Classes.Contains("slim");
            if (made.TryGetValue(NavUpdate, out var up) && up is IRefresh u) u.Refresh();
        }
        catch (Exception) { /* offline or GitHub unreachable: the Updates page can still check by hand */ }
    }

    /// <summary>Handles update notice clicks: navigates to the updates page and triggers an immediate check.</summary>
    void UpdateNotice_Click(object? sender, RoutedEventArgs e)
    {
        NavUpdate.IsChecked = true;
        if (made.TryGetValue(NavUpdate, out var p) && p is IUpdatePage up) up.CheckNow();
    }

    /// <summary>Handles navigation radio button changes: lazily creates page instances, refreshes them, and displays the selected page.</summary>
    async void Nav_Checked(object? sender, RoutedEventArgs e)
    {
        if (sender is not RadioButton { IsChecked: true } rb) return;
        if (OpenEditor is { } open)
        {   // the track editor goes only once it says so; until then it stays on the screen
            if (rb == NavOf(open)) return;
            if (asking || closing) { Dispatcher.UIThread.Post(() => { if (EditorPlace.IsVisible) NavOf(open).IsChecked = true; }); return; }   // (the question on the screen comes first)
            wanted = rb;
            if (leavingEditor) return;
            leavingEditor = true;
            bool go; try { go = await LeaveEditor(open); } finally { leavingEditor = false; }
            if (!go) { NavOf(open).IsChecked = true; return; }
            EditorPlace.IsVisible = false; SlimSidebar(false);
            if (wanted.IsChecked == true) Show(wanted); else wanted.IsChecked = true;
            return;
        }
        Show(rb);
    }

    void Show(RadioButton rb)
    {
        if (!made.TryGetValue(rb, out var page)) made[rb] = page = pages[rb]();
        if (page is EditorPage ed)
        {
            EditorPlace.Content = ed; EditorPlace.IsVisible = true; Page.Content = null;
            _ = ed.Enter(openTrack);
            return;
        }
        if (page is IRefresh r) r.Refresh();   // pages show the current state of the disk each time
        Page.Content = page;
    }

    // ------------------------------------------------------------------------------------------------------ --shot

    /// <summary>(tests, --shot) each sidebar page, and each tab of the tabbed ones, drawn to a PNG: in every theme (each in a
    /// sub-folder of folder), or in the one theme given (straight into folder). Returns the number of pictures.</summary>
    public async Task<int> SaveShots(ShotOptions opt)
    {
        var themes = opt.Theme != null ? new[] { Themes.Get(opt.Theme) } : Themes.All;
        int total = 0;
        foreach (var t in themes)
        {
            var folder = opt.Theme != null ? opt.Folder : Path.Combine(opt.Folder, Safe(t.Name));
            Directory.CreateDirectory(folder);
            ThemeApplier.Apply(t.Name);
            await Settle();
            int n = 0;
            async Task Shot(string name)
            {
                await Settle();
                var size = new PixelSize(Math.Max(1, (int)Math.Round(Bounds.Width)), Math.Max(1, (int)Math.Round(Bounds.Height)));
                using var bmp = new RenderTargetBitmap(size, new Vector(96, 96));
                bmp.Render(this);
                bmp.Save(Path.Combine(folder, $"{n++:00}_{Safe(name)}.png"), new PngBitmapEncoderOptions());
                total++;
            }
            foreach (var rb in pages.Keys)
            {
                rb.IsChecked = true;
                var label = rb.Content?.ToString() ?? "page";
                if (made[rb] is TabsPage tp)
                    for (int i = 0; i < tp.Count; i++)
                    {
                        tp.Select(i);
                        if (tp.Current is IShotPage sp) await sp.PrepareForShot();
                        await Shot($"{label}_{tp.TabName(i)}");
                    }
                else
                {
                    if (made[rb] is IShotPage sp) await sp.PrepareForShot();
                    await Shot(label);
                }
            }
            // the message, question and input windows, the same way
            var dialogs = new (string name, Func<Task> show)[]
            {
                ("Message", () => Dialogs.Message("The launcher could not read the settings file, so the defaults are used.", "Settings", DialogIcon.Warning)),
                ("Confirm", () => Dialogs.Confirm("Use this profile now?", "Saves", DialogIcon.Question)),
                ("Delete", () => Dialogs.ConfirmDanger("Delete “Duck Mod” for good? This can't be undone.", "Mods", "Delete for good")),
                ("Ask", () => Dialogs.Ask("New profile", "Name of the new profile:", "My profile")),
            };
            foreach (var (name, show) in dialogs)
            {
                var shot = new TaskCompletionSource<Window>();
                AvaloniaDialogs.Opened = w => shot.TrySetResult(w);
                var task = show();
                var dlg = await shot.Task;
                await Settle();
                using (var bmp = new RenderTargetBitmap(new PixelSize(Math.Max(1, (int)dlg.Bounds.Width), Math.Max(1, (int)dlg.Bounds.Height)), new Vector(96, 96)))
                {
                    bmp.Render(dlg);
                    bmp.Save(Path.Combine(folder, $"{n++:00}_dialog_{name}.png"), new PngBitmapEncoderOptions());
                    total++;
                }
                dlg.Close();
                await task;
            }
            AvaloniaDialogs.Opened = null;
        }
        return total;
    }

    static string Safe(string s) => string.Concat(s.Select(c => char.IsLetterOrDigit(c) || c is '-' or '_' ? c : '_'));

    /// <summary>Lets layout, styling and the theme's resource changes finish before a picture is taken.</summary>
    async Task Settle()
    {
        for (int i = 0; i < 3; i++)
        {
            await Dispatcher.UIThread.InvokeAsync(() => { }, DispatcherPriority.Background);
            await Task.Delay(60);
        }
        UpdateLayout();
    }
}
