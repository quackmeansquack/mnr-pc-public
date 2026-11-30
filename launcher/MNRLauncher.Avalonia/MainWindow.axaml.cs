using Avalonia.Controls;
using Avalonia.Interactivity;
using MNRLauncher.Core.Platform;

namespace MNRLauncher;

/// <summary>A page that shows the current state of the disk each time it is shown (WPF MainWindow's IRefresh).</summary>
public interface IRefresh { void Refresh(); }

/// <summary>The sidebar and the page area. Pages are made on first use and refreshed each time they're shown, as in the
/// WPF launcher; the page factories are placeholders until work items 5.3b-* port the pages.</summary>
public partial class MainWindow : Window
{
    readonly Dictionary<RadioButton, Func<Control>> pages;
    readonly Dictionary<RadioButton, Control> made = new();

    public MainWindow()
    {
        InitializeComponent();
        Version.Text = $"Launcher (Avalonia skeleton)\n{Platform.Current.Os} {Platform.Current.Rid}";
        Control Todo(string name) => new TextBlock { Text = $"{name}: not ported yet", Margin = new Avalonia.Thickness(24) };
        pages = new()
        {
            [NavPlay] = () => Todo("Play"),
            [NavCreations] = () => Todo("Creations (Browse online, Installed and mine)"),
            [NavMods] = () => Todo("Mods"),
            [NavProfiles] = () => Todo("Profiles (Accounts, Save profiles)"),
            [NavSettings] = () => Todo("Settings (Game, Graphics, Audio and voice, Controls, Online, Appearance, Advanced)"),
            [NavUpdate] = () => Todo("Updates"),
            [NavSetup] = () => Todo("Setup"),
        };
#if PUBLIC_EDITION
        NavSetup.IsVisible = true;
#endif
        foreach (var rb in pages.Keys) rb.IsCheckedChanged += Nav_Checked;
        NavPlay.IsChecked = true;
    }

    void Nav_Checked(object? sender, RoutedEventArgs e)
    {
        if (sender is not RadioButton { IsChecked: true } rb) return;
        if (!made.TryGetValue(rb, out var page)) made[rb] = page = pages[rb]();
        if (page is IRefresh r) r.Refresh();
        Page.Content = page;
    }
}
