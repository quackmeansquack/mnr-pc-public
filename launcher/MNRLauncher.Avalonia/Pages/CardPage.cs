using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Controls.Primitives;
using Avalonia.Controls.Templates;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform.Storage;
using Avalonia.Threading;
using Avalonia.VisualTree;
using MNRLauncher.Core;

namespace MNRLauncher.Pages;

/// <summary>One thing on a <see cref="CardPage"/>: what its card shows, and whether it is ticked or the one in the panel.</summary>
public sealed class Card
{
    public required object Item { get; init; }
    public required string Key { get; init; }                 // stays the same when the page is read again
    public required string Name { get; init; }
    public string Sub { get; init; } = "";
    public string Kind { get; init; } = "";                   // for the filter
    public string Group { get; init; } = "";                  // the heading it is under
    public string? Picture { get; init; }
    public bool Cover { get; init; }                          // the picture fills the card (tracks), else it stands in it
    public bool Off { get; init; }
    public string? Badge { get; init; }
    public bool Bad { get; init; }                            // something is wrong with it: the badge is in the warning colour
    public bool Caution { get; init; }                        // worth a look, nothing broken
    public string? Number { get; init; }
    public long Bytes { get; init; }
    public DateTime When { get; init; }
    public string Search { get; init; } = "";

    public bool Ticked, Current;
    public event Action? Changed;
    public void Tell() => Changed?.Invoke();
}

/// <summary>A button for one or more cards: in the panel, the bar under the cards and the right-click menu.</summary>
public sealed record CardAction(string Label, Func<Task> Run, bool Main = false, bool Danger = false, bool MenuOnly = false);

/// <summary>A page of picture cards (My creations, From racing online, Mods): filter, search, sort, grid or list, a panel about
/// the current card, ticking several (tick, Ctrl or Shift + click, Ctrl+A) with a bar of what can be done with them, a
/// right-click menu, Recently deleted, and an "Undo" after a change. The pages say what the cards are and what can be done.</summary>
public abstract class CardPage : UserControl, IRefresh, IShotPage
{
    // ---------------------------------------------------------------- what a page gives

    protected abstract string Title { get; }
    /// <summary>The filter's choices: Card.Kind and the label ("" = all comes first by itself).</summary>
    protected abstract (string kind, string label)[] Kinds { get; }
    /// <summary>Reads the cards from disk (on another thread). bin: those in Recently deleted.</summary>
    protected abstract List<Card> Load(bool bin);
    /// <summary>What can be done with these cards (one or more; all from Recently deleted when <see cref="Bin"/>).</summary>
    protected abstract IEnumerable<CardAction> Actions(IReadOnlyList<Card> cards);
    /// <summary>Lines about a card in the panel: label and value.</summary>
    protected abstract IEnumerable<(string label, string value)> Facts(Card c);
    /// <summary>The on/off switch of a card: its state, the text beside it and what it does (null: no switch).</summary>
    protected virtual (bool on, string text, Func<Task> flip)? Switch(Card c) => null;
    /// <summary>Text under a card's buttons, and warnings (in a box).</summary>
    protected virtual string About(Card c) => "";
    protected virtual IEnumerable<string> Warnings(Card c) => [];
    /// <summary>The order the groups come in; a group not here comes last.</summary>
    protected virtual string[] Groups => [];
    protected virtual string Note(IReadOnlyList<Card> all) => "";
    protected virtual string GroupNote(IReadOnlyList<Card> group) => "";
    protected virtual string Empty => "Nothing here yet.";
    protected virtual string EmptyBin => "Nothing here. What you delete stays here until you delete it for good.";
    protected virtual string BinNote => "Deleted ones stay here until you delete them for good.";
    /// <summary>What the Delete key does: the label of the action.</summary>
    protected virtual string DeleteLabel => Bin ? "Delete for good" : "Delete";
    /// <summary>The page has Recently deleted.</summary>
    protected virtual bool HasBin => true;
    protected virtual bool HasSort => true;
    /// <summary>The choices of the second filter, each with its test (none: no such box).</summary>
    protected virtual (string label, Func<Card, bool> test)[] Shows => [];
    /// <summary>The files the page takes when dropped on it ("*.mnrcreation"), and what it does with them.</summary>
    protected virtual string[] Takes => [];
    protected virtual Task Import(IReadOnlyList<string> files) => Task.CompletedTask;
    /// <summary>Whether a card can be dragged to another place, and what happens then.</summary>
    protected virtual bool CanMove(Card c) => false;
    protected virtual void Moved(Card c, Card to, bool after) { }

    // ---------------------------------------------------------------- the page

