using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform;
using Avalonia.Threading;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Pages;

/// <summary>Replays: the list of recorded races, and in its place the viewer (launcher/editor/replay.html) while one is watched.
/// The viewer is unloaded when the player goes back to the list or to another page.</summary>
public sealed class ReplaysPage : UserControl, IRefresh, IShotPage
{
    readonly ReplayCards cards = new();
    readonly bool shotMode;
    NativeWebView? view;
    static bool told;

    /// <summary>A replay is on the screen, in the launcher's window.</summary>
    public bool Shown => view != null;
    public void FocusView() => view?.Focus();
    /// <summary>A replay is on the screen: the sidebar makes room.</summary>
    public event Action<bool>? Watching;

    public ReplaysPage(bool shotMode)
    {
        this.shotMode = shotMode; cards.Watch = Watch; Content = cards;
        // the web view reports some failures only here, where they would end the launcher
        Dispatcher.UIThread.UnhandledException += (_, e) => { if (view != null && e.Exception.ToString().Contains("WebView")) { e.Handled = true; _ = Failed(e.Exception.Message); } };
    }

    public void Refresh() => cards.Refresh();
    public Task PrepareForShot() => cards.PrepareForShot();

    async Task Failed(string why) { Stop(); await Dialogs.Message(why, "The replay couldn't be shown", DialogIcon.Error); }

    async Task Watch(string file)
    {
        if (shotMode || view != null) return;
        if (!Paths.Installed) { await Dialogs.Message("Replays are drawn with the tracks and karts in your copy of the game. Finish Setup first.", "Replays", DialogIcon.Information); return; }
        if (EditorPage.Missing() is { } missing) { await Dialogs.Message(missing, "Replays", DialogIcon.Information); return; }
        try
        {
            GameModels.Warm();
            var server = EditorPage.TheServer; var url = new Uri(server.ReplayUrl(file));
            if (!told) { told = true; server.ReplayClosed += () => Dispatcher.UIThread.Post(() => (MainWindow.Current?.MadePage(NavPage.Replays) as ReplaysPage)?.Stop()); }
            var v = view = new NativeWebView { Background = Brushes.Black };
            if (OperatingSystem.IsWindows()) v.AdapterPreference = [WebViewAdapterType.WebView2];
            else if (OperatingSystem.IsLinux()) v.AdapterPreference = [WebViewAdapterType.WebKitGtk, WebViewAdapterType.WpeWebKit];
            v.EnvironmentRequested += (_, e) => EditorPage.Environment_(e);
            v.NewWindowRequested += (_, e) => e.Handled = true;
            v.NavigationStarted += (_, e) => { if (e.Request is { } to && to.Scheme != "about" && to.Authority != url.Authority) e.Cancel = true; };
            bool shown = false;
            v.NavigationCompleted += (_, e) => { if (e.IsSuccess) shown = true; else if (!shown && view == v) Dispatcher.UIThread.Post(() => _ = Failed("The system's web view could not load it.")); };
            v.ProcessTerminated += (_, _) => Dispatcher.UIThread.Post(() => { if (view == v) _ = Failed("The viewer stopped."); });
            v.Source = url;
            Content = v; Watching?.Invoke(true); v.Focus();
        }
        catch (Exception ex) { await Failed(ex.Message); }
    }

    /// <summary>Back to the list (out of the window, the control closes its web view).</summary>
    public void Stop()
    {
        if (view == null) return;
        view = null; MainWindow.Current?.SetFull(false); Content = cards; Watching?.Invoke(false); cards.Refresh();
    }
    protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e) { base.OnDetachedFromVisualTree(e); if (view != null) Dispatcher.UIThread.Post(Stop); }
}

/// <summary>The recorded races as cards.</summary>
public sealed class ReplayCards : CardPage
{
    const string Kept = "Saved", Last = "Last races";

    public Func<string, Task>? Watch { get; set; }

    protected override string Title => "Replays";
    protected override bool HasBin => false;
    protected override (string kind, string label)[] Kinds => [("Online", "Online"), ("Offline", "Offline")];
    protected override string[] Groups => [Kept, Last];
    protected override string[] Takes => ["*" + Replays.Ext];
    protected override string Empty => S.Replays > 0 ? "No races yet.\nThe game records every race you drive. Drop a replay file here to add a friend's." : "The game isn't recording races.\nTurn it on in Settings, Game, Record races.";
    protected override string GroupNote(IReadOnlyList<Card> g) => g.Count > 0 && g[0].Group == Last ? $"the game keeps {S.Replays}, save the ones you like" : "";

