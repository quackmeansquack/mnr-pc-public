using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Pages;

/// <summary>A settings tab: a heading and rows of cards (title and description on the left, the control on the right),
/// as WPF UI lays out settings. Every change is saved at once; Refresh re-reads the values. (Port of the WPF
/// SettingsSection: StaticResource styles became style classes, brushes are bound to the theme's resources so a new
/// theme recolours the cards at once.)</summary>
public abstract class SettingsSection : UserControl, IRefresh
{
    protected readonly StackPanel Body = new() { Margin = new Thickness(8, 12, 24, 24), MaxWidth = 860, HorizontalAlignment = HorizontalAlignment.Left };
    protected static Settings S => MainWindow.Settings;
    protected bool Loading;

    /// <summary>Creates the scrolling settings body.</summary>
    protected SettingsSection()
    {
        Content = new ScrollViewer { VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, Content = Body };
    }

    /// <summary>Rebuilds the tab's cards from the current settings.</summary>
    public void Refresh() { Loading = true; Body.Children.Clear(); Build(); Loading = false; }
    /// <summary>Adds the tab's cards (implemented by each section).</summary>
    protected abstract void Build();
    /// <summary>Saves the settings unless the page is still being built.</summary>
    protected void Save() { if (!Loading) S.Save(); }

    /// <summary>Binds a brush property to the theme's colour resource (Good, Warn, SubText, Accent ...), so it follows theme changes.</summary>
    protected static void Brush(Control c, AvaloniaProperty p, string key) => c.Bind(p, c.GetResourceObservable(key));

    /// <summary>A secondary-style text block.</summary>
    protected static TextBlock Sub(string text) => new() { Text = text, Classes = { "sub" } };
    /// <summary>Adds an upper-case section heading.</summary>
    protected void Heading(string text) => Body.Children.Add(new TextBlock { Text = text.ToUpperInvariant(), Classes = { "h2" } });
    /// <summary>Adds an explanatory note under the previous card.</summary>
    protected void Note(string text) { var n = Sub(text); n.Margin = new Thickness(2, 0, 0, 10); Body.Children.Add(n); }

    /// <summary>Adds a card with a title, optional description, a control and optional content below it.</summary>
    protected Border Card(string title, string? description, Control? control, Control? below = null)
    {
        var g = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
        var left = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 16, 0) };
        left.Children.Add(new TextBlock { Text = title, FontSize = 14, TextWrapping = TextWrapping.Wrap });
        if (!string.IsNullOrEmpty(description)) { var d = Sub(description); d.Margin = new Thickness(0, 2, 0, 0); left.Children.Add(d); }
        g.Children.Add(left);
        if (control != null) { control.VerticalAlignment = VerticalAlignment.Center; Grid.SetColumn(control, 1); g.Children.Add(control); }
        var content = new StackPanel(); content.Children.Add(g);
        if (below != null) content.Children.Add(below);
        var b = new Border { Classes = { "card" }, Child = content };
        Body.Children.Add(b);
        return b;
    }

    /// <summary>A toggle switch that stores its value and saves on click.</summary>
    protected ToggleSwitch Toggle(bool value, Action<bool> set)
    {
        var t = new ToggleSwitch { IsChecked = value, OnContent = null, OffContent = null, Margin = new Thickness(0, 0, -6, 0) };
        t.Click += (_, _) => { set(t.IsChecked == true); Save(); };
        return t;
    }
    /// <summary>A combo box over (label, value) items that stores the selected value and saves.</summary>
    protected ComboBox Choice<T>(IEnumerable<(string label, T value)> items, T current, Action<T> set, double width = 220)
    {
        var list = items.ToList();
        var c = new ComboBox { MinWidth = width, ItemsSource = list.Select(i => i.label).ToList() };
        c.SelectedIndex = Math.Max(0, list.FindIndex(i => Equals(i.value, current)));
        c.SelectionChanged += (_, _) => { if (c.SelectedIndex >= 0) { set(list[c.SelectedIndex].value); Save(); } };
        return c;
    }
    /// <summary>A text box that stores its trimmed text on focus loss and saves.</summary>
    protected TextBox Text(string value, Action<string> set, double width = 300)
    {
        var t = new TextBox { Text = value, Width = width };
        t.LostFocus += (_, _) => { set((t.Text ?? "").Trim()); Save(); };
        return t;
    }
    /// <summary>A button that runs click; primary styles it as the accent action.</summary>
    protected static Button Btn(string text, Action click, bool primary = false)
    {
        var b = new Button { Content = text };
        if (primary) b.Classes.Add("primary");
        b.Click += (_, _) => click();
        return b;
    }
    /// <summary>A slider with its value text to the right (the volume, the microphone boost).</summary>
    protected static (Slider slider, TextBlock text) SliderWithText(double min, double max, double value, double tick, Func<double, string> format, Action<int> set)
    {
        var s = new Slider { Minimum = min, Maximum = max, Width = 220, Value = value, IsSnapToTickEnabled = true, TickFrequency = tick, VerticalAlignment = VerticalAlignment.Center };
        var t = new TextBlock { Width = 44, TextAlignment = TextAlignment.Right, VerticalAlignment = VerticalAlignment.Center, Text = format(s.Value) };
        s.ValueChanged += (_, _) => { t.Text = format(s.Value); set((int)s.Value); };
        return (s, t);
    }
    /// <summary>Lays the given elements out horizontally.</summary>
    protected static StackPanel Row(params Control[] items)
    {
        var p = new StackPanel { Orientation = Orientation.Horizontal };
        foreach (var i in items) p.Children.Add(i);
        return p;
    }
}

