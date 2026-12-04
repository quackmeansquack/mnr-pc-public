using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

/// <summary>Case-insensitive file access for PS3 names on a case-sensitive file system (PORTING_LAUNCHER.md 1.1).
///
/// Windows ignores case; Linux does not, in .NET's search patterns ("*.CMD" skips "x.cmd") nor in File.Exists. The game
/// itself resolves every path it opens case-insensitively (host.c fs_ci_resolve) and creates new files in the spelling
/// it was asked for, so a creation the game wrote can be "00001661_WildDuck.sav" next to the launcher's ".SAV" and
/// folders may be "Data/Local" or "DATA/LOCAL". The launcher therefore finds PS3 files through these helpers, the way
/// the game does: ASCII-insensitive, component by component, the exact spelling first. On Windows they do nothing.</summary>
public static class PathCase
{
    /// <summary>True when the platform's file system tells "A" from "a" (Linux).</summary>
    public static bool CaseSensitive => Plat.Current.PathComparison == StringComparison.Ordinal;

    /// <summary>The characters a file or folder name made by the launcher (a creation, a mod, a profile) can't hold: Windows'
    /// set on every OS, so what is made on one system has a name the other can store too (the same install folder can be
    /// used from both). Path.GetInvalidFileNameChars() is only "/" and NUL on Linux.</summary>
    public static readonly char[] InvalidFileNameChars = Enumerable.Range(0, 32).Select(i => (char)i).Concat("\"<>|:*?\\/").ToArray();

    /// <summary>Options for Directory.GetFiles/EnumerateFiles: names match patterns regardless of case.</summary>
    public static EnumerationOptions Any(bool recurse = false) => new()
    {
        MatchCasing = MatchCasing.CaseInsensitive,
        RecurseSubdirectories = recurse,
        AttributesToSkip = 0,
        IgnoreInaccessible = true,
        ReturnSpecialDirectories = false,
    };

    /// <summary>The files of <paramref name="dir"/> matching <paramref name="pattern"/> ignoring case ("*.CMD" finds
    /// "x.cmd"); none when the folder (in any spelling) doesn't exist.</summary>
    public static string[] Files(string dir, string pattern = "*", bool recurse = false)
    {
        dir = Resolve(dir);
        return Directory.Exists(dir) ? Directory.GetFiles(dir, pattern, Any(recurse)) : Array.Empty<string>();
    }

    /// <summary>The path with each existing component in the spelling on disk (the exact path if it exists; else the
    /// deepest existing folder, then each further component matched ignoring case; a component with no match, and
    /// everything after it, keeps the caller's spelling). Use it before creating a file or folder, so an existing
    /// "Data" is reused instead of making a second "DATA"; and before reading or deleting a PS3 file.</summary>
    public static string Resolve(string path)
    {
        if (!CaseSensitive || path.Length == 0 || File.Exists(path) || Directory.Exists(path)) return path;
        try
        {
            var full = Path.GetFullPath(path);
            var root = Path.GetPathRoot(full) ?? "/";
            var cur = root;
            var parts = full[root.Length..].Split(Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries);
            for (int i = 0; i < parts.Length; i++)
            {
                var next = Path.Combine(cur, parts[i]);
                if (File.Exists(next) || Directory.Exists(next)) { cur = next; continue; }
                string? hit = null;
                if (Directory.Exists(cur))
                    foreach (var e in Directory.EnumerateFileSystemEntries(cur))
                    {
                        var n = Path.GetFileName(e);
                        if (string.Equals(n, parts[i], StringComparison.OrdinalIgnoreCase) && (hit == null || string.CompareOrdinal(n, hit) < 0)) hit = n;
                    }
                if (hit == null) { cur = Path.Combine(cur, string.Join(Path.DirectorySeparatorChar, parts[i..])); break; }
                cur = Path.Combine(cur, hit);
            }
            return cur;
        }
        catch (Exception) { return path; }
    }

    /// <summary>File.Exists, ignoring case.</summary>
    public static bool FileExists(string path) => File.Exists(Resolve(path));

    /// <summary>Directory.Exists, ignoring case.</summary>
    public static bool DirExists(string path) => Directory.Exists(Resolve(path));

    /// <summary>Creates the folder, reusing an existing one that differs only in case; returns its path.</summary>
    public static string CreateDir(string path)
    {
        var p = Resolve(path);
        Directory.CreateDirectory(p);
        return p;
    }

    /// <summary>Deletes the file (in any spelling) if it exists.</summary>
    public static void DeleteFile(string path)
    {
        var p = Resolve(path);
        if (File.Exists(p)) File.Delete(p);
    }

    /// <summary>Whether <paramref name="path"/> is inside <paramref name="dir"/> (both made absolute), by the file
    /// system's own comparison: the "no ../ escapes" check of archive extraction. On Linux "MODS/x" is not inside "mods/x".</summary>
    public static bool IsInside(string path, string dir)
    {
        var d = Path.GetFullPath(dir).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
        return Path.GetFullPath(path).StartsWith(d, Plat.Current.PathComparison);
    }

    /// <summary>The entry of <paramref name="dir"/> named <paramref name="name"/> ignoring case (a folder or file), as it
    /// is spelled on disk, or <c>Path.Combine(dir, name)</c> when there is none.</summary>
    public static string Child(string dir, string name) => Resolve(Path.Combine(dir, name));
}
