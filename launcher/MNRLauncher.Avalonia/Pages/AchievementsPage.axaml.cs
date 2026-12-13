using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using MNRLauncher.Core;

namespace MNRLauncher.Pages;

/// <summary>One row of the Achievements list.</summary>
public sealed class AchievementItem(TrophyRow row, Bitmap? icon)
{
    public TrophyRow Row { get; } = row;
    public Bitmap? Icon { get; } = icon;
    public double Fade => Row.Unlocked ? 1.0 : 0.45;
    public string When => Row.UnlockedAt is { } t ? $"Unlocked {t.ToLocalTime():yyyy-MM-dd HH:mm}" : "Locked";
    public IBrush GradeBrush => new SolidColorBrush(Row.Info.Grade switch
    {
        'P' => Color.FromRgb(0x9F, 0xC6, 0xE8), 'G' => Color.FromRgb(0xE8, 0xB8, 0x3A), 'S' => Color.FromRgb(0xB8, 0xC0, 0xCC), _ => Color.FromRgb(0xC0, 0x7A, 0x45),
    });
}

/// <summary>Profiles &gt; Achievements tab: the trophies of a save profile, from the game's trophies.json in the profile
/// folder and the player's own TROPHY.TRP (Core/Trophies.cs). Refreshes while shown, so unlocks appear during play.</summary>
public partial class AchievementsPage : UserControl, IRefresh
{
    TrophyPack? pack;
    readonly Dictionary<int, Bitmap?> icons = [];
    readonly DispatcherTimer timer = new() { Interval = TimeSpan.FromSeconds(5) };
    string lastStamp = "";
    bool filling;

    /// <summary>Creates the achievements page.</summary>
    public AchievementsPage()
    {
        InitializeComponent();
        timer.Tick += (_, _) => Reload(false);
        AttachedToVisualTree += (_, _) => timer.Start();
        DetachedFromVisualTree += (_, _) => timer.Stop();
    }

    /// <summary>Reads the pack (once) and the profile list, showing the active profile.</summary>
    public void Refresh()
    {
        pack ??= TrophyPack.Load();
        var keep = (ProfileBox.SelectedItem as Profile)?.Folder;
        var list = Profiles.List(MainWindow.Settings);
        filling = true;
        ProfileBox.ItemsSource = list;
        ProfileBox.SelectedItem = list.FirstOrDefault(p => p.Folder == keep) ?? list.First(p => p.Active);
        filling = false;
        Reload(true);
    }

    void Profile_Changed(object? sender, SelectionChangedEventArgs e) { if (!filling) Reload(true); }
    void Filter_Changed(object? sender, RoutedEventArgs e) => Reload(true);

    Bitmap? IconFor(int id)
    {
        if (!icons.TryGetValue(id, out var b)) icons[id] = b = pack?.Icon(id) is { } png ? Images.FromBytes(png, 112) : null;
        return b;
    }

    /// <summary>Fills the list from the selected profile's trophies.json; with force false only when the file changed.</summary>
    void Reload(bool force)
    {
        Missing.IsVisible = pack == null;
        if (pack == null || ProfileBox.SelectedItem is not Profile p) { List.ItemsSource = null; SummaryText.Text = ""; Progress.Value = 0; return; }
        var path = TrophyState.PathFor(p);
        var fi = new FileInfo(path);
        var stamp = fi.Exists ? $"{path}|{fi.LastWriteTimeUtc.Ticks}|{fi.Length}" : path;
        if (!force && stamp == lastStamp) return;
        lastStamp = stamp;
        var unlocked = TrophyState.Read(path);
        var rows = TrophyRow.Build(pack, unlocked);
        if (ShowLocked.IsChecked != true) rows = rows.Where(r => r.Unlocked).ToList();
        List.ItemsSource = rows.Select(r => new AchievementItem(r, IconFor(r.Info.Id))).ToList();
        SummaryText.Text = TrophyRow.Summary(pack, unlocked);
        var pct = SummaryText.Text.Split('·').LastOrDefault()?.Trim().TrimEnd('%');
        Progress.Value = int.TryParse(pct, out var v) ? v : 0;
    }
}
