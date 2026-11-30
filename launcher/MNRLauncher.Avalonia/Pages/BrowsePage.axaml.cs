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

/// <summary>Creations &gt; Browse online tab: browses the server's creations and downloads them. The listing and the pictures
/// come from the internet: the pictures are downloaded in the background (a few at a time) and appear as they arrive.</summary>
public partial class BrowsePage : UserControl, IRefresh, IShotPage
{
    /// <summary>The page's cached set of creation IDs that are currently installed in the game.</summary>
    static HashSet<int> InstalledCache = new();

    static readonly HttpClient Http = MakeHttp();
    static HttpClient MakeHttp()
    {
        var h = new HttpClient { Timeout = TimeSpan.FromSeconds(30) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNRLauncher/1.0");
        return h;
    }

    RevivalApi api = new(MainWindow.Settings);
    int page = 1, total;
    const int PerPage = 24;
    bool loaded;
    Task loading = Task.CompletedTask;   // the listing being loaded (and its pictures)
    Task detailPicture = Task.CompletedTask;
    CancellationTokenSource? cancelPictures;

    /// <summary>Creates the browse page.</summary>
    public BrowsePage() { InitializeComponent(); }

    /// <summary>Refreshes the browse page: creates a new API client, updates the source description, and loads the listings asynchronously if not already loaded.</summary>
    public void Refresh()
    {
        api = new RevivalApi(MainWindow.Settings);
        Source.Text = $"Creations shared on {new Uri(MainWindow.Settings.BrowserUrl).Host} (MNR Revival). “Download to game” downloads one the way the game does, from the server you play on (which copies it from MNR Revival first), credited to its creator.";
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

    /// <summary>Loads the creations listing: searches or fetches downloads based on the user's filters, checks installation status, populates the UI
    /// and starts the picture downloads. The returned task completes when the last picture has arrived.</summary>
    async Task Load()
    {
        cancelPictures?.Cancel();
        var cts = cancelPictures = new CancellationTokenSource();
        Message.Text = "Loading…"; List.ItemsSource = null; Prev.IsEnabled = Next.IsEnabled = false;
        List<BrowseRow> rows;
        try
        {
            var q = (Query.Text ?? "").Trim();
            SearchResult r;
            if (SortBox.SelectedIndex == 2)
            {   // the downloads leaderboard has no text search: filter this page by name
                r = await api.MostDownloaded(Type, page, PerPage);
                if (q.Length > 0) r.Creations = r.Creations.Where(c => c.Name.Contains(q, StringComparison.OrdinalIgnoreCase) || c.Creator.Contains(q, StringComparison.OrdinalIgnoreCase)).ToList();
            }
            else r = await api.Search(q, Type, SortBox.SelectedIndex != 1, page, PerPage);
            if (cts.IsCancellationRequested) return;   // a newer search took over
            total = r.Total;
            InstalledCache = r.Creations.Where(c => { try { return CreationDownload.Installed(c.Id) != null; } catch (Exception) { return false; } }).Select(c => c.Id).ToHashSet();
            rows = r.Creations.Select(c => new BrowseRow { C = c, Installed = InstalledCache.Contains(c.Id) }).ToList();
            List.ItemsSource = rows;
            ApplyColumns();
            int pages = Math.Max(1, (total + PerPage - 1) / PerPage);
            PageInfo.Text = total == 0 ? "" : $"{total:N0} creations  ·  page {page} of {pages:N0}";
            Message.Text = r.Creations.Count == 0 ? "Nothing found." : "";
            Prev.IsEnabled = page > 1; Next.IsEnabled = page < pages;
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
        DetailTags.Text = string.IsNullOrEmpty(c.Tags) ? "" : "Tags: " + c.Tags.Replace(",", ", ");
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

    /// <summary>Downloads it as the game would from the server it plays on (CreationDownload): that server copies it from
    /// MNR Revival first if it can, and the creation keeps its Revival id and creator.</summary>
    async void Download_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not BrowseRow r) return;
        DownloadButton.IsEnabled = false; DetailStatus.Text = "Downloading…";
        try
        {
            await CreationDownload.Install(MainWindow.Settings, r.C.Id, t => Dispatcher.UIThread.Post(() => DetailStatus.Text = t));
            InstalledCache.Add(r.C.Id);
            ShowInstalled(r.C);
            DetailStatus.Text = $"Downloaded. It's with your downloaded {r.C.TypeName.ToLowerInvariant()}s the next time the game starts, credited to {r.C.Creator}.";
        }
        catch (Exception ex) { DetailStatus.Text = "Download failed: " + ex.Message; DownloadButton.IsEnabled = true; }
    }

    /// <summary>Removes the selected creation from the game's local installations.</summary>
    void Remove_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not BrowseRow r) return;
        try { CreationDownload.Remove(r.C.Id); InstalledCache.Remove(r.C.Id); ShowInstalled(r.C); DetailStatus.Text = "Removed from the game."; }
        catch (Exception ex) { DetailStatus.Text = "Couldn't remove it: " + ex.Message; }
    }
}