/// <summary>Game tab: frame rate, FPS display, controller, track unlock and remix permission.</summary>
public class GameSettings : SettingsSection
{
    /// <summary>Adds the game cards.</summary>
    protected override void Build()
    {
        Heading("Game");
        Card("Frame rate", "30 is the console's; 60 and Unlocked are experimental (some menus and physics may run fast). Unlocked runs as fast as your PC can.",
             Choice(new[] { ("30 fps", 30), ("60 fps (experimental)", 60), ("Unlocked (experimental)", 0) },
                    S.FpsCap == 0 ? 0 : S.FpsCap <= 30 ? 30 : 60, v => S.FpsCap = v));
        Card("Show the frame rate", "In the window title.", Toggle(S.ShowFps, v => S.ShowFps = v));
        Card("Speedometer", "Your speed on the screen while you race. Not in split screen.",
             Choice(new[] { ("Off (as on the console)", ""), ("km/h", "kmh"), ("mph", "mph") }, S.Speedometer is "kmh" or "mph" ? S.Speedometer : "", v => S.Speedometer = v, 200));
        Card("Record races", "For the Replays page. The oldest go when there are more; the ones you save stay.",
             Choice(new[] { ("Off", 0), ("Keep the last 10", 10), ("Keep the last 25", 25), ("Keep the last 100", 100) }, S.Replays is 0 or 10 or 25 or 100 ? S.Replays : 10, v => S.Replays = v, 200));
        Card("Use a game controller", "Xbox layout: A = Cross, B = Circle, X = Square, Y = Triangle. Wheels and other devices: the Controls tab.",
             Toggle(S.UseController, v => S.UseController = v));
        Card("Unlock all career tracks", "Any track an online room picks will load; a save keeps them unlocked once it saves.",
             Toggle(S.UnlockAllTracks, v => S.UnlockAllTracks = v));
        const string console = "-"; var hubs = ModSpotDesigns.List().Where(h => h.Made).OrderBy(h => h.Name, StringComparer.CurrentCultureIgnoreCase).Select(h => (h.Name, h.Id)).ToList();
        var now = ModSpotServer.Known;
        Card("ModSpot when you play offline", (now != null ? $"The current one is \"{now.Name}\" by {now.Author}." : "The current one has an island with roads and a kart park behind the bridge, built by Drew.") + " Your own from the ModSpot editor are listed once you have tried them in the game or exported them. They are made from your own game files the first time you play. Online everyone is in the current one.",
             Choice([("The current one", ""), ("As on the console", console), .. hubs], !S.NewModSpot ? console : hubs.Any(h => h.Id == S.OwnModSpot) ? S.OwnModSpot : "", v => { S.NewModSpot = v != console; S.OwnModSpot = v == console ? "" : v; }));
        Card("Allow remixing downloaded creations", "Open them in the studios and publish them to the server, for online races.",
             Toggle(S.AllowRemix, v => S.AllowRemix = v));
        // host.c game_language_id: the PS3 system language the game follows; only languages the installed disc has
        var langItems = new List<(string, string)> { ("English", "") };
        langItems.AddRange(GameLanguages.Installed().Select(l => (l.Name, l.Value)));   // (shown, stored)
        var langCur = PcSettings.Get("game", "language", "").Trim().ToLowerInvariant();
        if (langCur == "english" || !langItems.Any(i => i.Item2 == langCur)) langCur = "";
        Card("Game language", "Menus, text and, where the disc has them, voices. " + (GameSetup.DiscDone ? "The list shows the languages your disc has." : "The list shows your disc's languages once Setup has copied it.")
                 + " Takes effect the next time the game starts.",
             Choice(langItems, langCur, v => PcSettings.Set("game", "language", v.Length > 0 ? v : null), 220));
    }
}

