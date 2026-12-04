using System.Text;

namespace MNRLauncher.Core;

/// <summary>A managed replacement for GetPrivateProfileString / WritePrivateProfileString, on Windows and Linux.
///
/// It reads and edits the INI text the same way the game's own portable reader does (re/recomp/pcsettings.c), so the
/// launcher and the game always agree on what a file says:
/// <list type="bullet">
///   <item>a line is trimmed of spaces, tabs and '\r'; empty lines and lines starting with ';' are left alone;</item>
///   <item>"[name]" starts a section; "key=value" is a key (key and value trimmed, one pair of matching '"' or '\''
///         around the value removed); any other line is left alone;</item>
///   <item>section and key names compare case-insensitively (ASCII); the first matching key wins, also when a
///         section appears more than once;</item>
///   <item>a write only touches the key's own line (keeping its line ending), or adds "key=value" after the last key
///         (or header) of the section, or adds "[section]" and the key at the end of the file. Comments, blank lines,
///         unknown lines and the order of everything else stay exactly as they were.</item>
/// </list>
/// Additions over the game's writer, as Windows has them: <see cref="Set"/> with a null value deletes the key's line,
/// <see cref="RemoveSection"/> deletes a section. New lines use the file's own line ending (CRLF when the file has
/// any, else LF; a new file gets <see cref="NewFileLineEnding"/>).
///
/// Every call reads the file afresh (the game changes pc_settings.ini while it runs: F8 picks the next microphone, - and
/// = the volume); a write goes through "&lt;file&gt;.tmp" and a rename, like the game's, so a crash never leaves half a
/// file. The pure text functions (<see cref="Find"/>, <see cref="Edit"/>) are public for tests.</summary>
public sealed class IniFile
{
    public string Path { get; }
    public Encoding Encoding { get; }
    /// <summary>Line ending for a file that doesn't exist yet (or has a single line).</summary>
    public string NewFileLineEnding { get; init; } = Environment.NewLine;

    /// <param name="encoding">The game's encoding for the file: on Windows the ANSI code page (the game uses the
    /// ...A profile functions), on Linux UTF-8 (see IPlatform.IniEncoding). Default: UTF-8 without a BOM.</param>
    public IniFile(string path, Encoding? encoding = null)
    {
        Path = path;
        Encoding = encoding ?? new UTF8Encoding(false);
    }

    static readonly object WriteLock = new();   // one writer at a time in this process

    /// <summary>The key's value, or <paramref name="def"/> when the file, the section or the key is missing.</summary>
    public string Get(string section, string key, string def = "")
    {
        var text = ReadOrNull();
        return text != null && Find(text, section, key) is string v ? v : def;
    }

    /// <summary>The key as an integer, read as the game reads it (pcs_get_int: strtol): missing or empty gives
    /// <paramref name="def"/>; leading digits are used ("12abc" is 12); no digits at all gives 0.</summary>
    public int GetInt(string section, string key, int def)
    {
        var v = Get(section, key, "");
        return v.Length == 0 ? def : StrToL(v);
    }

    /// <summary>Sets key=value in section (null deletes the key). Returns false when the file couldn't be written.</summary>
    public bool Set(string section, string key, string? value)
    {
        lock (WriteLock)
        {
            var text = ReadOrNull();
            if (text == null && value == null) return true;
            var edited = Edit(text ?? "", section, key, value, NewFileLineEnding);
            if (text != null && edited == text) return true;
            return WriteAtomically(edited);
        }
    }

    /// <summary>Deletes every "[section]" with that name and the lines under it, up to the next section header.</summary>
    public bool RemoveSection(string section)
    {
        lock (WriteLock)
        {
            var text = ReadOrNull();
            if (text == null) return true;
            var edited = RemoveSectionIn(text, section);
            return edited == text || WriteAtomically(edited);
        }
    }

    /// <summary>The sections' names in file order (each once) - for diagnostics and tests.</summary>
    public IReadOnlyList<string> Sections()
    {
        var list = new List<string>();
        var text = ReadOrNull();
        if (text == null) return list;
        foreach (var l in Lines(text))
            if (Parse(text, l, out var name, out _) == LineKind.Section && !list.Any(s => NameIs(s, name))) list.Add(name);
        return list;
    }

    string? ReadOrNull()
    {
        try { return File.Exists(Path) ? File.ReadAllText(Path, Encoding) : null; }
        catch (IOException) { return null; }   // (the game is replacing it this instant: as if missing, like a failed fopen)
        catch (UnauthorizedAccessException) { return null; }
    }

    bool WriteAtomically(string text)
    {
        var tmp = Path + ".tmp";
        try
        {
            var dir = System.IO.Path.GetDirectoryName(System.IO.Path.GetFullPath(Path));
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            File.WriteAllText(tmp, text, Encoding is UTF8Encoding ? new UTF8Encoding(false) : Encoding);   // never a BOM: the game's reader doesn't skip one
            File.Move(tmp, Path, true);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            try { File.Delete(tmp); } catch (Exception) { }
            return false;
        }
    }

    // ------------------------------------------------------------------------------------------------- text level

    enum LineKind { Other, Section, Key }

    /// <summary>A line of the text: [From, To) without its '\n'; Next is where the following line starts.</summary>
    readonly record struct Line(int From, int To, int Next);

