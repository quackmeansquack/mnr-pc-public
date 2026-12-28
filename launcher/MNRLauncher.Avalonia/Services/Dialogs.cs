using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform.Storage;

namespace MNRLauncher;

/// <summary>What pages call: <c>await Dialogs.Message(...)</c>, <c>if (!await Dialogs.Confirm(...)) return;</c>,
/// <c>var path = await Dialogs.OpenFolder(...)</c>. Forwards to <see cref="Current"/> (the real <see cref="AvaloniaDialogs"/>;
/// tests or --shot may swap in another IDialogs).</summary>
public static class Dialogs
{
    public static IDialogs Current { get; set; } = new AvaloniaDialogs();

    public static Task Message(string text, string title, DialogIcon icon = DialogIcon.None) => Current.Message(text, title, icon);
    public static Task<bool> Confirm(string text, string title, DialogIcon icon = DialogIcon.Question) => Current.Confirm(text, title, icon);
    public static Task<bool> ConfirmDanger(string text, string title, string action) => Current.ConfirmDanger(text, title, action);
    public static Task<string?> Ask(string title, string label, string initial = "", bool multiline = false) => Current.Ask(title, label, initial, multiline);
    public static Task<IReadOnlyList<string>> OpenFiles(string title, IEnumerable<(string name, string[] patterns)> filters, bool multiple = false) => Current.OpenFiles(title, filters, multiple);
    public static Task<string?> SaveFile(string title, string suggestedName, IEnumerable<(string name, string[] patterns)> filters) => Current.SaveFile(title, suggestedName, filters);
    public static Task<string?> OpenFolder(string title) => Current.OpenFolder(title);

    /// <summary>The window dialogs belong to: the main window (or the one given by <c>MainWindow.Current</c>).</summary>
    public static Window? Owner => (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
}

/// <summary>IDialogs for the launcher: message, question and text-input windows in the launcher's colours (modal over the
/// main window, centred on it; the WPF MessageBox and Prompt), and the system file / folder pickers
/// (StorageProvider: native dialogs, the XDG portal on Linux).</summary>
public sealed class AvaloniaDialogs : IDialogs
{
    /// <summary>(--shot) called with each message / question / input window once it is open, to take its picture.</summary>
    public static Action<Window>? Opened;

    public async Task Message(string text, string title, DialogIcon icon = DialogIcon.None) =>
        await Show(title, text, icon, null, false, [("OK", true, true)], false);

    public async Task<bool> Confirm(string text, string title, DialogIcon icon = DialogIcon.Question) =>
        (await Show(title, text, icon, null, false, [("Yes", true, true), ("No", false, false)], false)).ok;

    public async Task<bool> ConfirmDanger(string text, string title, string action) =>
        (await Show(title, text, DialogIcon.Warning, null, false, [(action, true, false), ("Cancel", false, true)], false)).ok;

    public async Task<string?> Ask(string title, string label, string initial = "", bool multiline = false)
    {
        var r = await Show(title, label, DialogIcon.None, initial, multiline, [("OK", true, true), ("Cancel", false, false)], true);
        return r.ok ? r.text.Trim() : null;
    }

    public async Task<IReadOnlyList<string>> OpenFiles(string title, IEnumerable<(string name, string[] patterns)> filters, bool multiple = false)
    {
        var sp = Storage(); if (sp == null) return [];
        var files = await sp.OpenFilePickerAsync(new FilePickerOpenOptions { Title = title, AllowMultiple = multiple, FileTypeFilter = Types(filters, true) });
        return files.Select(f => f.TryGetLocalPath()).Where(p => p != null).Select(p => p!).ToList();
    }

    public async Task<string?> SaveFile(string title, string suggestedName, IEnumerable<(string name, string[] patterns)> filters)
    {
        var sp = Storage(); if (sp == null) return null;
        var types = Types(filters, false);
        var f = await sp.SaveFilePickerAsync(new FilePickerSaveOptions
        {
            Title = title, SuggestedFileName = suggestedName, FileTypeChoices = types,
            DefaultExtension = types.FirstOrDefault()?.Patterns?.FirstOrDefault()?.TrimStart('*', '.'),
        });
        return f?.TryGetLocalPath();
    }

    public async Task<string?> OpenFolder(string title)
    {
        var sp = Storage(); if (sp == null) return null;
        var dirs = await sp.OpenFolderPickerAsync(new FolderPickerOpenOptions { Title = title, AllowMultiple = false });
        return dirs.Count > 0 ? dirs[0].TryGetLocalPath() : null;
    }

    static IStorageProvider? Storage() => Dialogs.Owner is { } w ? TopLevel.GetTopLevel(w)?.StorageProvider : null;