/// <summary>Graphics tab: resolution, FXAA and anisotropic filtering.</summary>
public class GraphicsSettings : SettingsSection
{
    /// <summary>Adds the graphics cards.</summary>
    protected override void Build()
    {
        Heading("Graphics");
        var cur = GraphicsPresets.Current(S);
        var presets = GraphicsPresets.All.Select(p => (p.Name, p.Name)).ToList();
        if (cur == null) presets.Add(("Custom", ""));
        if (S.AutoPreset.Length > 0 && cur?.Name == S.AutoPreset)   // until the player picks something else
            Card($"Picked for this PC: {S.AutoPreset}", S.AutoPresetReason + " To change it, pick another preset below, or go back to the console's own look (720p, 30 fps).",
                 Btn("Use the console's look", () =>
                 {
                     GraphicsPresets.Reset(S); S.Save();
                     Avalonia.Threading.Dispatcher.UIThread.Post(Refresh);
                 }));
        Card("Preset", (cur?.Description ?? "Your own mix of the settings below.") + " Picking one sets the settings below (and the frame rate); you can still change them one by one.",
             Choice(presets, cur?.Name ?? "", v =>
             {
                 var p = Array.Find(GraphicsPresets.All, x => x.Name == v);
                 if (p == null || Loading) return;
                 GraphicsPresets.Apply(S, p); S.Save();
                 Avalonia.Threading.Dispatcher.UIThread.Post(Refresh);   // (after this selection event: the page is rebuilt)
             }));
        Card("Resolution", "The 3D scene and HUD are drawn at this size and fitted to the window. Above your screen's size it works as anti-aliasing; below 720p it is for slow graphics chips (the picture and text get blurrier).",
             Choice(new[] { ("360p (very low)", 360), ("540p (low)", 540), ("720p (as on the console)", 720), ("1080p", 1080), ("1440p", 1440), ("4K (2160p)", 2160) }, S.Resolution, v => { S.Resolution = v; Changed(); }));
        var (sharp, sharpText) = SliderWithText(0, 100, S.UpscaleSharpness, 5, v => $"{v:0}%", v => { S.UpscaleSharpness = v; Save(); });
        var sharpRow = Row(new TextBlock { Text = "Sharpness", Margin = new Thickness(0, 0, 12, 0), VerticalAlignment = VerticalAlignment.Center }, sharp, sharpText);
        sharpRow.Margin = new Thickness(0, 6, 0, 0); sharpRow.IsEnabled = S.Upscale;
        Card("Sharper upscaling", "When the resolution above is lower than your screen's, the picture is enlarged with sharper edges instead of being stretched.",
             Toggle(S.Upscale, v => { S.Upscale = v; sharpRow.IsEnabled = v; }), sharpRow);
        if (OperatingSystem.IsWindows())
            Card("Adjust resolution to keep up", "While your graphics chip can't hold the frame rate, the game is drawn smaller, in steps, and goes back up when there is room. Works best with Sharper upscaling on. It doesn't help when the processor is the slow part.",
                 Toggle(S.DynamicResolution, v => S.DynamicResolution = v));
        Card("Detail", "Lower uses the game's own split-screen detail in single player: no shadows or grass, no motion blur, shorter draw distance. Minimal goes below that: simple props and ground, and things that look small, such as distant trees, aren't drawn.",
             Choice(new[] { ("Full (as on the console)", 0), ("Low (two-player split-screen)", 1), ("Lowest (three-player split-screen)", 2), ("Minimal (for very slow PCs)", 3) }, S.Detail, v => { S.Detail = v; Changed(); }, 260));
        Card("The game's anti-aliasing", "The console's own 2x anti-aliasing. Off draws half the pixels, for slow graphics chips; edges get more jagged.",
             Toggle(S.GameAa, v => { S.GameAa = v; Changed(); }));
        Card("Anti-aliasing (FXAA)", "Smooths jagged edges, at almost no cost.", Toggle(S.Fxaa, v => { S.Fxaa = v; Changed(); }));
        Card("Texture filtering", "Anisotropic filtering keeps roads and ground sharp at a distance.",
             Choice(new[] { ("Off (as on the console)", 0), ("2x", 2), ("4x", 4), ("8x", 8), ("16x", 16) }, S.Anisotropy, v => { S.Anisotropy = v; Changed(); }));
        Card("Screen shape", "For monitors that aren't 16:9: the race and the 3D scenes fill the whole screen, while the menus and HUD keep the console's 16:9 shape in the middle. Pick your monitor's shape; fullscreen works best.",
             Choice(new[] { ("16:9 (as on the console)", ""), ("16:10 (1920x1200, 2560x1600)", "16:10"), ("3:2 (2160x1440, 2256x1504)", "3:2"), ("21:9 (2560x1080, 5120x2160)", "64:27"), ("21:9 (3440x1440)", "43:18"), ("24:10 (3840x1600)", "12:5"), ("32:9 (3840x1080, 5120x1440)", "32:9") }, S.ScreenShape, v => S.ScreenShape = v, 260));
        Card("Field of view", "Widens the race camera and the other game cameras (photo mode's too). The race camera is normally 95 to 105 degrees, wider at speed. The minimap and cutscenes keep theirs.",
             Choice(new[] { ("As on the console", 0), ("+5 degrees", 5), ("+10 degrees", 10), ("+15 degrees", 15), ("+20 degrees", 20), ("+30 degrees", 30) }, S.FieldOfView, v => S.FieldOfView = v));
        Note("Changes apply the next time the game starts.");
    }
    // a setting changed by hand: the preset box follows (it may now read Custom)
    void Changed() { if (!Loading) Avalonia.Threading.Dispatcher.UIThread.Post(() => { S.Save(); Refresh(); }); }
}

