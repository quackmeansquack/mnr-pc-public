using Avalonia;
using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform;
using Avalonia.Threading;
using MNRLauncher.Core;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Pages;

/// <summary>The 3D track editor (launcher/editor, handed out by Core/TrackEditor.cs) in the launcher's window. It is loaded when
/// the page is shown and unloaded when another page is, so it takes no memory or graphics time in between: what is open is
/// opened again the next time, and changes that aren't saved are asked about first. The ModSpot editor is the same page with other tools, as an entry of its own. The system draws it: WebView2 on Windows, WebKit on macOS and Linux.</summary>
public sealed class EditorPage : UserControl
{
    static TrackEditor? server;
    readonly bool shotMode;
    /// <summary>This is the ModSpot editor.</summary>
    public bool Hub { get; }
    public string Title => Hub ? "ModSpot editor" : "Track editor";
    string Name_ => Hub ? "ModSpot editor" : "track editor";
    NativeWebView? view;
    bool resume, inBrowser, editing;

    /// <summary>The editor is on the screen, in the launcher's window.</summary>
    public bool Shown => view != null;
    public void FocusView() => view?.Focus();
    /// <summary>A track is open: the sidebar makes room.</summary>
    public event Action<bool>? Editing;

    public EditorPage(bool shotMode, bool hub = false)
    {
        this.shotMode = shotMode; Hub = hub; Say(Title, "Starting");
        // the web view reports some failures only here, where they would end the launcher
        Dispatcher.UIThread.UnhandledException += (_, e) => { if (view != null && e.Exception.ToString().Contains("WebView")) { e.Handled = true; Failed(e.Exception.Message); } };
    }

    void Failed(string why)
    {
        server?.Gone(); Unload(); Editing?.Invoke(false);
        Say($"The {Name_} couldn't be opened", why, ("Try again", () => _ = Enter()), ("Open it in the browser", () => Browser(null)));
    }

    /// <summary>An editor window in the browser is open (systems without a web view): it can't save once the launcher is closed.</summary>
    public bool InBrowser => inBrowser && server?.InUse == true;

    /// <summary>The page is shown.</summary>
    /// <param name="track">"mine-5001" or "downloaded-10000005": the track to open; null: what was open last, else the start screen.</param>
    public async Task Enter(string? track = null)
    {
        if (shotMode) return;
        if (!Paths.Installed) { Say(Title, $"The {Name_} builds with the parts in your copy of the game. Finish Setup first."); return; }
        if (view != null) { view.Focus(); return; }
        if (Missing() is { } missing) { Say(Title, missing, ("Try again", () => _ = Enter(track)), ("Open it in the browser", () => Browser(track))); return; }
        try
        {
            server ??= Server();
            var url = new Uri(server.InsideUrl(track, resume, Hub)); resume = false;
            var v = view = new NativeWebView { Background = this.FindResource("Bg") as IBrush };
            if (OperatingSystem.IsWindows()) v.AdapterPreference = [WebViewAdapterType.WebView2];
            else if (OperatingSystem.IsLinux()) v.AdapterPreference = [WebViewAdapterType.WebKitGtk, WebViewAdapterType.WpeWebKit];
            v.EnvironmentRequested += (_, e) => Environment_(e);
            v.NewWindowRequested += (_, e) => e.Handled = true;
            v.NavigationStarted += (_, e) => { if (e.Request is { } to && to.Scheme != "about" && to.Authority != url.Authority) e.Cancel = true; };
            bool shown = false;
            v.NavigationCompleted += (_, e) => { if (e.IsSuccess) shown = true; else if (!shown && view == v) Dispatcher.UIThread.Post(() => Failed("The system's web view could not load it.")); };
            v.ProcessTerminated += (_, _) => Dispatcher.UIThread.Post(() =>
            {
                if (view != v) return;
                server?.Gone(); Unload(); Editing?.Invoke(false);
                Say($"The {Name_} stopped", $"A {(Hub ? "ModSpot" : "track")} with changes is, but for the last minute, under “Not saved yet” on the editor's start screen.", ("Start it again", () => _ = Enter()));
            });
            v.Source = url;
            Content = v;
            v.Focus();
        }
        catch (Exception ex) { Failed(ex.Message); }
    }

    /// <summary>Another page is wanted, or the launcher closes: unloads the editor, unless the player has changes that aren't saved
    /// and stays, or it can't say what is open (Ok is false).</summary>
    /// <param name="asking">The editor asks the player about the changes.</param>
    public async Task<TrackEditor.Left> Leave(Action asking)
    {
        if (view is not { } v || server == null) return new TrackEditor.Left(true);
        TrackEditor.Left left;
        try { left = await server.Leave(() => v.InvokeScript("window.editor && editor.leave ? editor.leave() : ''"), asking, TimeSpan.FromSeconds(10)); }
        catch (Exception ex) { left = new(false, Error: ex.Message); }
        if (left.Ok && !left.Stay && view == v) { resume = left.Resume; Unload(); }
        return left;
    }

