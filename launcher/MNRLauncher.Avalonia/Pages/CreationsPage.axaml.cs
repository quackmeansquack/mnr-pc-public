using Avalonia.Controls;
using Avalonia.Interactivity;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Pages;

/// <summary>Creations &gt; Installed and mine tab: lists local creations and exports, imports and checks them.</summary>
public partial class CreationsPage : UserControl, IRefresh
{
    /// <summary>Creates the creations page.</summary>
    public CreationsPage() { InitializeComponent(); }

    /// <summary>Scans the creations directory and populates the UI list with available creations.</summary>
    public void Refresh()
    {
        var list = CreationStore.Scan();
        List.ItemsSource = list;
        Empty.IsVisible = list.Count == 0;
    }

    /// <summary>Opens the 3D track editor on its start screen.</summary>
    async void Editor_Click(object? sender, RoutedEventArgs e) => await MainWindow.OpenTrackEditor();

    /// <summary>Opens the selected track in the editor: one's own to change it, a downloaded one as a copy.</summary>
    async void Edit_Click(object? sender, RoutedEventArgs e) { if (TrackKey() is { } t) await MainWindow.OpenTrackEditor(t); }

    void List_SelectionChanged(object? sender, SelectionChangedEventArgs e) => EditButton.IsEnabled = TrackKey() != null;

    /// <summary>The selected track as the editor names it ("mine-5001"), or null when no editable track is selected.</summary>
    string? TrackKey()
    {
        if (List.SelectedItem is not Creation { Kind: "Track" } c || c.Source is not ("Mine" or "Downloaded")) return null;
        var file = c.Files.Select(Path.GetFileName).FirstOrDefault(f => f!.EndsWith(".TRK", StringComparison.OrdinalIgnoreCase));
        return file is { Length: > 9 } && uint.TryParse(file[..8], System.Globalization.NumberStyles.HexNumber, null, out var id) ? $"{(c.Source == "Mine" ? "mine" : "downloaded")}-{id}" : null;
    }

    /// <summary>Exports the selected creation to an .mnrcreation file via a save dialog.</summary>
    async void Export_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Creation c) return;
        var file = await Dialogs.SaveFile("Export", ModManager.SafeName(c.Name) + ".mnrcreation", [("ModNation creation", ["*.mnrcreation"])]);
        if (file == null) return;
        var desc = await Dialogs.Ask("Export", "Description (optional):", "", multiline: true) ?? "";
        try
        {
            CreationStore.Export(c, file, Accounts.ExportName(MainWindow.Settings), desc);
            await Dialogs.Message($"Saved {Path.GetFileName(file)}. Anyone can import it in their launcher.", "Export", DialogIcon.Information);
        }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Export failed", DialogIcon.Error); }
    }

    /// <summary>Imports .mnrcreation files and resolves file collisions with existing creations.</summary>
    async void Import_Click(object? sender, RoutedEventArgs e)
    {
        var files = await Dialogs.OpenFiles("Import", [("ModNation creations", ["*.mnrcreation"])], multiple: true);
        foreach (var f in files)
        {
            try
            {
                var clash = CreationStore.Collisions(f);
                if (clash.Count > 0 && !await Dialogs.Confirm($"{Path.GetFileName(f)} would replace {clash.Count} existing file(s):\n{string.Join("\n", clash.Take(6))}\n\nReplace them?",
                        "Import", DialogIcon.Warning)) continue;
                CreationStore.Import(f);
            }
            catch (Exception ex) { await Dialogs.Message($"{Path.GetFileName(f)}: {ex.Message}", "Import failed", DialogIcon.Error); }
        }
        Refresh();
    }

    /// <summary>Shows the selected creation's first file in the file manager.</summary>
    void Show_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is Creation c && c.Files.Count > 0) Platform.Current.RevealFile(PathCase.Resolve(Path.Combine(Paths.CreationsDir, c.Files[0])));
    }

    /// <summary>Checks all creations for installation issues and displays the results in a message box.</summary>
    async void Check_Click(object? sender, RoutedEventArgs e)
    {
        var notes = CreationInstaller.Check();
        await Dialogs.Message(string.Join("\n\n", notes.Take(20)) + (notes.Count > 20 ? $"\n\n…and {notes.Count - 20} more." : ""), "Check my creations");
        Refresh();
    }

    /// <summary>Opens the global creations directory in the file manager.</summary>
    void OpenFolder_Click(object? sender, RoutedEventArgs e) { Directory.CreateDirectory(Paths.CreationsDir); Platform.Current.OpenFolder(Paths.CreationsDir); }
}