/// <summary>Audio and voice tab: mute, volume, voice codec, microphone and push-to-talk.</summary>
public class AudioSettings : SettingsSection
{
    /// <summary>Adds the sound and voice cards.</summary>
    protected override void Build()
    {
        Heading("Sound");
        Card("Mute the game", null, Toggle(S.Mute, v => S.Mute = v));
        var (vol, volText) = SliderWithText(0, 100, PcSettings.GetInt("audio", "volume", 100), 5, v => $"{v:0}%", v => PcSettings.Set("audio", "volume", v.ToString()));
        Card("Game volume", "Also - and = in the game.", Row(vol, volText));

        Heading("Voice chat");
        var (state, detail) = PcSettings.VoiceCodec();
        var status = new TextBlock { Text = state == "ready" ? "Ready" : state == "found" ? "Ready next start" : "Needs the update file", FontWeight = FontWeight.SemiBold, VerticalAlignment = VerticalAlignment.Center };
        Brush(status, TextBlock.ForegroundProperty, state == "missing" ? "Warn" : "Good");
        var pick = Btn("Pick PS3UPDAT.PUP…", PickUpdateFile);
        var codecRow = Row(status); if (state == "missing") { pick.Margin = new Thickness(12, 0, 0, 0); codecRow.Children.Add(pick); }
        Card("Voice codec", detail, codecRow);

        var mics = PcSettings.Microphones();
        var cur = PcSettings.Get("voice", "mic", "");
        var items = new List<(string, string)> { (OperatingSystem.IsWindows() ? "Windows default" : "System default", "") };
        items.AddRange(mics.Select(m => (m, m)));
        Card("Microphone", "F8 in the game also switches to the next one.",
             Choice(items, mics.FirstOrDefault(m => cur.Length > 0 && m.Contains(cur)) ?? "", v => PcSettings.Set("voice", "mic", v), 280));
        Card("Push to talk", "Off: the microphone sends whenever you speak.",
             Toggle(PcSettings.GetInt("voice", "push_to_talk", 1) != 0, v => PcSettings.Set("voice", "push_to_talk", v ? "1" : "0")));
        var key = PcSettings.Get("voice", "ptt_key", "T");
        Card("Push-to-talk key", "A letter, digit or F-key.",
             Choice("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789".Select(ch => (ch.ToString(), ch.ToString()))
                   .Concat(Enumerable.Range(1, 12).Select(i => ($"F{i}", $"F{i}"))), key.ToUpperInvariant(), v => PcSettings.Set("voice", "ptt_key", v), 90));
        // voice_core.c ptt_pad: held on any controller; the game still sees the button too
        var padItems = new List<(string, string)> { ("None", ""), ("Back / Select", "back"), ("Left stick click (L3)", "l3"),
            ("Right stick click (R3)", "r3"), ("D-pad up", "up"), ("D-pad down", "down"), ("D-pad left", "left"), ("D-pad right", "right"),
            ("Back + D-pad up", "back+up") };
        var padCur = PcSettings.Get("voice", "ptt_pad", "").Trim().ToLowerInvariant();
        if (padCur.Length > 0 && !padItems.Any(i => i.Item2 == padCur)) padItems.Add((padCur, padCur));
        Card("Push-to-talk controller button", "For playing without a keyboard (Steam Deck). The game also sees the button, so pick one you don't use while talking.",
             Choice(padItems, padCur, v => PcSettings.Set("voice", "ptt_pad", v.Length > 0 ? v : null), 220));
        var (boost, boostText) = SliderWithText(50, 400, PcSettings.GetInt("voice", "mic_boost", 150), 10, v => $"{v / 100:0.0}x", v => PcSettings.Set("voice", "mic_boost", v.ToString()));
        Card("Microphone boost", "How loud others hear you. 1.5x suits most microphones.", Row(boost, boostText));
    }

