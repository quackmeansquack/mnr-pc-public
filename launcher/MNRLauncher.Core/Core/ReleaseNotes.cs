using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>The little Markdown the release notes use, as pieces of text for the pages that show them.</summary>
public static class ReleaseNotes
{
    /// <summary>The notes as runs of text: bold or not, and whether each begins a new line. "- " becomes a bullet, a link its
    /// words; a "**" without its partner stays as it is.</summary>
    public static List<(string Text, bool Bold, bool NewLine)> Parse(string notes)
    {
        var o = new List<(string, bool, bool)>();
        bool first = true;
        foreach (var raw in notes.Replace("\r", "").Trim().Split('\n'))
        {
            var line = Regex.Replace(raw.TrimEnd(), @"\[([^\]]+)\]\([^)]+\)", "$1");
            line = Regex.Replace(line, @"^(\s*)[-*] ", "$1• ");
            bool heading = Regex.IsMatch(line, @"^#{1,6} "); if (heading) line = "**" + line.TrimStart('#').Trim() + "**";
            bool nl = !first; first = false;
            int at = 0;
            foreach (Match m in Regex.Matches(line, @"\*\*(.+?)\*\*"))
            {
                if (m.Index > at) { o.Add((line[at..m.Index], false, nl)); nl = false; }
                o.Add((m.Groups[1].Value, true, nl)); nl = false; at = m.Index + m.Length;
            }
            if (at < line.Length || nl) o.Add((line[at..], false, nl));
        }
        return o;
    }
}
