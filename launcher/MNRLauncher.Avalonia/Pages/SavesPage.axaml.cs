using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Pages;

/// <summary>Profiles &gt; Save profiles tab: creates, switches, renames, backs up and deletes save profiles.</summary>
public partial class SavesPage : UserControl, IRefresh
{
    /// <summary>Creates the save profiles page.</summary>
    public SavesPage() { InitializeComponent(); }

    /// <summary>Reloads the profile list, keeping the previous selection (or the active profile).</summary>
    public void Refresh()
    {
        var keep = (List.SelectedItem as Profile)?.Folder;
        var list = Profiles.List(MainWindow.Settings);
        List.ItemsSource = list;
        List.SelectedItem = list.FirstOrDefault(p => p.Folder == keep) ?? list.First(p => p.Active);
    }

    /// <summary>Shows a warning dialog and returns true if the game is currently running.</summary>
    async Task<bool> GameRunningWarning()
    {
        if (!GameRunner.IsRunning) return false;
        await Dialogs.Message("Close the game first: it is using the current profile.", "Save profiles", DialogIcon.Information);
        return true;
    }

    void List_DoubleTapped(object? sender, TappedEventArgs e) => Use_Click(sender, e);

    async void Use_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Profile p || await GameRunningWarning()) return;
        if (!p.Active) SaveBackup.Active(MainWindow.Settings, "before-switch");
        MainWindow.Settings.ActiveProfile = p.Name; MainWindow.Settings.Save();
        Refresh();
    }

    async void New_Click(object? sender, RoutedEventArgs e) => await Make(null);

    /// <summary>Imports a save copied off a PS3 (a zip, or the save's folder) into a new profile. The save is checked first
    /// (SaveImport.Read: only a PS3 save's files, nothing else); the game decrypts it the first time it loads it.</summary>
    async void ImportPs3_Click(object? sender, RoutedEventArgs e)
    {
        string? path;
        var files = await Dialogs.OpenFiles("Import a PS3 save (zip)", new[] { ("PS3 save (zip)", new[] { "*.zip" }) });
        if (files.Count > 0) path = files[0];
        else
        {
            if (!await Dialogs.Confirm("No zip picked. Pick the save's folder instead (BCUS98167, holding PARAM.SFO and PARAM.PFD)?", "Import PS3 save")) return;
            path = await Dialogs.OpenFolder("The PS3 save's folder");
        }
        if (string.IsNullOrEmpty(path)) return;
        Ps3Save save;
        try { save = SaveImport.Read(path); }
        catch (Exception ex) when (ex is InvalidDataException or IOException or UnauthorizedAccessException)
        { await Dialogs.Message("This can't be imported:\n\n" + ex.Message, "Import PS3 save", DialogIcon.Warning); return; }
        var name = await Dialogs.Ask("Import PS3 save", $"“{save.Title}” ({save.Detail}).\nIt becomes a new profile; your other saves aren't touched.\n\nName of the new profile:", "PS3 save");
        if (string.IsNullOrWhiteSpace(name)) return;
        try
        {
            var dir = Profiles.Create(name, null);
            try { SaveImport.Install(save, dir); }
            catch { try { Directory.Delete(dir, true); } catch (Exception) { } throw; }
            if (await Dialogs.Confirm($"Imported into “{Path.GetFileName(dir)}”. The game finishes the import the first time it loads this save.\n\nUse this profile now?", "Import PS3 save") && !await GameRunningWarning())
            {
                SaveBackup.Active(MainWindow.Settings, "before-switch");
                MainWindow.Settings.ActiveProfile = Path.GetFileName(dir); MainWindow.Settings.Save();
            }
        }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Couldn't import the save", DialogIcon.Error); }
        Refresh();
    }

    /// <summary>Creates a manual backup zip of the selected profile (or the currently active one) in launcher/data/save_backups.
    /// Backups are also made automatically before updates and profile switches.</summary>
    async void Backup_Click(object? sender, RoutedEventArgs e)
    {
        var p = List.SelectedItem as Profile ?? Profiles.Active(MainWindow.Settings);
        try
        {
            var zip = SaveBackup.Make(p, "manual");
            await Dialogs.Message(zip == null ? $"“{p.DisplayName}” has no saves yet." : $"Saved {Path.GetFileName(zip)}.\n\nBackups are also made before updates and before switching profiles; the newest 10 of each profile are kept.", "Back up saves");
        }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Couldn't back up the saves"); }
    }
    void OpenBackups_Click(object? sender, RoutedEventArgs e) { Directory.CreateDirectory(SaveBackup.Dir); Platform.Current.OpenFolder(SaveBackup.Dir); }
    async void Duplicate_Click(object? sender, RoutedEventArgs e) { if (List.SelectedItem is Profile p) await Make(p); }

    /// <summary>Creates a new save profile (from scratch or duplicating an existing one).
    /// Prompts for a name, creates the profile, and optionally activates it.</summary>
    async Task Make(Profile? from)
    {
        var name = await Dialogs.Ask(from == null ? "New profile" : "Duplicate profile", "Name of the new profile:",
                                     from == null ? "Fresh start" : (from.IsDefault ? "Default" : from.Name) + " copy");
        if (string.IsNullOrWhiteSpace(name)) return;
        try
        {
            var dir = Profiles.Create(name, from);
            if (await Dialogs.Confirm($"Use “{Path.GetFileName(dir)}” now?", "Save profiles") && !await GameRunningWarning())
            { MainWindow.Settings.ActiveProfile = Path.GetFileName(dir); MainWindow.Settings.Save(); }
        }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Couldn't create the profile", DialogIcon.Error); }
        Refresh();
    }

    /// <summary>Renames the selected profile, skipping the default profile.</summary>
    async void Rename_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Profile p || p.IsDefault || await GameRunningWarning()) return;
        var name = await Dialogs.Ask("Rename profile", "New name:", p.Name);
        if (string.IsNullOrWhiteSpace(name) || name == p.Name) return;
        try { Profiles.Rename(p, name, MainWindow.Settings); MainWindow.Settings.Save(); }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Rename failed", DialogIcon.Error); }
        Refresh();
    }

    /// <summary>Deletes the selected profile and its saves, skipping the default profile.</summary>
    async void Delete_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Profile p || p.IsDefault || await GameRunningWarning()) return;
        if (!await Dialogs.Confirm($"Delete the profile “{p.Name}” and its saves? This can't be undone.\n{p.Folder}", "Delete profile", DialogIcon.Warning)) return;
        try { Profiles.Delete(p, MainWindow.Settings); MainWindow.Settings.Save(); }
        catch (Exception ex) { await Dialogs.Message(ex.Message, "Delete failed", DialogIcon.Error); }
        Refresh();
    }

    /// <summary>Opens the selected profile's folder in the file manager.</summary>
    void Open_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Profile p) return;
        Directory.CreateDirectory(p.Folder);
        Platform.Current.OpenFolder(p.Folder);
    }
}
