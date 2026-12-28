using System.ComponentModel;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Pages;

/// <summary>A tile in the creations gallery: a RemoteCreation with its picture (which arrives later: the page downloads it
/// and sets <see cref="Thumb"/>) and display properties.</summary>
public class BrowseRow : INotifyPropertyChanged
{
    public RemoteCreation C { get; init; } = new();
    Bitmap? thumb;
    bool installed;
    public event PropertyChangedEventHandler? PropertyChanged;

    /// <summary>The picture (null until it has been downloaded).</summary>
    public Bitmap? Thumb { get => thumb; set { thumb = value; PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Thumb))); } }
    /// <summary>The "Installed" badge: the creation is in the game.</summary>
    public bool Installed { get => installed; set { installed = value; PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Installed))); } }

    public bool IsTrack => C.Type == "TRACK";
    public Stretch Fit => IsTrack ? Stretch.UniformToFill : Stretch.Uniform;   // track pictures are screenshots; the rest stand on the stage
    public Thickness PictureMargin => IsTrack ? new Thickness(0) : new Thickness(10, 8, 10, 4);
    public string Line2 => $"{C.TypeName} · by {C.Creator}";
    public string Line3
    {
        get
        {
            var bits = new List<string>();
            if (!string.IsNullOrEmpty(C.Rating) && C.Rating != "0.0") bits.Add("★ " + C.Rating);
            if (C.Downloads != null) bits.Add($"{C.Downloads.AllTime:N0} download{(C.Downloads.AllTime == 1 ? "" : "s")}");
            if (C.CreatedAt is { Length: >= 10 }) bits.Add(C.CreatedAt[..10]);
            return string.Join("  ·  ", bits);
        }
    }
}

/// <summary>Creations &gt; Browse tab: the catalogue of the server the game plays on (the community archive and what
/// players share in the game), searchable, by pack; downloads one creation or a whole pack the way the game does. The
/// listing and the pictures come from the server: the pictures arrive in the background and appear as they do.</summary>
public partial class BrowsePage : UserControl, IRefresh, IShotPage
{
    /// <summary>The page's cached set of creation IDs that are currently installed in the game.</summary>
    static HashSet<int> InstalledCache = new();