    /// <summary>Copies the chosen PS3UPDAT.PUP into the install root and refreshes the tab.</summary>
    async void PickUpdateFile()
    {
        var files = await Dialogs.OpenFiles("The PS3 system update (PS3UPDAT.PUP)", new[] { ("PS3 update", new[] { "PS3UPDAT.PUP", "ps3updat.pup" }) });
        if (files.Count == 0) return;
        try { File.Copy(files[0], Path.Combine(Paths.Root, "PS3UPDAT.PUP"), true); }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Couldn't copy the update file", DialogIcon.Error); }
        Refresh();
    }
}

/// <summary>Online tab: online switch, server choice, race port and creation browser site.</summary>
public class OnlineSettings : SettingsSection
{
#if PUBLIC_EDITION
    public static readonly (string name, string address)[] Servers = { ("MNR PC", "mnr.quackcraft.net") };   // (any other: "Other…")
#else
    public static readonly (string name, string address)[] Servers = { ("MNR PC", "mnr.quackcraft.net") };
#endif

    /// <summary>Adds the online cards.</summary>
    protected override void Build()
    {
        Heading("Online");
        Card("Play online", "The game signs in with the account chosen on the Profiles page.", Toggle(S.OnlineEnabled, v => S.OnlineEnabled = v));
        var known = Servers.Any(x => x.address == S.ServerAddress.Trim());
        var custom = Text(known ? "" : S.ServerAddress, v => { if (v.Length > 0) S.ServerAddress = v; }, 200);
        custom.IsVisible = !known;
        var status = Sub("");
        status.Margin = new Thickness(0, 6, 0, 0);
        var pick = Choice(Servers.Select(x => ($"{x.name} ({x.address})", x.address)).Append(("Other…", "")), known ? S.ServerAddress.Trim() : "",
                          v => { custom.IsVisible = v.Length == 0; if (v.Length > 0) S.ServerAddress = v; _ = Check(status); }, 260);
        custom.Margin = new Thickness(8, 0, 0, 0);
        Card("Server", "Where the game goes online. Everyone you race with must be on the same one.", Row(pick, custom), status);
        _ = Check(status);
        var port = Text((S.RacePort > 0 ? S.RacePort : 3658).ToString(), v => { if (int.TryParse(v, out var p) && p >= 1024 && p <= 65535) S.RacePort = p; }, 90);
        Card("Race port (UDP)", "3658, as on a PS3. Two PCs on the same network playing at once each need their own (3658 and 3659).", port);
        Heading("Discord");
        Card("Show what I'm playing on Discord", "Your Discord profile shows the mode, track and time, e.g. \"Hot Lap · Rumble Jungle\". Needs the Discord app running on this PC.",
             Toggle(S.DiscordStatus, v => S.DiscordStatus = v));
        Card("Who can join me from Discord", "While you're online in the Modspot, a game room or an online race, your Discord status can have a Join button. " +
             "Friends means your friends in the game (RPCN), who can always join you from the game's friends list as well.",
             Choice(new[] { ("Nobody", "closed"), ("Friends only", "friends"), ("Anyone", "open") },
                    JoinTarget.PolicyOf(S.DiscordJoin).ToString().ToLowerInvariant(), v => S.DiscordJoin = v));
        if (string.IsNullOrWhiteSpace(DiscordPresence.ApplicationId)) Note("Coming soon: this version of the launcher doesn't send a Discord status yet.");
    }

