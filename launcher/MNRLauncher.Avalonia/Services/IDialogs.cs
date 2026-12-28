namespace MNRLauncher;

/// <summary>The dialogs the pages need, replacing WPF's MessageBox, Microsoft.Win32.OpenFileDialog / SaveFileDialog /
/// OpenFolderDialog and the Prompt window. Avalonia's dialogs are asynchronous, so every handler that asked
/// "if (MessageBox.Show(...) != Yes) return;" becomes "if (!await Dialogs.Confirm(...)) return;".
///
/// Implementation (work item 5.3a): message/confirm/ask are small windows in the launcher's style shown with
/// ShowDialog(owner); the pickers are TopLevel.StorageProvider (OpenFilePickerAsync / SaveFilePickerAsync /
/// OpenFolderPickerAsync - the portal's native dialog on Linux) returning IStorageItem.TryGetLocalPath().</summary>
public interface IDialogs
{
    Task Message(string text, string title, DialogIcon icon = DialogIcon.None);

    /// <summary>Yes/No (or OK/Cancel) question; true for Yes.</summary>
    Task<bool> Confirm(string text, string title, DialogIcon icon = DialogIcon.Question);

    /// <summary>Asks before something that can't be undone: the button says what it does (<paramref name="action"/>, "Delete") and
    /// isn't the bright one, and Enter cancels. True when the player pressed it.</summary>
    Task<bool> ConfirmDanger(string text, string title, string action);

    /// <summary>The WPF Prompt.Ask: a text box; the trimmed text, or null when cancelled.</summary>
    Task<string?> Ask(string title, string label, string initial = "", bool multiline = false);

    /// <param name="filters">(name, patterns) pairs, e.g. ("PS3 packages", ["*.pkg"]); an "All files" entry is added.</param>
    Task<IReadOnlyList<string>> OpenFiles(string title, IEnumerable<(string name, string[] patterns)> filters, bool multiple = false);
    Task<string?> SaveFile(string title, string suggestedName, IEnumerable<(string name, string[] patterns)> filters);
    Task<string?> OpenFolder(string title);
}

public enum DialogIcon { None, Information, Question, Warning, Error }
