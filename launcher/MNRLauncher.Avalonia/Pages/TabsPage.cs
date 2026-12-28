using Avalonia;
using Avalonia.Controls;

namespace MNRLauncher.Pages;

/// <summary>A sidebar entry holding several pages as tabs (Creations: browse + installed; Profiles: accounts + saves;
/// Settings: its sections). Each page is made when its tab is first opened and refreshed whenever it is shown
/// (port of the WPF TabsPage; pages are Avalonia Controls, usually UserControls).</summary>
public class TabsPage : UserControl, IRefresh
{
    readonly TabControl tabs = new() { Margin = new Thickness(24, 10, 24, 0), BorderThickness = new Thickness(0) };
    readonly Func<Control>[] makers;
    readonly string[] names;
    readonly Control?[] made;

    /// <summary>Creates the tab control from (name, page factory) pairs; each page is made on first use.</summary>
    public TabsPage(params (string name, Func<Control> make)[] pages)
    {
        makers = pages.Select(p => p.make).ToArray();
        names = pages.Select(p => p.name).ToArray();
        made = new Control?[pages.Length];
        foreach (var (name, _) in pages) tabs.Items.Add(new TabItem { Header = name });
        tabs.SelectionChanged += (s, e) => { if (e.Source == tabs) Show(); };
        Content = tabs;
    }

    /// <summary>Number of tabs.</summary>
    public int Count => makers.Length;
    /// <summary>The tab's name (its header).</summary>
    public string TabName(int index) => names[index];
    /// <summary>The selected tab's page, or null if it has not been made yet.</summary>
    public Control? Current => tabs.SelectedIndex >= 0 ? made[tabs.SelectedIndex] : null;

    /// <summary>Shows a number beside a tab's name.</summary>
    public void SetCount(int index, int count) =>
        ((TabItem)tabs.Items[index]!).Header = new TextBlock { Inlines = [new Avalonia.Controls.Documents.Run(names[index] + "  "), new Avalonia.Controls.Documents.Run(count.ToString()) { FontSize = 12 }] };

    /// <summary>Selects the tab at index and shows its page.</summary>
    public void Select(int index) { tabs.SelectedIndex = index; Show(); }

    /// <summary>Makes the selected tab's page (once) and refreshes it.</summary>
    void Show()
    {
        int i = tabs.SelectedIndex;
        if (i < 0) return;
        var tab = (TabItem)tabs.Items[i]!;
        if (made[i] == null) tab.Content = made[i] = makers[i]();
        if (made[i] is IRefresh r) r.Refresh();
    }

    /// <summary>Selects the first tab when none is selected, then shows it.</summary>
    public void Refresh() { if (tabs.SelectedIndex < 0) tabs.SelectedIndex = 0; else Show(); }
}