    /// <summary>Whether the server's web side answers, and whether it takes worn creations (auto-share).</summary>
    static async Task Check(TextBlock status)
    {
        var addr = MainWindow.Settings.ServerAddress.Trim();
        var port = MainWindow.Settings.ServerPort > 0 ? MainWindow.Settings.ServerPort : 10050;
        status.Text = $"Checking {addr}…"; Brush(status, TextBlock.ForegroundProperty, "SubText");
        try
        {
            using var h = new HttpClient { Timeout = TimeSpan.FromSeconds(6) };
            using var r = await h.GetAsync($"http://{addr}:{port}/mnrpc/caps");
            var share = r.IsSuccessStatusCode && (await r.Content.ReadAsStringAsync()).StartsWith("mnrpc adopt");
            status.Text = share ? "Online · characters and karts you wear are shared automatically" : "Online";
            Brush(status, TextBlock.ForegroundProperty, "Good");
        }
        catch (Exception) { status.Text = "Can't reach the server right now"; Brush(status, TextBlock.ForegroundProperty, "Warn"); }
    }
}

/// <summary>Appearance tab: the theme cards.</summary>
public class AppearanceSettings : SettingsSection
{
    /// <summary>Adds the theme cards.</summary>
    protected override void Build()
    {
        Heading("Theme");
        Note("Colours from the game's own screens. The change shows at once.");
        var wrap = new WrapPanel();
        foreach (var t in Themes.All)
        {
            var sw = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 8, 0, 0) };
            foreach (var c in new[] { t.Bg, t.PanelHi, t.Accent, t.Accent2 })
            {
                var chip = new Border { Width = 22, Height = 22, CornerRadius = new CornerRadius(4), Margin = new Thickness(0, 0, 6, 0), BorderThickness = new Thickness(1), Background = new SolidColorBrush(Color.Parse(c)) };
                Brush(chip, Border.BorderBrushProperty, "Line");
                sw.Children.Add(chip);
            }
            var inner = new StackPanel();
            inner.Children.Add(new TextBlock { Text = t.Name, FontSize = 15, FontWeight = FontWeight.SemiBold });
            var from = Sub("From " + t.From); from.Width = 220; from.HorizontalAlignment = HorizontalAlignment.Left;
            inner.Children.Add(from);
            inner.Children.Add(sw);
            bool on = t.Name == Themes.Get(S.Theme).Name;
            var card = new Border { Classes = { "card" }, Width = 262, Margin = new Thickness(0, 0, 10, 10), Cursor = new Cursor(StandardCursorType.Hand), Child = inner,
                                    BorderThickness = new Thickness(on ? 2 : 1) };
            if (on) Brush(card, Border.BorderBrushProperty, "Accent");
            var name = t.Name;
            card.PointerReleased += (_, e) =>
            {
                if (e.InitialPressMouseButton != MouseButton.Left) return;
                S.Theme = name; S.Save(); ThemeApplier.Apply(name); Refresh();
            };
            wrap.Children.Add(card);
        }
        Body.Children.Add(wrap);
    }
}