    /// <summary>Unloads the editor (out of the window, the control closes its web view).</summary>
    public void Unload() { if (view == null) return; view = null; editing = false; MainWindow.Current?.SetFull(false); Say(Title, "Starting"); }

    /// <summary>The editor's server, which also hands out the replay viewer (<see cref="ReplaysPage"/>).</summary>
    internal static TrackEditor TheServer => server ??= Server();
    static TrackEditor Server()
    {
        var s = new TrackEditor(() => MainWindow.Settings)
        {
            Play = () => Dispatcher.UIThread.InvokeAsync<string?>(() =>
            {
                if (GameRunner.Problem() is { } p) return p;
                if (MainWindow.Current is not { } w) return "Start the game from the launcher.";
                w.Navigate(NavPage.Play);
                if (w.AnyPage(NavPage.Play) is PlayPage page) page.PlayFromEditor();
                return null;
            }).GetTask(),
            Full = on => Dispatcher.UIThread.InvokeAsync(() => MainWindow.Current?.SetFull(on)).GetTask(),
            Clipboard = () => Dispatcher.UIThread.InvokeAsync(async () => MainWindow.Current?.Clipboard is { } c ? await c.TryGetTextAsync() : null),
        };
        s.Editing += on => Dispatcher.UIThread.Post(() => { if (MainWindow.Current?.OpenEditor is { view: not null } p) { p.editing = on; p.Editing?.Invoke(on); } });
        return s;
    }

    /// <summary>Its own data (nothing worth keeping: tracks, drafts and settings go through the launcher) and no developer tools.</summary>
    internal static void Environment_(WebViewEnvironmentRequestedEventArgs e)
    {
        var dir = Path.Combine(Paths.LauncherData, "track-editor", "webview");
        e.EnableDevTools = false;
        switch (e)
        {
            case WindowsWebView2EnvironmentRequestedEventArgs w: w.UserDataFolder = dir; w.IsInPrivateModeEnabled = true; break;
            case AppleWKWebViewEnvironmentRequestedEventArgs a: a.NonPersistentDataStore = true; break;
            case GtkWebViewEnvironmentRequestedEventArgs g: g.EphemeralDataManager = true; break;
            case LinuxWpeWebViewEnvironmentRequestedEventArgs l: l.DataDirectory = dir; l.CacheDirectory = Path.Combine(dir, "cache"); break;
        }
    }

    /// <summary>What to install when the system has no web view; null when it has one.</summary>
    internal static string? Missing()
    {
        static bool Has(WebViewAdapterType t) { try { return WebViewAdapterInfo.GetAdapterInfo(t) is { IsSupported: true, IsInstalled: true }; } catch (Exception) { return false; } }
        if (OperatingSystem.IsWindows()) return Has(WebViewAdapterType.WebView2) ? null : "The launcher shows this with Microsoft Edge WebView2, which is part of Windows 11 and of most Windows 10 PCs, but missing on this one. Install the WebView2 Runtime from Microsoft, then try again.";
        if (OperatingSystem.IsLinux()) return Has(WebViewAdapterType.WebKitGtk) || Has(WebViewAdapterType.WpeWebKit) ? null :
            "The launcher shows this with WebKitGTK, which is missing on this PC. Install it, then try again.\n\nUbuntu, Debian:  sudo apt install libwebkit2gtk-4.1-0\nFedora:  sudo dnf install webkit2gtk4.1\nArch, SteamOS:  sudo pacman -S webkit2gtk-4.1";
        return null;
    }

    async void Browser(string? track)
    {
        try { server ??= Server(); inBrowser = true; await Task.Run(() => server.OpenInBrowser(track, Hub)); }
        catch (Exception ex) { await Dialogs.Message(ex.Message, $"The {Name_} couldn't be opened", DialogIcon.Error); }
    }

    /// <summary>Shows a title, a text and buttons in place of the editor.</summary>
    void Say(string title, string text, params (string name, Action click)[] buttons)
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 18, 0, 0) };
        foreach (var (name, click) in buttons) { var b = new Button { Content = name }; if (row.Children.Count == 0) b.Classes.Add("primary"); b.Click += (_, _) => click(); row.Children.Add(b); }
        Content = new StackPanel
        {
            Margin = new Thickness(32, 28), MaxWidth = 700, HorizontalAlignment = HorizontalAlignment.Left,
            Children = { new TextBlock { Text = title, Classes = { "h1" } }, new SelectableTextBlock { Text = text, TextWrapping = TextWrapping.Wrap, Classes = { "sub" } }, row },
        };
    }
}
