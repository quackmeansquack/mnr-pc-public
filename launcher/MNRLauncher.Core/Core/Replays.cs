using System.Buffers.Binary;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>The races the game recorded (re/recomp/replay.h writes them to the replays folder and keeps the last few). A replay
/// the player saves moves to replays/saved, which the game leaves alone. The viewer is a page of the launcher (launcher/editor,
/// replay.html) behind the track editor's server.</summary>
public static class Replays
{
    public const string Ext = ".mnrreplay";
    public static string Folder => Path.Combine(Paths.Root, "replays");
    static string SavedFolder => Path.Combine(Folder, "saved");

    public sealed record Racer(string Name, int Type, int Place, double Time, double Best, bool Finished);
    public sealed record Item(string File, bool Saved, string Name, string Track, uint TrackId, string Date, double Length, int RaceType, bool Online, bool Extreme, long Size, List<Racer> Racers);

    static readonly Dictionary<string, (long size, DateTime at, Item item)> known = [];

    /// <summary>Every replay, the newest first.</summary>
    public static List<Item> List()
    {
        var l = new List<Item>();
        foreach (var (dir, saved) in new[] { (Folder, false), (SavedFolder, true) })
        {
            if (!Directory.Exists(dir)) continue;
            foreach (var f in Directory.GetFiles(dir, "*" + Ext))
                try
                {
                    var i = new FileInfo(f); Item item;
                    lock (known) if (known.TryGetValue(f, out var k) && k.size == i.Length && k.at == i.LastWriteTimeUtc) { l.Add(k.item); continue; }
                    item = Read(f, saved); lock (known) known[f] = (i.Length, i.LastWriteTimeUtc, item); l.Add(item);
                }
                catch (Exception) { /* not a replay, or cut short */ }
        }
        return l.OrderByDescending(i => i.Date, StringComparer.Ordinal).ToList();
    }

    /// <summary>The parts of a replay file: name, place of the data and its size.</summary>
    public static List<(string tag, long at, int size)> Parts(Stream s)
    {
        var l = new List<(string, long, int)>(); var h = new byte[8]; s.Position = 0; s.ReadExactly(h);
        if (Encoding.ASCII.GetString(h, 0, 4) != "MNRP" || h[4] != 1) throw new InvalidDataException("That is not a replay this launcher can show.");
        for (long o = 8; o + 8 <= s.Length;)
        {
            s.Position = o; s.ReadExactly(h); int n = BinaryPrimitives.ReadInt32LittleEndian(h.AsSpan(4)); if (n < 0 || o + 8 + n > s.Length) break;
            l.Add((Encoding.ASCII.GetString(h, 0, 4), o + 8, n)); o += 8 + n;
        }
        return l;
    }