    static Replays.Item It(Card c) => (Replays.Item)c.Item;
    static DateTime Day(Replays.Item r) => DateTime.TryParse(r.Date, CultureInfo.InvariantCulture, DateTimeStyles.None, out var d) ? d : default;
    static string Clock(double s) => s <= 0 ? "" : $"{(int)(s / 60)}:{(s % 60).ToString("00.00", CultureInfo.InvariantCulture)}";
    static string Nth(int n) => n + (n % 100 is 11 or 12 or 13 ? "th" : (n % 10) switch { 1 => "st", 2 => "nd", 3 => "rd", _ => "th" });

    protected override void OnInitialized()
    {
        base.OnInitialized(); if (added) return; added = true;
        AddButton("Import…", async () => { var f = await Dialogs.OpenFiles("Import", [("Replays", ["*" + Replays.Ext])], multiple: true); if (f.Count > 0) await Import(f); });
    }
    bool added;

    protected override List<Card> Load(bool bin) => bin ? [] : Replays.List().Select(r =>
    {
        var me = r.Racers.FirstOrDefault(x => x.Type == 1); var day = Day(r);
        return new Card
        {
            Item = r, Key = r.File, Name = r.Name.Length > 0 ? r.Name : r.Track, Kind = r.Online ? "Online" : "Offline", Group = r.Saved ? Kept : Last, Picture = TrackEditor.PictureOf(r.TrackId), Cover = true,
            Sub = (me is { Place: > 0 } && r.Racers.Count > 1 ? Nth(me.Place) + " of " + r.Racers.Count + " · " : "") + (day == default ? "" : day.ToString("d MMM, HH:mm", CultureInfo.InvariantCulture)),
            Badge = r.Extreme ? "Extreme" : null, Bytes = r.Size, When = day, Search = r.Track + " " + string.Join(' ', r.Racers.Select(x => x.Name)),
        };
    }).ToList();

    protected override IEnumerable<(string label, string value)> Facts(Card card)
    {
        var r = It(card); var me = r.Racers.FirstOrDefault(x => x.Type == 1);
        yield return ("Track", r.Track);
        yield return ("Race", (r.Online ? "Online" : "Offline") + (r.Extreme ? ", Extreme" : ""));
        yield return ("Driven", Day(r).ToString("yyyy-MM-dd HH:mm"));
        yield return ("Length", Clock(r.Length));
        if (me != null) { if (me.Place > 0) yield return ("Your place", Nth(me.Place) + " of " + r.Racers.Count); if (me.Best > 0) yield return ("Your best lap", Clock(me.Best)); }
        yield return ("Size", SizeText(r.Size));
    }
    protected override string About(Card c) => string.Join("\n", It(c).Racers.Select(x => $"{(x.Place > 0 ? x.Place + ". " : "")}{x.Name}"));

    protected override Func<Task>? Open(Card c) => () => Watch?.Invoke(It(c).File) ?? Task.CompletedTask;
    protected override IEnumerable<CardAction> Actions(IReadOnlyList<Card> l)
    {
        var one = l.Count == 1 ? It(l[0]) : null;
        if (one != null) yield return new("Watch", () => Watch?.Invoke(one.File) ?? Task.CompletedTask, Main: true);
        if (l.Any(c => !It(c).Saved)) yield return new("Save", async () =>
        {
            foreach (var c in l.Where(c => !It(c).Saved)) Replays.Save(It(c).File, null);
            Say($"{Named(l, "replays")} saved: the game won't remove {(l.Count == 1 ? "it" : "them")}"); Refresh(); await Task.CompletedTask;
        });
        if (one != null)
        {
            yield return new("Name…", async () =>
            {
                var n = await Dialogs.Ask("Name the replay", "It is saved under this name.", l[0].Name); if (string.IsNullOrWhiteSpace(n)) return;
                Replays.Save(one.File, n); Refresh();
            });
            yield return new("Show file", () => { if (Replays.Find(one.File) is { } f) Platform.Current.RevealFile(f); return Task.CompletedTask; });
        }
        yield return new("Delete", async () =>
        {
            if (!await Dialogs.ConfirmDanger($"Delete {(l.Count == 1 ? $"the replay “{l[0].Name}”" : $"these {l.Count} replays")} for good? This can't be undone.", "Replays", "Delete")) return;
            await Do(() => { foreach (var c in l) Replays.Delete(It(c).File); }); Refresh();
        }, Danger: true);
    }

    protected override async Task Import(IReadOnlyList<string> files)
    {
        int n = 0; string last = "";
        foreach (var f in files) try { last = await Task.Run(() => Replays.Import(f)); n++; } catch (Exception ex) { await Dialogs.Message($"{Path.GetFileName(f)}\n\n{ex.Message}", "Replays", DialogIcon.Error); }
        if (n > 0) Say(n == 1 ? $"{Path.GetFileNameWithoutExtension(last)} added" : $"{n} replays added"); Refresh();
    }
}