/// <summary>Advanced tab: log options, bug report and extra environment switches.</summary>
public class AdvancedSettings : SettingsSection
{
    /// <summary>Adds the logging, bug report and environment cards.</summary>
    protected override void Build()
    {
        var log = Path.Combine("logs", "last_run.txt");
        Heading("Logs and bug reports");
        if (Platform.Current.HasGameConsoleWindow)   // (Linux: the game's output always goes to the log file; there is no console window)
            Card("Show the log window while playing", $"Otherwise the log goes to {log}.", Toggle(S.KeepConsole, v => S.KeepConsole = v));
        else
            Note($"While playing, the game's log goes to {log}.");
        Card("Detailed log", "The game's own messages and saves, for bug reports.", Toggle(S.DetailedLog, v => S.DetailedLog = v));
        Card("Bug report", "Zips the recent logs and settings (no passwords or tokens) for you to send.",
             Row(Btn("Make bug report", MakeBugReport), Btn("Open logs folder", () => Platform.Current.OpenFolder(Paths.LogsDir))));
        Heading("Switches");
        var extra = new TextBox { Text = S.ExtraEnvironment, AcceptsReturn = true, Height = 110, TextWrapping = TextWrapping.NoWrap, FontFamily = new FontFamily("Consolas,DejaVu Sans Mono,Menlo,monospace"),
                                  Margin = new Thickness(0, 8, 0, 0) };
        ScrollViewer.SetVerticalScrollBarVisibility(extra, ScrollBarVisibility.Auto);
        ScrollViewer.SetHorizontalScrollBarVisibility(extra, ScrollBarVisibility.Auto);
        extra.LostFocus += (_, _) => { S.ExtraEnvironment = extra.Text ?? ""; Save(); };
        Card("Extra environment switches", $"For {Path.GetFileName(Platform.Current.GameExeRelative)}: NAME=value, one per line (see {Path.Combine("re", "recomp", "README.md")}). These override the settings above.", null, extra);
        Heading("Where updates come from");
        var a = Updater.LoadAccount();
        var repo = new TextBox { Text = a.Repo, Width = 300 };
        var token = new TextBox { Width = 300, PasswordChar = '●', PlaceholderText = a.TokenProtected.Length > 0 ? "A token is saved" : "" };
        void Keep()
        {
            var x = Updater.LoadAccount(); var r = (repo.Text ?? "").Trim().Trim('/');
            if (r.StartsWith("https://github.com/", StringComparison.OrdinalIgnoreCase)) r = r[19..];
            x.Repo = r; repo.Text = r;
            if (!string.IsNullOrWhiteSpace(token.Text)) { x.Token = token.Text.Trim(); token.Text = ""; token.PlaceholderText = "A token is saved"; }
            Updater.SaveAccount(x);
        }
        token.LostFocus += (_, _) => { if (!string.IsNullOrWhiteSpace(token.Text)) Keep(); };
#if PUBLIC_EDITION
        repo.IsReadOnly = true;
        const string why = "Not needed: the repository is public. Only for testing with a private one.";
#else
        repo.LostFocus += (_, _) => Keep();
        const string why = "A fine-grained GitHub token for this repository only, with Contents: Read-only.";
#endif
        Card("Repository", "The GitHub releases the game's code and this launcher come from.", repo);
        Card("Access token", why + " It's stored encrypted for this user.", token);
    }

    /// <summary>Makes the bug report zip and shows it in the file manager.</summary>
    static async void MakeBugReport()
    {
        try { Platform.Current.RevealFile(BugReport.Make()); }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Couldn't make the bug report", DialogIcon.Error); }
    }
}
