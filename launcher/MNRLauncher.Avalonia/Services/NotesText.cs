using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Media;
using MNRLauncher.Core;

namespace MNRLauncher.Services;

/// <summary>Shows release notes (GitHub's Markdown, the little of it they use) in a TextBlock: bold, "- " lists.</summary>
public static class NotesText
{
    /// <summary>Fills the block with an optional first line and the notes.</summary>
    public static void Show(TextBlock block, string notes, string first = "")
    {
        block.Text = null;
        var inlines = block.Inlines ??= new InlineCollection();
        inlines.Clear();
        if (first.Length > 0) { inlines.Add(new Run(first)); if (notes.Length > 0) { inlines.Add(new LineBreak()); inlines.Add(new LineBreak()); } }
        foreach (var (text, bold, newLine) in ReleaseNotes.Parse(notes))
        {
            if (newLine) inlines.Add(new LineBreak());
            if (text.Length > 0) inlines.Add(bold ? new Run(text) { FontWeight = FontWeight.SemiBold } : new Run(text));
        }
    }
}