    static readonly HttpClient Http = MakeHttp();
    static HttpClient MakeHttp()
    {
        var h = new HttpClient { Timeout = TimeSpan.FromSeconds(30) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNR-PC/1.0 (+https://github.com/quackmeansquack/mnr-pc-public)");
        return h;
    }

    CatalogApi api = new(MainWindow.Settings);
    string apiServer = "";
    int page = 1, total;
    const int PerPage = 24;
    bool loaded, packsLoaded, busy;
    Task loading = Task.CompletedTask;   // the listing being loaded (and its pictures)
    Task detailPicture = Task.CompletedTask;
    CancellationTokenSource? cancelPictures;
    List<CatalogApi.Pack> packs = new();

    /// <summary>Creates the browse page.</summary>
    public BrowsePage() { InitializeComponent(); }

    /// <summary>Refreshes the page: a new server (settings changed) starts over; otherwise the listing loads once.</summary>
    public void Refresh()
    {
        var server = CreationDownload.ServerBase(MainWindow.Settings);
        if (server != apiServer) { apiServer = server; api = new CatalogApi(MainWindow.Settings); loaded = packsLoaded = false; }
        Source.Text = $"Creations on {api.ServerName}, the server you play on: the community archive and what players share in the game. "
                      + "“Download to game” puts one with your downloads, credited to its creator.";
        ShowCounts();
        if (!loaded) { loaded = true; loading = Load(); }
    }

    /// <summary>(--shot) waits for the listing and its pictures (not for ever), and selects the first tile so the detail card shows too.</summary>
    public async Task PrepareForShot()
    {
        var limit = Task.Delay(TimeSpan.FromSeconds(40));
        await Task.WhenAny(loading, limit);
        if (List.SelectedItem == null && List.ItemCount > 0) List.SelectedIndex = 0;
        await Task.WhenAny(Task.WhenAll(loading, detailPicture), limit);
        await Task.Delay(100);
    }

    string Type => TypeBox.SelectedIndex switch { 1 => "CHARACTER", 2 => "KART", 3 => "TRACK", _ => "ANY" };
    string Sort => SortBox.SelectedIndex switch { 1 => "oldest", 2 => "name", 3 => "downloads", _ => "newest" };
    string? Pack => PackBox.SelectedIndex > 0 && PackBox.SelectedIndex <= packs.Count ? packs[PackBox.SelectedIndex - 1].Name : null;

    /// <summary>How many of each type the game has, and a word when one is past what the game handles well.</summary>
    void ShowCounts()
    {
        try
        {
            var n = CreationDownload.CountByType();
            var over = n.Where(kv => kv.Value > CreationDownload.ComfortableLimit).Select(kv => Plural(kv.Key)).ToList();
            Counts.Text = $"In your game: {n["CHARACTER"]:N0} characters, {n["KART"]:N0} karts, {n["TRACK"]:N0} tracks."
                          + (over.Count > 0 ? $"  More than about {CreationDownload.ComfortableLimit} {string.Join(" or ", over)} can slow the game's menus: remove some you don't use (My creations)." : "");
        }
        catch (Exception) { Counts.Text = ""; }
    }
    static string Plural(string type) => type switch { "CHARACTER" => "characters", "KART" => "karts", _ => "tracks" };

    /// <summary>The archive's packs, for the pack picker (once per server).</summary>
    async Task LoadPacks()
    {
        if (packsLoaded) return;
        packsLoaded = true;
        try { packs = (await api.Packs()).OrderBy(p => p.Name, new NaturalOrder()).ToList(); } catch (Exception) { packs = new(); }
        var items = new List<string> { "All creations" };
        items.AddRange(packs.Select(p => $"{p.Name}  ({p.Count:N0})"));
        PackBox.ItemsSource = items;
        PackBox.SelectedIndex = 0;
        PackBox.IsEnabled = packs.Count > 0;
    }

    /// <summary>Loads a page of the catalogue with the current filters, checks which are installed, fills the gallery and
    /// starts the picture downloads. The returned task completes when the last picture has arrived.</summary>
    async Task Load()
    {
        cancelPictures?.Cancel();
        var cts = cancelPictures = new CancellationTokenSource();
        Message.Text = "Loading…"; List.ItemsSource = null; Prev.IsEnabled = Next.IsEnabled = false;
        List<BrowseRow> rows;
        try
        {
            if (!await api.Available())
            {
                Message.Text = $"{api.ServerName} has no creation catalogue: browse creations in the game instead.\n(Servers set up with this project's server patches have one.)";
                PackBox.IsEnabled = PackButton.IsEnabled = false;
                return;
            }
            await LoadPacks();
            if (cts.IsCancellationRequested) return;
            var r = await api.Search((Query.Text ?? "").Trim(), Type, Sort, Pack, page, PerPage, cts.Token);
            if (cts.IsCancellationRequested) return;   // a newer search took over
            total = r.Total;
            InstalledCache = r.Creations.Where(c => { try { return CreationDownload.Installed(c.Id) != null; } catch (Exception) { return false; } }).Select(c => c.Id).ToHashSet();
            rows = r.Creations.Select(c => new BrowseRow { C = c, Installed = InstalledCache.Contains(c.Id) }).ToList();
            List.ItemsSource = rows;
            ApplyColumns();
            int pages = Math.Max(1, (total + PerPage - 1) / PerPage);
            PageInfo.Text = total == 0 ? "" : $"{total:N0} creations  ·  page {page:N0} of {pages:N0}";
            Message.Text = r.Creations.Count == 0 ? "Nothing found." : "";
            Prev.IsEnabled = page > 1; Next.IsEnabled = page < pages;
            PackButton.IsEnabled = Pack != null && !busy;
        }
        catch (Exception ex) { if (!cts.IsCancellationRequested) Message.Text = "Couldn't reach the server:\n" + ex.Message; return; }
        await LoadPictures(rows, cts.Token);
    }

    /// <summary>Downloads the tiles' pictures, six at a time; each tile shows its picture as soon as it arrives.</summary>
    async Task LoadPictures(List<BrowseRow> rows, CancellationToken cancel)
    {
        using var gate = new SemaphoreSlim(6);
        await Task.WhenAll(rows.Select(async row =>
        {
            try
            {
                await gate.WaitAsync(cancel);
                try
                {
                    var bmp = await Download(api.PreviewUrl(row.C.Id), 256, cancel);
                    if (bmp != null && !cancel.IsCancellationRequested) row.Thumb = bmp;
                }
                finally { gate.Release(); }
            }
            catch (Exception) { /* no picture: the tile stays empty */ }
        }));
    }

    /// <summary>A picture from a URL, decoded at the given width on a worker thread (null when it can't be had).</summary>
    static async Task<Bitmap?> Download(string url, int decodeWidth, CancellationToken cancel)
    {
        try
        {
            var data = await Http.GetByteArrayAsync(url, cancel);
            return await Task.Run(() => Images.FromBytes(data, decodeWidth), cancel);
        }
        catch (Exception) { return null; }
    }

    /// <summary>As many tile columns as fit (tiles about 200 px wide and stretched to fill the row).</summary>
    public int Columns { get; private set; } = 3;
    void List_SizeChanged(object? sender, SizeChangedEventArgs e) { Columns = Math.Max(1, (int)((e.NewSize.Width - 20) / 200)); ApplyColumns(); }
    void ApplyColumns() { if (List.ItemsPanelRoot is UniformGrid g) g.Columns = Columns; }

    /// <summary>A random page of what the filters match.</summary>
    void Random_Click(object? sender, RoutedEventArgs e)
    {
        int pages = Math.Max(1, (total + PerPage - 1) / PerPage);
        page = Random.Shared.Next(1, pages + 1); loading = Load();
    }

    /// <summary>Downloads every creation of the chosen pack that isn't in the game yet, after saying how many of each
    /// type that adds (and when that goes past what the game handles well).</summary>
    async void DownloadPack_Click(object? sender, RoutedEventArgs e)
    {
        var pack = Pack;
        if (pack == null || busy) return;
        if (GameRunner.IsRunning) { await Dialogs.Message("Close the game first: it reads its creations when it starts.", "Download pack"); return; }
        busy = true; PackButton.IsEnabled = false;
        try
        {
            Counts.Text = "Getting the pack's list…";
            var all = await api.PackContents(pack);
            var todo = all.Where(c => { try { return CreationDownload.Installed(c.Id) == null; } catch (Exception) { return true; } }).ToList();
            ShowCounts();
            if (todo.Count == 0) { await Dialogs.Message($"Everything in {pack} is in your game already.", "Download pack"); return; }
            var have = CreationDownload.CountByType();
            var adds = todo.GroupBy(c => c.Type).ToDictionary(g => g.Key, g => g.Count());
            var lines = adds.Select(kv => $"{kv.Value:N0} {Plural(kv.Key)} (you'd have {have.GetValueOrDefault(kv.Key) + kv.Value:N0})");
            var over = adds.Where(kv => have.GetValueOrDefault(kv.Key) + kv.Value > CreationDownload.ComfortableLimit).Select(kv => Plural(kv.Key)).ToList();
            var text = $"Download {todo.Count:N0} creations from {pack}?\n\n{string.Join("\n", lines)}"
                       + (over.Count > 0 ? $"\n\nThat's more than about {CreationDownload.ComfortableLimit} {string.Join(" and ", over)}: the game's menus may get slow. You can remove creations later (My creations)." : "");
            if (!await Dialogs.Confirm(text, "Download pack", over.Count > 0 ? DialogIcon.Warning : DialogIcon.Question)) { ShowCounts(); return; }
            int done = 0, failed = 0;
            using var gate = new SemaphoreSlim(4);
            await Task.WhenAll(todo.Select(async c =>
            {
                await gate.WaitAsync();
                try { await CreationDownload.Install(MainWindow.Settings, c.Id); }
                catch (Exception) { Interlocked.Increment(ref failed); }
                finally
                {
                    gate.Release();
                    int d = Interlocked.Increment(ref done);
                    Dispatcher.UIThread.Post(() => Counts.Text = $"Downloading {pack}: {d:N0} of {todo.Count:N0}…");
                }
            }));
            ShowCounts();
            await Dialogs.Message($"Downloaded {todo.Count - failed:N0} creations from {pack}." + (failed > 0 ? $" {failed:N0} couldn't be downloaded." : "")
                                  + " They're with your downloads the next time the game starts.", "Download pack");
            loading = Load();
        }
        catch (Exception ex) { ShowCounts(); await Dialogs.Message("Couldn't download the pack: " + ex.Message, "Download pack", DialogIcon.Error); }
        finally { busy = false; PackButton.IsEnabled = Pack != null; }
    }

    /// <summary>Searches for a creation by name (from My creations).</summary>
    public void Find(string name) { Query.Text = name; page = 1; loading = Load(); }

    /// <summary>Triggers a search with the current query and filters, resetting to page 1.</summary>
    void Search_Click(object? sender, RoutedEventArgs e) { page = 1; loading = Load(); }
    /// <summary>Handles Enter key press in the query box to trigger a search.</summary>
    void Query_KeyDown(object? sender, KeyEventArgs e) { if (e.Key == Key.Enter) { page = 1; loading = Load(); } }
    /// <summary>Re-loads the listing when sort or type filters change.</summary>
    void Filter_Changed(object? sender, SelectionChangedEventArgs e) { if (loaded && IsLoaded) { page = 1; loading = Load(); } }
    /// <summary>Navigates to the previous page of results.</summary>
    void Prev_Click(object? sender, RoutedEventArgs e) { if (page > 1) { page--; loading = Load(); } }
    /// <summary>Navigates to the next page of results.</summary>
    void Next_Click(object? sender, RoutedEventArgs e) { page++; loading = Load(); }

    /// <summary>Shows the detail card for the selected creation: loads preview image, name, summary, description, tags, and installation status.</summary>
    void List_SelectionChanged(object? sender, SelectionChangedEventArgs e)
    {
        if (List.SelectedItem is not BrowseRow r) { DetailCard.IsVisible = false; return; }
        var c = r.C;
        DetailCard.IsVisible = true;
        DetailImage.Source = r.Thumb;   // the tile's picture until the large one arrives
        detailPicture = ShowDetailPicture(r);
        DetailName.Text = c.Name;
        DetailSummary.Text = c.Summary;
        DetailDesc.Text = c.Description ?? "";
        DetailTags.Text = c.Tags ?? "";
        ShowInstalled(c);
    }

    async Task ShowDetailPicture(BrowseRow r)
    {
        var bmp = await Download(api.PreviewUrl(r.C.Id), 600, default);
        if (bmp != null && List.SelectedItem == r) DetailImage.Source = bmp;   // (the selection may have moved on meanwhile)
    }

    /// <summary>Displays the installation status of a creation and updates the download button accordingly.</summary>
    void ShowInstalled(RemoteCreation c)
    {
        string? stem = null;
        try { stem = CreationDownload.Installed(c.Id); } catch (Exception) { }
        DetailStatus.Text = stem != null ? $"In the game, with your downloads ({Path.GetFileName(stem)[9..]})" : "";
        DownloadButton.Content = stem != null ? "Download again" : "Download to game";
        DownloadButton.IsEnabled = !GameRunner.IsRunning;
        RemoveButton.IsVisible = stem != null;
        if (GameRunner.IsRunning) DetailStatus.Text += (DetailStatus.Text.Length > 0 ? "\n" : "") + "Close the game to download: it reads its creations when it starts.";
        if (List.ItemsSource is IEnumerable<BrowseRow> rows) foreach (var row in rows.Where(x => x.C.Id == c.Id)) row.Installed = stem != null;
    }

    /// <summary>Downloads it as the game would from the server it plays on (CreationDownload), credited to its creator.</summary>
    async void Download_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not BrowseRow r) return;
        DownloadButton.IsEnabled = false; DetailStatus.Text = "Downloading…";
        try
        {
            await CreationDownload.Install(MainWindow.Settings, r.C.Id, t => Dispatcher.UIThread.Post(() => DetailStatus.Text = t));
            InstalledCache.Add(r.C.Id);
            ShowInstalled(r.C);
            ShowCounts();
            DetailStatus.Text = $"Downloaded. It's with your downloaded {r.C.TypeName.ToLowerInvariant()}s the next time the game starts, credited to {r.C.Creator}.";
        }
        catch (Exception ex) { DetailStatus.Text = "Download failed: " + ex.Message; DownloadButton.IsEnabled = true; }
    }