    /// <summary>(name, "*.pkg") pairs as picker filters; patterns are matched case-sensitively on Linux, so each also
    /// gets its upper-case form; an "All files" entry follows (open) as WPF's filter strings had it.</summary>
    static List<FilePickerFileType> Types(IEnumerable<(string name, string[] patterns)> filters, bool withAll)
    {
        var list = filters.Select(f => new FilePickerFileType(f.name) { Patterns = f.patterns.SelectMany(p => new[] { p, p.ToUpperInvariant() }).Distinct().ToList() }).ToList();
        if (withAll) list.Add(FilePickerFileTypes.All);
        return list;
    }

    // ---------------------------------------------------------------------------------------------- the small windows

    static (string glyph, string brush) Glyph(DialogIcon i) => i switch
    {
        DialogIcon.Information => ("i", "Accent"),
        DialogIcon.Question => ("?", "Accent"),
        DialogIcon.Warning => ("!", "Warn"),
        DialogIcon.Error => ("×", "Warn"),
        _ => ("", ""),
    };

    /// <summary>One window for all three kinds: text (+ an input box when asked), a row of buttons (label, is the OK
    /// result, is the default). Returns which kind of button was used and the input box's text.</summary>
    async Task<(bool ok, string text)> Show(string title, string text, DialogIcon icon, string? initial, bool multiline,
                                            (string label, bool ok, bool isDefault)[] buttons, bool input)
    {
        var owner = Dialogs.Owner;
        bool result = false;
        TextBox? box = null;
        var body = new StackPanel { Spacing = 10, VerticalAlignment = VerticalAlignment.Center };
        body.Children.Add(new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, MaxWidth = 440, Foreground = Res("Text") });
        if (input)
        {
            box = new TextBox
            {
                Text = initial, AcceptsReturn = multiline, TextWrapping = multiline ? TextWrapping.Wrap : TextWrapping.NoWrap,
                Height = multiline ? 90 : double.NaN, MinWidth = 380,
            };
            body.Children.Add(box);
        }

        var row = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, Spacing = 8, Margin = new Thickness(0, 18, 0, 0) };
        var win = new Window
        {
            Title = title, SizeToContent = SizeToContent.WidthAndHeight, CanResize = false, ShowInTaskbar = false,
            WindowStartupLocation = owner != null ? WindowStartupLocation.CenterOwner : WindowStartupLocation.CenterScreen,
            Background = Res("Bg"), Foreground = Res("Text"), MinWidth = 340, MaxWidth = 560,
        };
        foreach (var (label, ok, isDefault) in buttons)
        {
            var b = new Button { Content = label, MinWidth = 84, HorizontalContentAlignment = HorizontalAlignment.Center, Margin = new Thickness(0) };
            if (isDefault && ok) b.Classes.Add("primary"); else if (ok) b.Classes.Add("danger");   // (Enter means Cancel for a dangerous one)
            b.Click += (_, _) => { result = ok; win.Close(); };
            row.Children.Add(b);
        }
        var (glyph, brush) = Glyph(icon);
        var content = new DockPanel { Margin = new Thickness(22, 20, 22, 18) };
        DockPanel.SetDock(row, Dock.Bottom);
        content.Children.Add(row);
        if (glyph.Length > 0)
        {
            var badge = new Border
            {
                Width = 36, Height = 36, CornerRadius = new CornerRadius(18), Margin = new Thickness(0, 0, 16, 0), VerticalAlignment = VerticalAlignment.Top,
                Background = Res(brush), Child = new TextBlock { Text = glyph, FontSize = 20, FontWeight = FontWeight.Bold, Foreground = Res("OnAccent"), HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center },
            };
            DockPanel.SetDock(badge, Dock.Left);
            content.Children.Add(badge);
        }
        content.Children.Add(body);
        win.Content = content;
        win.KeyDown += (_, e) =>
        {
            if (e.Key == Key.Escape) { result = false; win.Close(); e.Handled = true; }
            else if (e.Key == Key.Enter && !(multiline && box != null)) { result = buttons.First(b => b.isDefault).ok; win.Close(); e.Handled = true; }
        };
        win.Opened += (_, _) => { if (box != null) { box.Focus(); box.SelectAll(); } Opened?.Invoke(win); };

        if (owner != null) await win.ShowDialog(owner);
        else
        {
            var tcs = new TaskCompletionSource();
            win.Closed += (_, _) => tcs.TrySetResult();
            win.Show();
            await tcs.Task;
        }
        return (result, box?.Text ?? "");
    }

    static IBrush Res(string key) =>
        Application.Current!.TryGetResource(key, Application.Current.ActualThemeVariant, out var r) && r is IBrush b ? b : Brushes.Gray;
}