    /// <summary>Recently deleted is shown.</summary>
    protected bool Bin { get; private set; }
    protected IReadOnlyList<Card> All => all;
    protected static Settings S => MainWindow.Settings;

    List<Card> all = [], shown = [];
    string kind = "";
    Card? current, last;
    bool list; int columns = 4, loads, binned;
    Task loading = Task.CompletedTask;
    Action? undo;

    readonly TextBlock title = new() { Classes = { "h1" }, Margin = new Thickness(0), VerticalAlignment = VerticalAlignment.Center };
    readonly StackPanel buttons = new() { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
    readonly Button binButton = new() { Content = "Recently deleted" };
    readonly TextBlock note = new() { Classes = { "sub" }, Margin = new Thickness(0, 6, 0, 0) };
    readonly StackPanel kinds = new() { Orientation = Orientation.Horizontal };
    readonly TextBox query = new() { Margin = new Thickness(8, 0, 0, 0) };
    readonly ComboBox show = new() { Width = 126, Margin = new Thickness(8, 0, 0, 0) }, sort = new() { Width = 106, Margin = new Thickness(8, 0, 0, 0) };
    readonly Button grid = new() { Content = "Grid", Classes = { "seg", "on" } }, rows = new() { Content = "List", Classes = { "seg" } };
    readonly ItemsControl items = new() { Margin = new Thickness(0, 0, 14, 0) };
    readonly ScrollViewer scroll = new() { HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, Focusable = true, AllowAutoHide = false };
    readonly TextBlock message = new() { Classes = { "sub" }, FontSize = 14, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, TextAlignment = TextAlignment.Center, IsHitTestVisible = false };
    readonly StackPanel panel = new();
    readonly Border panelCard;
    readonly Border bar = new() { Classes = { "selbar" }, IsVisible = false, VerticalAlignment = VerticalAlignment.Bottom };
    readonly Border toast = new() { Classes = { "toast" }, IsVisible = false, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Bottom, Margin = new Thickness(0, 0, 0, 78) };
    readonly DispatcherTimer toastTime = new() { Interval = TimeSpan.FromSeconds(8) };
    readonly Border dropHint = new() { Classes = { "drophint" }, IsVisible = false, IsHitTestVisible = false };

    protected CardPage()
    {
        // the title and the page's buttons
        var top = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto"), Children = { title, buttons } };
        Grid.SetColumn(buttons, 1);
        if (HasBin) buttons.Children.Add(binButton);
        binButton.Click += (_, _) => { Bin = !Bin; kind = ""; Tick([]); current = null; Refresh(); };

        // the filters
        foreach (var (label, _) in Shows) show.Items.Add(label);
        show.IsVisible = Shows.Length > 0; show.SelectedIndex = Shows.Length > 0 ? 0 : -1;
        foreach (var s in new[] { "Newest", "Name", "Largest" }) sort.Items.Add(s);
        sort.SelectedIndex = 0; sort.IsVisible = HasSort;
        query.PlaceholderText = "Search " + char.ToLowerInvariant(Title[0]) + Title[1..];
        AutomationProperties.SetName(query, query.PlaceholderText);
        query.TextChanged += (_, _) => Draw(); show.SelectionChanged += (_, _) => Draw(); sort.SelectionChanged += (_, _) => Draw();
        grid.Click += (_, _) => View(false); rows.Click += (_, _) => View(true);
        var filters = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,*,Auto,Auto,Auto"), Margin = new Thickness(0, 14, 0, 10) };
        var view = new Border { Classes = { "segs" }, Margin = new Thickness(8, 0, 0, 0), Child = new StackPanel { Orientation = Orientation.Horizontal, Children = { grid, rows } } };
        Control[] f = [new Border { Classes = { "segs" }, Child = kinds }, query, show, sort, view];
        for (int i = 0; i < f.Length; i++) { Grid.SetColumn(f[i], i); filters.Children.Add(f[i]); }

        // the cards: rows of them, so that only those on the screen are made
        items.ItemsPanel = new FuncTemplate<Panel?>(() => new VirtualizingStackPanel());
        items.ItemTemplate = new FuncDataTemplate<object>((row, _) => MakeRow(row), supportsRecycling: false);
        scroll.Content = items;
        scroll.SizeChanged += (_, _) => { int n = ColumnsNow(); if (n != columns) { columns = n; Lay(); } };
        scroll.AddHandler(PointerPressedEvent, (_, e) => { if (e.Source is Visual v && v.FindAncestorOfType<CardView>(true) == null && v.FindAncestorOfType<ScrollBar>(true) == null) { scroll.Focus(); Tick([]); } }, handledEventsToo: true);
        panelCard = new Border { Classes = { "card" }, Padding = new Thickness(0), Width = 264, Margin = new Thickness(0), VerticalAlignment = VerticalAlignment.Stretch, ClipToBounds = true, Child = new ScrollViewer { Content = panel, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled } };
        var body = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto"), Children = { scroll, message, panelCard } };
        Grid.SetColumn(panelCard, 1);

        var head = new StackPanel { Children = { top, note, filters } };
        DockPanel.SetDock(head, Dock.Top);
        Content = new Panel { Background = Brushes.Transparent, Children = { new DockPanel { Margin = new Thickness(12, 16, 12, 14), Children = { head, body } }, bar, toast, dropHint } };
        bar.Margin = new Thickness(12, 0, 12, 14);
        dropHint.Child = new TextBlock { Text = "Drop to import", FontSize = 22, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        toastTime.Tick += (_, _) => { toastTime.Stop(); toast.IsVisible = false; };

        AddHandler(KeyDownEvent, Key_Down);
        if (Takes.Length > 0)
        {
            DragDrop.SetAllowDrop(this, true);
            AddHandler(DragDrop.DragOverEvent, (_, e) => { bool ok = Dropped(e).Count > 0; e.DragEffects = ok ? DragDropEffects.Copy : DragDropEffects.None; dropHint.IsVisible = ok; e.Handled = true; });
            AddHandler(DragDrop.DragLeaveEvent, (_, _) => dropHint.IsVisible = false);
            AddHandler(DragDrop.DropEvent, async (_, e) => { dropHint.IsVisible = false; var files = Dropped(e); if (files.Count > 0) await Import(files); });
        }
    }
    List<string> Dropped(DragEventArgs e) => (e.DataTransfer.TryGetFiles() ?? []).Select(f => f.TryGetLocalPath()).OfType<string>()
        .Where(f => Takes.Any(t => f.EndsWith(t.TrimStart('*'), StringComparison.OrdinalIgnoreCase))).ToList();

    /// <summary>What a double click on a card does; null: nothing.</summary>
    protected virtual Func<Task>? Open(Card c) => null;

    /// <summary>Adds a button at the top right (shown with the page, not with Recently deleted).</summary>
    protected Button AddButton(string label, Func<Task> run, bool danger = false)
    {
        var b = new Button { Content = label }; if (danger) b.Classes.Add("danger");
        b.Click += async (_, _) => await Try(run);
        buttons.Children.Add(b);
        return b;
    }

    /// <summary>Runs something the player asked for; what goes wrong is shown, and the page is read again either way.</summary>
    protected async Task Try(Func<Task> run)
    {
        try { await run(); }
        catch (Exception ex) { await Dialogs.Message(ex.Message, Title, DialogIcon.Error); Refresh(); }
    }

    /// <summary>False (with a message) while the game runs: it has read these files already and may be using them.</summary>
    protected static async Task<bool> GameClosed()
    {
        if (!GameRunner.IsRunning) return true;
        await Dialogs.Message("Close the game first: it's using these files.", "The game is running", DialogIcon.Information);
        return false;
    }

    // ---------------------------------------------------------------- reading and drawing

    /// <summary>Reads the page's folders again. What is ticked and shown in the panel stays so.</summary>
    public void Refresh() => loading = Reload();
    protected Task Reloaded => loading;
    async Task Reload()
    {
        int n = ++loads; bool bin = Bin;
        List<Card> read; int count = 0;
        try { (read, count) = await Task.Run(() => (Load(bin), HasBin ? bin ? 0 : Load(true).Count : 0)); }
        catch (Exception ex) { if (n == loads) { all = []; Draw(); message.Text = ex.Message; message.IsVisible = true; } return; }
        if (n != loads) return;   // (asked again meanwhile)
        var ticked = all.Where(c => c.Ticked).Select(c => c.Key).ToHashSet(); var cur = current?.Key;
        all = read; binned = bin ? read.Count : count;
        foreach (var c in all) c.Ticked = ticked.Contains(c.Key);
        current = all.FirstOrDefault(c => c.Key == cur);
        Draw();
        Read_();
    }
    /// <summary>The page was read.</summary>
    protected virtual void Read_() { }

    void View(bool asList) { list = asList; grid.Classes.Set("on", !list); rows.Classes.Set("on", list); Lay(); }

    int ColumnsNow() => Math.Max(1, (int)((Math.Max(scroll.Bounds.Width, 200) - 14 + 10) / 156));

    void Draw()
    {
        title.Text = Bin ? "Recently deleted" : Title;
        foreach (var b in buttons.Children) if (b != binButton) b.IsVisible = !Bin;
        binButton.Content = Bin ? "Back" : binned > 0 ? $"Recently deleted ({binned})" : "Recently deleted";
        note.Text = Bin ? BinNote : Note(all); note.IsVisible = note.Text.Length > 0;
        kinds.Children.Clear();
        foreach (var (k, label) in Kinds.Prepend(("", "All")))
        {
            int count = all.Count(c => k.Length == 0 || c.Kind == k);
            var b = new Button { Classes = { "seg" }, Content = new TextBlock { Inlines = [new Run(label + "  "), new Run(count.ToString()) { FontSize = 12, FontWeight = FontWeight.Normal }] } };
            b.Classes.Set("on", kind == k);
            b.Click += (_, _) => { kind = k; Tick([]); Draw(); };
            kinds.Children.Add(b);
        }
        show.IsVisible = !Bin && Shows.Length > 0;
        var q = (query.Text ?? "").Trim();
        var test = show.IsVisible && show.SelectedIndex >= 0 ? Shows[show.SelectedIndex].test : _ => true;
        IEnumerable<Card> l = all.Where(c => (kind.Length == 0 || c.Kind == kind) && test(c) && (q.Length == 0 || $"{c.Name} {c.Sub} {c.Search}".Contains(q, StringComparison.CurrentCultureIgnoreCase)));
        if (HasSort) l = sort.SelectedIndex switch { 1 => l.OrderBy(c => c.Name, StringComparer.CurrentCultureIgnoreCase), 2 => l.OrderByDescending(c => c.Bytes), _ => l.OrderByDescending(c => c.When) };
        var order = Groups;
        int Place(Card c) { int i = Array.IndexOf(order, c.Group); return i < 0 ? order.Length : i; }
        shown = Bin ? l.ToList() : l.OrderBy(Place).ToList();
        foreach (var c in all) if (c.Ticked && !shown.Contains(c)) c.Ticked = false;   // (what can't be seen isn't acted on)
        if (current == null || !shown.Contains(current)) current = shown.FirstOrDefault();
        foreach (var c in all) { c.Current = c == current; c.Tell(); }
        message.Text = shown.Count > 0 ? "" : all.Count > 0 ? "Nothing matches." : Bin ? EmptyBin : Empty;
        message.IsVisible = shown.Count == 0;
        Lay(); ShowPanel(); ShowBar();
    }

    sealed record Head(string Name, string Note, bool First);
    sealed record Line(Card[] Cards);

    void Lay()
    {
        columns = ColumnsNow();
        var o = new List<object>();
        foreach (var g in shown.GroupBy(c => Bin ? "" : c.Group))
        {
            if (g.Key.Length > 0) o.Add(new Head(g.Key, GroupNote(g.ToList()), o.Count == 0));
            o.AddRange(g.Chunk(list ? 1 : columns).Select(c => new Line(c)));
        }
        items.ItemsSource = o;
    }

    Control MakeRow(object row)
    {
        if (row is Head h)
            return new StackPanel
            {
                Orientation = Orientation.Horizontal, Spacing = 8, Margin = new Thickness(0, h.First ? 0 : 12, 0, 8),
                Children = { new TextBlock { Text = h.Name, Classes = { "group" } }, new TextBlock { Text = h.Note, Classes = { "sub" }, VerticalAlignment = VerticalAlignment.Bottom, Margin = new Thickness(0, 0, 0, 2) } },
            };
        if (row is not Line l) return new Panel();
        var g = new UniformGrid { Columns = list ? 1 : columns, Margin = new Thickness(0, 0, list ? 0 : -10, 0) };
        foreach (var c in l.Cards) g.Children.Add(new CardView(this, c, list) { Margin = list ? new Thickness(0, 0, 0, 4) : new Thickness(0, 0, 10, 10) });
        return g;
    }

    // ---------------------------------------------------------------- the panel, the bar and the menu

    void ShowPanel()
    {
        panel.Children.Clear();
        panelCard.IsVisible = current != null;
        if (current is not { } c) return;
        panel.Children.Add(new PictureBox(c, 176));
        var body = new StackPanel { Margin = new Thickness(16, 12, 16, 16) };
        body.Children.Add(new TextBlock { Text = c.Name, Classes = { "group" }, FontSize = 22, TextWrapping = TextWrapping.Wrap });
        body.Children.Add(new TextBlock { Text = c.Sub, Classes = { "sub" }, Margin = new Thickness(0, 2, 0, 12) });
        if (!Bin && Switch(c) is { } sw)
        {
            var t = new ToggleSwitch { IsChecked = sw.on, OnContent = null, OffContent = null, MinWidth = 0, Width = 46, Margin = new Thickness(0, -4, 8, -4) };
            AutomationProperties.SetName(t, sw.text);
            t.Click += async (_, _) => await Try(async () => { await sw.flip(); Refresh(); });
            var text = new TextBlock { Text = sw.text, TextWrapping = TextWrapping.Wrap, VerticalAlignment = VerticalAlignment.Center };
            DockPanel.SetDock(t, Dock.Left);
            body.Children.Add(new Border { Classes = { "inset" }, Margin = new Thickness(0, 0, 0, 12), Child = new DockPanel { Children = { t, text } } });
        }
        var acts = Actions([c]).Where(a => !a.MenuOnly).ToList();
        if (Switch(c) is { } s2 && !Bin) acts.RemoveAll(a => a.Label is "Turn on" or "Turn off");
        var g = new Grid { ColumnDefinitions = new ColumnDefinitions("*,6,*") };
        int row = 0, col = 0;
        foreach (var a in acts)
        {
            bool wide = a.Main && acts.Count > 2;
            var b = ActionButton(a); b.HorizontalAlignment = HorizontalAlignment.Stretch; b.HorizontalContentAlignment = HorizontalAlignment.Center; b.Margin = new Thickness(0, 0, 0, 6);
            if (wide && col > 0) { row++; col = 0; }
            while (g.RowDefinitions.Count <= row) g.RowDefinitions.Add(new RowDefinition(GridLength.Auto));
            Grid.SetRow(b, row); Grid.SetColumn(b, col * 2); if (wide) Grid.SetColumnSpan(b, 3);
            g.Children.Add(b);
            if (wide || ++col > 1) { row++; col = 0; }
        }
        body.Children.Add(g);
        foreach (var w in Warnings(c)) body.Children.Add(new Border { Classes = { "warnbox", c.Bad ? "bad" : "caution" }, Margin = new Thickness(0, 6, 0, 0), Child = new TextBlock { Text = w, FontSize = 12, TextWrapping = TextWrapping.Wrap } });
        if (About(c) is { Length: > 0 } about) body.Children.Add(new TextBlock { Text = about, Classes = { "sub" }, Margin = new Thickness(0, 8, 0, 0) });
        var facts = new StackPanel { Margin = new Thickness(0, 12, 0, 0), Spacing = 3 };
        foreach (var (label, value) in Facts(c))
        {
            var v = new TextBlock { Text = value, FontSize = 12, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Right };
            var k = new TextBlock { Text = label, Classes = { "sub" }, Margin = new Thickness(0, 0, 12, 0) };
            DockPanel.SetDock(k, Dock.Left); facts.Children.Add(new DockPanel { Children = { k, v } });
        }
        body.Children.Add(facts);
        panel.Children.Add(body);
    }

    Button ActionButton(CardAction a)
    {
        var b = new Button { Content = a.Label };
        if (a.Main) b.Classes.Add("primary"); if (a.Danger) b.Classes.Add("danger");
        b.Click += async (_, _) => await Try(a.Run);
        return b;
    }

    void ShowBar()
    {
        var l = shown.Where(c => c.Ticked).ToList();
        bar.IsVisible = l.Count > 0;
        items.Margin = new Thickness(0, 0, 14, l.Count > 0 ? 70 : 0);
        if (l.Count == 0) { bar.Child = null; return; }
        var right = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
        if (l.Count < shown.Count) { var every = new Button { Content = "Select all shown", Classes = { "quiet" } }; every.Click += (_, _) => Tick(shown); right.Children.Add(every); }
        foreach (var a in Actions(l).Where(a => !a.MenuOnly)) right.Children.Add(ActionButton(a));
        var none = new Button { Content = "✕", Classes = { "quiet" }, Margin = new Thickness(0) }; AutomationProperties.SetName(none, "Select none"); none.Click += (_, _) => Tick([]); right.Children.Add(none);
        var size = l.Sum(c => c.Bytes);
        var text = new TextBlock { VerticalAlignment = VerticalAlignment.Center, Inlines = [new Run($"{l.Count} selected") { FontWeight = FontWeight.SemiBold }, new Run(size > 0 ? "  ·  " + SizeText(size) : "")] };
        DockPanel.SetDock(text, Dock.Left);
        bar.Child = new DockPanel { Children = { text, right } };
    }

    void Menu(CardView v, Card c)
    {
        if (!c.Ticked) Tick([]);
        Make(c);
        var l = shown.Where(x => x.Ticked).ToList(); if (l.Count == 0) l.Add(c);
        var m = new ContextMenu();
        foreach (var a in Actions(l))
        {
            var i = new MenuItem { Header = a.Label }; if (a.Danger) i.Classes.Add("danger");
            i.Click += async (_, _) => await Try(a.Run); m.Items.Add(i);
        }
        m.Items.Add(new Separator());
        var all_ = new MenuItem { Header = "Select all" }; all_.Click += (_, _) => Tick(shown); m.Items.Add(all_);
        m.Open(v);
    }

    /// <summary>Says what was done, with Undo when it can be.</summary>
    protected void Say(string text, Action? undoIt = null)
    {
        undo = undoIt;
        var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 12, Children = { new TextBlock { Text = text, VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap, MaxWidth = 460 } } };
        if (undoIt != null)
        {
            var b = new Button { Content = "Undo", Margin = new Thickness(0), Classes = { "undo" } };
            b.Click += async (_, _) => { toast.IsVisible = false; await Try(() => { var u = undo; undo = null; u?.Invoke(); Refresh(); return Task.CompletedTask; }); };
            row.Children.Add(b);
        }
        toast.Child = row; toast.IsVisible = true; toastTime.Stop(); toastTime.Start();
    }

    /// <summary>Picks one of the second filter's choices.</summary>
    protected void ShowOnly(int choice) => show.SelectedIndex = choice;

    /// <summary>"Wild Duck" or "3 creations".</summary>
    protected static string Named(IReadOnlyList<Card> l, string many) => l.Count == 1 ? l[0].Name : $"{l.Count} {many}";
    protected static string SizeText(long b) => b >= 1 << 30 ? $"{b / 1073741824.0:0.0} GB" : b >= 1 << 20 ? $"{b / 1048576.0:0.0} MB" : $"{Math.Max(1, (b + 512) / 1024)} KB";
    protected static Task Do(Action a) => Task.Run(a);

    // ---------------------------------------------------------------- ticking, keys, dragging

    void Tick(IReadOnlyCollection<Card> which)
    {
        foreach (var c in all) { bool on = which.Contains(c); if (c.Ticked != on) { c.Ticked = on; } }
        Ticks();
    }
    void Ticks() { bool any = all.Any(c => c.Ticked); if (any != anyTicked) { anyTicked = any; } foreach (var c in all) c.Tell(); ShowBar(); }
    bool anyTicked;

    void Make(Card c)
    {
        if (current == c) return;
        if (current != null) { current.Current = false; current.Tell(); }
        current = c; c.Current = true; c.Tell(); ShowPanel();
    }

    void Click(Card c, KeyModifiers m, bool onTick)
    {
        scroll.Focus();
        bool ctrl = m.HasFlag(KeyModifiers.Control) || m.HasFlag(KeyModifiers.Meta);
        if (m.HasFlag(KeyModifiers.Shift) && last != null && shown.Contains(last))
        {
            int a = shown.IndexOf(last), b = shown.IndexOf(c);
            for (int i = Math.Min(a, b); i <= Math.Max(a, b); i++) shown[i].Ticked = true;
            Ticks();
        }
        else
        {
            last = c;
            if (ctrl || onTick) { c.Ticked = !c.Ticked; Ticks(); }
            else if (anyTicked) Tick([]);
        }
        Make(c);
    }

    async void Key_Down(object? sender, KeyEventArgs e)
    {
        if (e.Source is TextBox || e.Source is Visual v && v.FindAncestorOfType<ComboBox>(true) != null) return;
        bool ctrl = e.KeyModifiers.HasFlag(KeyModifiers.Control) || e.KeyModifiers.HasFlag(KeyModifiers.Meta);
        if (ctrl && e.Key == Key.A) { Tick(shown); e.Handled = true; }
        else if (e.Key == Key.Escape && (anyTicked || toast.IsVisible)) { Tick([]); toast.IsVisible = false; e.Handled = true; }
        else if (e.Key == Key.Delete)
        {
            var l = shown.Where(c => c.Ticked).ToList(); if (l.Count == 0 && current != null) l.Add(current);
            if (l.Count > 0 && Actions(l).FirstOrDefault(a => a.Label == DeleteLabel) is { } a) { e.Handled = true; await Try(a.Run); }
        }
        else if (scroll.IsFocused && current != null && e.Key is Key.Left or Key.Right or Key.Up or Key.Down or Key.Space)
        {
            if (current == null) return;
            e.Handled = true;
            if (e.Key == Key.Space) { Click(current, KeyModifiers.Control, true); return; }
            int step = e.Key switch { Key.Left => -1, Key.Right => 1, Key.Up => list ? -1 : -columns, _ => list ? 1 : columns };
            var to = shown[Math.Clamp(shown.IndexOf(current) + step, 0, shown.Count - 1)];
            if (e.KeyModifiers.HasFlag(KeyModifiers.Shift)) { current.Ticked = to.Ticked = true; Ticks(); }
            Make(to); last = to;
            var rowsNow = (List<object>)items.ItemsSource!; int r = rowsNow.FindIndex(x => x is Line k && k.Cards.Contains(to));
            if (r >= 0) items.ScrollIntoView(r);
        }
    }

    /// <summary>(--shot) waits for the cards and their pictures.</summary>
    public async Task PrepareForShot() { await loading; await PictureBox.Settled(); }

    // the card being dragged, and the one it would go beside
    CardView? held; Point from; bool dragging; CardView? target; bool after;
    void Hold(CardView v, Point p) { held = v; from = p; dragging = false; }
    void Drag(PointerEventArgs e)
    {
        if (held == null || !CanMove(held.Card)) return;
        var p = e.GetPosition(scroll);
        if (!dragging && Math.Abs(p.X - from.X) + Math.Abs(p.Y - from.Y) < 8) return;
        if (!dragging) { dragging = true; held.Classes.Add("held"); e.Pointer.Capture(held); }
        if (p.Y < 40) scroll.Offset = scroll.Offset.WithY(Math.Max(0, scroll.Offset.Y - 14)); else if (p.Y > scroll.Bounds.Height - 40) scroll.Offset = scroll.Offset.WithY(scroll.Offset.Y + 14);
        Mark(null, false);
        foreach (var v in items.GetVisualDescendants().OfType<CardView>())
        {
            if (v == held || !CanMove(v.Card) || v.TranslatePoint(default, scroll) is not { } at || !new Rect(at, v.Bounds.Size).Inflate(5).Contains(p)) continue;
            Mark(v, list ? p.Y > at.Y + v.Bounds.Height / 2 : p.X > at.X + v.Bounds.Width / 2);
            break;
        }
    }
    void Mark(CardView? v, bool behind)
    {
        foreach (var c in new[] { "before", "after", "above", "below" }) target?.Classes.Remove(c);
        target = v; after = behind;
        v?.Classes.Add(list ? behind ? "below" : "above" : behind ? "after" : "before");
    }
    /// <summary>The pointer was let go: true when that ended a drag (and not a click).</summary>
    bool Drop()
    {
        var (h, t, a, was) = (held, target, after, dragging);
        Mark(null, false); h?.Classes.Remove("held"); held = null; dragging = false;
        if (was && h != null && t != null) Moved(h.Card, t.Card, a);
        return was;
    }

    // ---------------------------------------------------------------- a card

    sealed class CardView : Border
    {
        public readonly Card Card;
        readonly CardPage page;
        protected override Type StyleKeyOverride => typeof(Border);
        readonly TextBlock tick = new() { Text = "✓", Classes = { "tickmark" }, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };

        public CardView(CardPage page, Card c, bool asList)
        {
            this.page = page; Card = c;
            Classes.Add("tile"); if (asList) Classes.Add("row"); if (c.Off) Classes.Add("off");
            AutomationProperties.SetName(this, c.Name); ToolTip.SetTip(this, c.Name.Length > 22 ? c.Name : null);
            var box = new Border { Classes = { "tick" }, Child = tick, HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = asList ? VerticalAlignment.Center : VerticalAlignment.Top, Margin = asList ? new Thickness(10, 0) : new Thickness(8) };
            box.PointerPressed += (_, e) => { if (e.GetCurrentPoint(this).Properties.IsLeftButtonPressed) { e.Handled = true; page.Click(Card, e.KeyModifiers.HasFlag(KeyModifiers.Shift) ? KeyModifiers.Shift : KeyModifiers.None, true); } };
            var name = new TextBlock { Text = c.Name, Classes = { "name" }, TextTrimming = TextTrimming.CharacterEllipsis };
            var sub = new TextBlock { Text = c.Sub, Classes = { "sub" }, TextTrimming = TextTrimming.CharacterEllipsis, TextWrapping = TextWrapping.NoWrap };
            var badges = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = asList ? VerticalAlignment.Center : VerticalAlignment.Top, Margin = asList ? new Thickness(8, 0, 12, 0) : new Thickness(8) };
            if (c.Badge != null) { var b = new Border { Classes = { "badge" }, Child = new TextBlock { Text = c.Badge } }; if (c.Bad) b.Classes.Add("bad"); else if (c.Caution) b.Classes.Add("caution"); badges.Children.Add(b); }
            if (c.Number != null) badges.Children.Add(new Border { Classes = { "badge", "number" }, Child = new TextBlock { Text = c.Number } });
            if (asList)
            {
                var g = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,Auto,*,2*,Auto") };
                var pic = new PictureBox(c, 48) { Width = 78 };
                name.Margin = new Thickness(12, 0); name.VerticalAlignment = sub.VerticalAlignment = VerticalAlignment.Center;
                Control[] parts = [box, pic, name, sub, badges];
                for (int i = 0; i < parts.Length; i++) { Grid.SetColumn(parts[i], i); g.Children.Add(parts[i]); }
                g.ColumnDefinitions[2].Width = new GridLength(3, GridUnitType.Star);
                Child = g;
            }
            else Child = new StackPanel { Children = { new Panel { Children = { new PictureBox(c, 106), box, badges } }, new StackPanel { Margin = new Thickness(10, 7, 10, 9), Children = { name, sub } } } };
        }
        void Show()
        {
            Classes.Set("ticked", Card.Ticked); Classes.Set("cur", Card.Current); Classes.Set("any", page.anyTicked);
            tick.IsVisible = Card.Ticked;
        }
        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e) { base.OnAttachedToVisualTree(e); Card.Changed += Show; Show(); }
        protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e) { base.OnDetachedFromVisualTree(e); Card.Changed -= Show; }
        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            if (e.Handled) return;
            var b = e.GetCurrentPoint(this).Properties;
            if (b.IsRightButtonPressed) { e.Handled = true; page.Menu(this, Card); }
            else if (b.IsLeftButtonPressed && e.ClickCount == 2 && page.Open(Card) is { } open) { e.Handled = true; _ = page.Try(open); }
            else if (b.IsLeftButtonPressed) { e.Handled = true; page.Hold(this, e.GetPosition(page.scroll)); }
        }
        protected override void OnPointerMoved(PointerEventArgs e) { base.OnPointerMoved(e); if (page.held == this) page.Drag(e); }
        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            if (page.held != this) return;
            if (!page.Drop() && e.InitialPressMouseButton == MouseButton.Left) page.Click(Card, e.KeyModifiers, false);
        }
        protected override void OnPointerCaptureLost(PointerCaptureLostEventArgs e) { base.OnPointerCaptureLost(e); if (page.held == this && page.dragging) { page.target = null; page.Drop(); page.Lay(); } }
    }

    /// <summary>A card's picture on the soft backdrop, read when it comes on the screen.</summary>
    sealed class PictureBox : Panel
    {
        static readonly Dictionary<string, (DateTime when, WeakReference<Bitmap> pic)> seen = new();
        static readonly SemaphoreSlim reading = new(3);
        static int busy;
        protected override Type StyleKeyOverride => typeof(Panel);
        readonly Card card; readonly Image image; readonly TextBlock none = new() { Text = "No picture", Classes = { "sub" }, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };

        public PictureBox(Card c, double height)
        {
            card = c; Height = height; ClipToBounds = true; Classes.Add("stage");
            Background = new RadialGradientBrush
            {
                Center = new RelativePoint(0.5, 0.6, RelativeUnit.Relative), GradientOrigin = new RelativePoint(0.5, 0.6, RelativeUnit.Relative), RadiusX = new RelativeScalar(0.75, RelativeUnit.Relative), RadiusY = new RelativeScalar(0.75, RelativeUnit.Relative),
                GradientStops = { new GradientStop(Color.Parse("#40FFFFFF"), 0), new GradientStop(Color.Parse("#00FFFFFF"), 1) },
            };
            image = new Image { Stretch = c.Cover ? Stretch.UniformToFill : Stretch.Uniform, Margin = c.Cover ? new Thickness(-10, -4) : new Thickness(height > 60 ? 6 : 2) };
            RenderOptions.SetBitmapInterpolationMode(image, BitmapInterpolationMode.HighQuality);
            none.IsVisible = c.Picture == null && height > 60;
            Children.Add(image); Children.Add(none);
        }
        protected override async void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            if (image.Source != null || card.Picture is not { } file) return;
            if (seen.TryGetValue(file, out var s) && s.when == card.When && s.pic.TryGetTarget(out var had)) { image.Source = had; return; }
            busy++;
            await reading.WaitAsync();
            try
            {
                if (TopLevel.GetTopLevel(this) == null) return;   // scrolled past meanwhile
                var b = await Task.Run(() => Images.Load(file, 360));
                if (b != null) seen[file] = (card.When, new(b));
                image.Source = b; none.IsVisible = b == null && Height > 60;
            }
            finally { reading.Release(); busy--; }
        }
        public static async Task Settled() { await Task.Delay(50); for (int i = 0; i < 100 && busy > 0; i++) await Task.Delay(30); }
    }
}