    static Item Read(string file, bool saved)
    {
        using var s = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete); var parts = Parts(s);
        byte[] Part((string tag, long at, int size) p) { var b = new byte[p.size]; s.Position = p.at; s.ReadExactly(b); return b; }
        var info = JsonDocument.Parse(Part(parts.Last(p => p.tag == "INFO"))).RootElement; var names = new Dictionary<int, string>();
        foreach (var p in parts.Where(p => p.tag == "RACR")) { var r = JsonDocument.Parse(Clean(Part(p))).RootElement; names[r.GetProperty("slot").GetInt32()] = r.GetProperty("name").GetString() ?? ""; }
        var racers = info.GetProperty("racers").EnumerateArray().Select(r => new Racer(names.GetValueOrDefault(r.GetProperty("slot").GetInt32(), ""), r.GetProperty("type").GetInt32(), r.GetProperty("place").GetInt32(),
            r.GetProperty("time").GetDouble(), r.GetProperty("best").GetDouble(), r.GetProperty("finished").GetBoolean())).OrderBy(r => r.Place).ToList();
        var track = ""; var cmd = parts.FirstOrDefault(p => p.tag == "TCMD");
        if (cmd.size > 0) try { track = Encoding.UTF8.GetString(Encoding.Latin1.GetBytes(CreationDownload.NameInCmd(Part(cmd)))); } catch (Exception) { }
        if (track.Length == 0) { track = Path.GetFileNameWithoutExtension((info.GetProperty("file").GetString() ?? "").Replace('\\', '/').Split('/').Last()); if (track.Length > 9 && track[8] == '_') track = track[9..]; }
        if (Regex.IsMatch(track, @"^T\d+_")) track = Plain(track);
        var stem = Path.GetFileNameWithoutExtension(file);
        return new Item(Path.GetFileName(file), saved, saved && !stem.StartsWith("race_", StringComparison.Ordinal) ? stem : "", track, info.GetProperty("track").GetUInt32(), info.GetProperty("date").GetString() ?? "", info.GetProperty("length").GetDouble(),
            info.GetProperty("type").GetInt32(), info.GetProperty("online").GetBoolean(), info.GetProperty("extreme").GetBoolean(), s.Length, racers);
    }
    /// <summary>"T1_DriftParadise" becomes "Drift Paradise" (the game's own tracks only have a file name).</summary>
    public static string Plain(string file) => Regex.Replace(Regex.Replace(file, @"^T\d+_", ""), "([a-z])([A-Z0-9])", "$1 $2").Replace('_', ' ');
    /// <summary>Names come from the game as they are: anything that isn't UTF-8 is replaced.</summary>
    static string Clean(byte[] b) => Encoding.UTF8.GetString(b);

    /// <summary>The file of a replay by its name; null if there is none.</summary>
    public static string? Find(string name)
    {
        // (the player's own newest race, for the track editor's test karts; saved ones may be a friend's)
        if (name is "newest" or "fullest")
        {
            var own = List().Where(i => i.Racers.Any(r => r.Type == 1)).OrderBy(i => i.Saved);
            return (name == "newest" ? own : own.OrderByDescending(i => i.Racers.Count())).FirstOrDefault() is { } f ? Find(f.File) : null;
        }
        if (name != Path.GetFileName(name) || !name.EndsWith(Ext, StringComparison.OrdinalIgnoreCase)) return null;
        return new[] { Path.Combine(SavedFolder, name), Path.Combine(Folder, name) }.FirstOrDefault(File.Exists);
    }

    /// <summary>Keeps a replay, under a name of the player's or the one it has. Returns the new file name.</summary>
    public static string Save(string name, string? title)
    {
        var f = Find(name) ?? throw new IOException("That replay is gone. The game keeps the last few races; save the ones you like.");
        var stem = Regex.Replace(title ?? "", @"[<>:""/\\|?*\x00-\x1f]", "").Trim().TrimEnd('.'); if (stem.Length > 80) stem = stem[..80].Trim(); if (stem.Length == 0) stem = Path.GetFileNameWithoutExtension(f);
        if (Regex.IsMatch(stem, @"^(con|prn|aux|nul|com\d|lpt\d)$", RegexOptions.IgnoreCase)) stem = "_" + stem;
        Directory.CreateDirectory(SavedFolder); var to = Path.Combine(SavedFolder, stem + Ext);
        if (Path.GetFullPath(to) == Path.GetFullPath(f)) return name;
        for (int i = 2; File.Exists(to) && !string.Equals(to, f, StringComparison.OrdinalIgnoreCase); i++) to = Path.Combine(SavedFolder, $"{stem} ({i}){Ext}");
        File.Move(f, to); return Path.GetFileName(to);
    }
    public static void Delete(string name) { if (Find(name) is { } f) File.Delete(f); }
    /// <summary>Adds a replay file from somewhere else (a friend's). Returns its name here.</summary>
    public static string Import(string from)
    {
        using (var s = File.OpenRead(from)) if (!Parts(s).Any(p => p.tag == "INFO")) throw new InvalidDataException("That replay is not complete.");
        Directory.CreateDirectory(SavedFolder); var stem = Path.GetFileNameWithoutExtension(from); var to = Path.Combine(SavedFolder, stem + Ext);
        for (int i = 2; File.Exists(to); i++) to = Path.Combine(SavedFolder, $"{stem} ({i}){Ext}");
        File.Copy(from, to); return Path.GetFileName(to);
    }
}