    static IEnumerable<Line> Lines(string text)
    {
        for (int i = 0; i < text.Length;)
        {
            int nl = text.IndexOf('\n', i);
            int to = nl < 0 ? text.Length : nl, next = nl < 0 ? text.Length : nl + 1;
            yield return new Line(i, to, next);
            i = next;
        }
    }

    static bool IsBlank(char c) => c == ' ' || c == '\t' || c == '\r';

    /// <summary>pcsettings.c parse_line: a section header (name), a key (name, value) or anything else.</summary>
    static LineKind Parse(string text, Line l, out string name, out string value)
    {
        name = value = "";
        int s = l.From, e = l.To;
        while (s < e && IsBlank(text[s])) s++;
        while (e > s && IsBlank(text[e - 1])) e--;
        if (s == e || text[s] == ';') return LineKind.Other;
        if (text[s] == '[')
        {
            int c = text.IndexOf(']', s, e - s);
            if (c < 0) return LineKind.Other;
            name = Trim(text, s + 1, c);
            return LineKind.Section;
        }
        int eq = text.IndexOf('=', s, e - s);
        if (eq < 0) return LineKind.Other;
        name = Trim(text, s, eq);
        int vs = eq + 1, ve = e;
        while (vs < ve && IsBlank(text[vs])) vs++;
        while (ve > vs && IsBlank(text[ve - 1])) ve--;
        if (ve - vs >= 2 && ((text[vs] == '"' && text[ve - 1] == '"') || (text[vs] == '\'' && text[ve - 1] == '\''))) { vs++; ve--; }
        value = text[vs..ve];
        return LineKind.Key;
    }

    static string Trim(string text, int s, int e)
    {
        while (s < e && IsBlank(text[s])) s++;
        while (e > s && IsBlank(text[e - 1])) e--;
        return text[s..e];
    }

    /// <summary>ASCII case-insensitive, as the game's plat_strnicmp (and Windows for ASCII names).</summary>
    static bool NameIs(string a, string b) => string.Equals(a, b, StringComparison.OrdinalIgnoreCase);

    /// <summary>The key's value in the INI text, or null.</summary>
    public static string? Find(string text, string section, string key)
    {
        bool inSection = false;
        foreach (var l in Lines(text))
        {
            var k = Parse(text, l, out var name, out var value);
            if (k == LineKind.Section) inSection = NameIs(name, section);
            else if (k == LineKind.Key && inSection && NameIs(name, key)) return value;
        }
        return null;
    }

    /// <summary>The text with key=value set in section (null value: the key's line removed). Pure; see the class
    /// summary for where lines go.</summary>
    public static string Edit(string text, string section, string key, string? value, string newFileLineEnding = "\n")
    {
        bool inSection = false;
        int secEnd = -1;   // after the section's last key (or its header); -1: no such section
        foreach (var l in Lines(text))
        {
            var k = Parse(text, l, out var name, out _);
            if (k == LineKind.Section) inSection = NameIs(name, section);
            else if (k == LineKind.Key && inSection && NameIs(name, key))
            {
                if (value == null) return text.Remove(l.From, l.Next - l.From);
                var ending = text[l.To..l.Next];             // "\n", or "" on a last line without one
                bool crlf = l.To > l.From && text[l.To - 1] == '\r' && ending.Length > 0;
                return string.Concat(text.AsSpan(0, l.From), $"{key}={value}", crlf ? "\r\n" : ending, text.AsSpan(l.Next));
            }
            if (inSection && k != LineKind.Other) secEnd = l.Next;
        }
        if (value == null) return text;
        var nl = text.Contains("\r\n") ? "\r\n" : text.Contains('\n') ? "\n" : newFileLineEnding;
        if (secEnd >= 0)
        {
            var before = text[..secEnd];
            var sep = before.Length > 0 && !before.EndsWith('\n') ? nl : "";
            return before + sep + $"{key}={value}{nl}" + text[secEnd..];
        }
        var lead = text.Length > 0 && !text.EndsWith('\n') ? nl : "";
        return text + lead + $"[{section}]{nl}{key}={value}{nl}";
    }

    /// <summary>The text without any "[section]" of that name and the lines under it.</summary>
    public static string RemoveSectionIn(string text, string section)
    {
        var sb = new StringBuilder(text.Length);
        bool drop = false;
        foreach (var l in Lines(text))
        {
            if (Parse(text, l, out var name, out _) == LineKind.Section) drop = NameIs(name, section);
            if (!drop) sb.Append(text, l.From, l.Next - l.From);
        }
        return sb.ToString();
    }

    /// <summary>C strtol(v, NULL, 10) clamped to int, as pcs_get_int reads a number.</summary>
    public static int StrToL(string v)
    {
        int i = 0;
        while (i < v.Length && (v[i] == ' ' || (v[i] >= '\t' && v[i] <= '\r'))) i++;
        bool neg = false;
        if (i < v.Length && (v[i] == '+' || v[i] == '-')) { neg = v[i] == '-'; i++; }
        long n = 0;
        for (; i < v.Length && v[i] >= '0' && v[i] <= '9'; i++) { n = n * 10 + (v[i] - '0'); if (n > 1L << 32) n = 1L << 32; }
        if (neg) n = -n;
        return (int)Math.Clamp(n, int.MinValue, int.MaxValue);
    }
}