    /// <summary>Installs creation files (.mnrcreation) downloaded from the website, as "Download to game" would.</summary>
    async void InstallFile_Click(object? sender, RoutedEventArgs e)
    {
        if (GameRunner.IsRunning) { await Dialogs.Message("Close the game first: it reads its creations when it starts.", "Install from file"); return; }
        var files = await Dialogs.OpenFiles("Install creations", [("ModNation creations", ["*.mnrcreation"])], multiple: true);
        if (files.Count == 0) return;
        var done = new List<string>(); var failed = new List<string>();
        foreach (var f in files)
        {
            try { var (id, name, type) = CreationDownload.InstallFile(f); InstalledCache.Add(id); done.Add($"{name} ({type.ToLowerInvariant()})"); }
            catch (Exception ex) { failed.Add($"{Path.GetFileName(f)}: {ex.Message}"); }
        }
        ShowCounts();
        if (List.SelectedItem is BrowseRow r) ShowInstalled(r.C);
        var text = (done.Count > 0 ? $"Installed {string.Join(", ", done.Take(10))}{(done.Count > 10 ? $" and {done.Count - 10} more" : "")}. They're with your downloads the next time the game starts." : "")
                 + (failed.Count > 0 ? (done.Count > 0 ? "\n\n" : "") + "Couldn't install:\n" + string.Join("\n", failed.Take(10)) : "");
        await Dialogs.Message(text, "Install from file", failed.Count > 0 && done.Count == 0 ? DialogIcon.Error : DialogIcon.Information);
    }

    /// <summary>Removes the selected creation from the game's local installations.</summary>
    void Remove_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not BrowseRow r) return;
        try { CreationDownload.Remove(r.C.Id); InstalledCache.Remove(r.C.Id); ShowInstalled(r.C); ShowCounts(); DetailStatus.Text = "Removed from the game."; }
        catch (Exception ex) { DetailStatus.Text = "Couldn't remove it: " + ex.Message; }
    }
}

/// <summary>Orders "Costume pack 2" before "Costume pack 10".</summary>
sealed class NaturalOrder : IComparer<string>
{
    static string Key(string s) => System.Text.RegularExpressions.Regex.Replace(s, @"\d+", m => m.Value.PadLeft(8, '0'));
    public int Compare(string? a, string? b) => string.Compare(Key(a ?? ""), Key(b ?? ""), StringComparison.OrdinalIgnoreCase);
}
