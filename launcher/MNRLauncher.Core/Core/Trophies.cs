using System.Buffers.Binary;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>One trophy from the pack: its id, grade (P platinum, G gold, S silver, B bronze) and texts.</summary>
public record TrophyInfo(int Id, char Grade, bool Hidden, int ParentId, string Name, string Detail)
{
    public string GradeName => Grade switch { 'P' => "Platinum", 'G' => "Gold", 'S' => "Silver", _ => "Bronze" };
}

/// <summary>
/// The player's own trophy pack, read at run time from extracted/PS3_GAME/TROPDIR/&lt;NPCOMMID&gt;/TROPHY.TRP (nothing is
/// shipped with the launcher). TRP layout: big-endian header (magic DCA24D00, version, file size u64, entry count,
/// entry size) and 64-byte entries from 0x40 (name[32], offset u64, size u64). TROP.SFM is XML with each trophy's
/// grade, hidden flag, name and description; TROPnnn.PNG are the icons. The game (re/recomp/trophy.c) reads the same file.
/// </summary>
public sealed class TrophyPack
{
    public const uint Magic = 0xDCA24D00;
    readonly byte[] data;
    readonly Dictionary<string, (long Off, long Size)> files;

    public string NpCommId { get; private set; } = "";
    public string Title { get; private set; } = "";
    public string TitleDetail { get; private set; } = "";
    public IReadOnlyList<TrophyInfo> Trophies { get; private set; } = [];
    public IReadOnlyCollection<string> FileNames => files.Keys;

    TrophyPack(byte[] data, Dictionary<string, (long, long)> files) { this.data = data; this.files = files; }

    /// <summary>The first TROPDIR/*/TROPHY.TRP under the game folder (extracted/PS3_GAME), or null.</summary>
    public static string? Find(string gameData)
    {
        var dir = PathCase.Resolve(Path.Combine(gameData, "TROPDIR"));
        if (!Directory.Exists(dir)) return null;
        foreach (var d in Directory.GetDirectories(dir).OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
        {
            var f = PathCase.Resolve(Path.Combine(d, "TROPHY.TRP"));
            if (File.Exists(f)) return f;
        }
        return null;
    }

    /// <summary>Reads the player's pack (null when there is none or it can't be read).</summary>
    public static TrophyPack? Load(string? path = null)
    {
        path ??= Find(Paths.GameData);
        if (path == null || !File.Exists(path)) return null;
        try { return Parse(File.ReadAllBytes(path)); } catch (InvalidDataException) { return null; } catch (IOException) { return null; }
    }

    /// <summary>Parses a TRP archive; throws InvalidDataException when it isn't one.</summary>
    public static TrophyPack Parse(byte[] data)
    {
        if (data.Length < 0x40 || BinaryPrimitives.ReadUInt32BigEndian(data) != Magic) throw new InvalidDataException("not a trophy pack (TRP)");
        uint count = BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(16)), esz = BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(20));
        if (esz < 48 || count > 4096) throw new InvalidDataException("bad TRP header");
        var files = new Dictionary<string, (long, long)>(StringComparer.OrdinalIgnoreCase);
        for (long i = 0; i < count; i++)
        {
            long at = 0x40 + i * esz;
            if (at + 48 > data.Length) break;
            var e = data.AsSpan((int)at, 48);
            int nl = e[..32].IndexOf((byte)0); if (nl < 0) nl = 32;
            var name = Encoding.ASCII.GetString(e[..nl]);
            long off = (long)BinaryPrimitives.ReadUInt64BigEndian(e[32..]), size = (long)BinaryPrimitives.ReadUInt64BigEndian(e[40..]);
            if (off < 0 || size < 0 || off > data.Length || size > data.Length - off) continue;
            files[name] = (off, size);
        }
        var p = new TrophyPack(data, files);
        var xml = p.Entry("TROP.SFM") ?? p.Entry("TROPCONF.SFM");
        if (xml != null) p.ParseSfm(Encoding.UTF8.GetString(xml));
        return p;
    }

    /// <summary>A file of the pack (TROP.SFM, TROP001.PNG ...), or null.</summary>
    public byte[]? Entry(string name) => files.TryGetValue(name, out var f) ? data.AsSpan((int)f.Off, (int)f.Size).ToArray() : null;

    /// <summary>A trophy's icon (PNG bytes), or null.</summary>
    public byte[]? Icon(int id) => Entry($"TROP{id:000}.PNG");

    /// <summary>The game's icon (ICON0.PNG), or null.</summary>
    public byte[]? GameIcon => Entry("ICON0.PNG");

    static string Attr(string attrs, string name) { var m = Regex.Match(attrs, name + "=\"([^\"]*)\""); return m.Success ? m.Groups[1].Value : ""; }
    static string Elem(string body, string name) { var m = Regex.Match(body, $"<{name}>(.*?)</{name}>", RegexOptions.Singleline); return m.Success ? Unescape(m.Groups[1].Value.Trim()) : ""; }
    static string Unescape(string s) => s.Replace("&lt;", "<").Replace("&gt;", ">").Replace("&quot;", "\"").Replace("&apos;", "'").Replace("&amp;", "&");

    void ParseSfm(string x)
    {
        NpCommId = Elem(x, "npcommid");
        Title = Elem(x, "title-name");
        TitleDetail = Elem(x, "title-detail");
        var list = new List<TrophyInfo>();
        // TROPCONF.SFM has self-closing <trophy .../> without texts: read those too
        foreach (Match m in Regex.Matches(x, @"<trophy\s([^>]*?)(/>|>(.*?)</trophy>)", RegexOptions.Singleline))
        {
            var a = m.Groups[1].Value; var body = m.Groups[3].Value;
            if (!int.TryParse(Attr(a, "id"), out var id)) continue;
            var t = Attr(a, "ttype");
            int.TryParse(Attr(a, "pid"), out var pid);
            var name = Elem(body, "name");
            list.Add(new TrophyInfo(id, t.Length > 0 ? t[0] : 'B', Attr(a, "hidden") == "yes", pid, name.Length > 0 ? name : $"Trophy {id}", Elem(body, "detail")));
        }
        Trophies = list.OrderBy(t => t.Id).ToList();
    }
}

/// <summary>
/// The unlocks the game wrote for one save profile: &lt;profile folder&gt;/trophies.json,
/// {"npcommid": "...", "unlocked": [{"id": 2, "time": 1765623600}, ...]} (time: Unix seconds, UTC).
/// </summary>
public static class TrophyState
{
    public const string FileName = "trophies.json";

    public static string PathFor(Profile p) => Path.Combine(p.Folder, FileName);

    /// <summary>Unlock times by trophy id; empty when the file is missing or unreadable.</summary>
    public static Dictionary<int, DateTimeOffset> Read(string path)
    {
        var r = new Dictionary<int, DateTimeOffset>();
        if (!System.IO.File.Exists(path)) return r;
        try { return Parse(System.IO.File.ReadAllText(path)); } catch (IOException) { return r; }
    }

    public static Dictionary<int, DateTimeOffset> Parse(string json)
    {
        var r = new Dictionary<int, DateTimeOffset>();
        try
        {
            using var doc = JsonDocument.Parse(json);
            if (!doc.RootElement.TryGetProperty("unlocked", out var arr) || arr.ValueKind != JsonValueKind.Array) return r;
            foreach (var e in arr.EnumerateArray())
            {
                if (e.ValueKind != JsonValueKind.Object || !e.TryGetProperty("id", out var id) || !id.TryGetInt32(out var i)) continue;
                long t = e.TryGetProperty("time", out var tm) && tm.TryGetInt64(out var tt) ? tt : 0;
                r[i] = DateTimeOffset.FromUnixTimeSeconds(Math.Clamp(t, 0, 253402300799));
            }
        }
        catch (JsonException) { }
        return r;
    }
}

/// <summary>A trophy with its state for one profile (the Achievements page's rows).</summary>
public sealed record TrophyRow(TrophyInfo Info, DateTimeOffset? UnlockedAt)
{
    public bool Unlocked => UnlockedAt != null;
    /// <summary>A hidden trophy still locked shows no name or description, like on the console.</summary>
    public string Name => Info.Hidden && !Unlocked ? "Hidden trophy" : Info.Name;
    public string Detail => Info.Hidden && !Unlocked ? "Keep playing to find out." : Info.Detail;
    public string Status => UnlockedAt is { } t ? $"{Info.GradeName}  ·  unlocked {t.ToLocalTime():yyyy-MM-dd HH:mm}" : $"{Info.GradeName}  ·  locked";

    /// <summary>Every trophy in the pack with the profile's unlocks; unlocked ones first (newest first), then by id.</summary>
    public static List<TrophyRow> Build(TrophyPack pack, IReadOnlyDictionary<int, DateTimeOffset> unlocked) =>
        pack.Trophies.Select(t => new TrophyRow(t, unlocked.TryGetValue(t.Id, out var at) ? at : null))
            .OrderBy(r => r.Unlocked ? 0 : 1).ThenByDescending(r => r.UnlockedAt).ThenBy(r => r.Info.Id).ToList();

    /// <summary>"12 of 48 trophies  ·  27%", the percentage weighted like the console (bronze 15, silver 30, gold 90, platinum 180).</summary>
    public static string Summary(TrophyPack pack, IReadOnlyDictionary<int, DateTimeOffset> unlocked)
    {
        static int W(char g) => g switch { 'P' => 180, 'G' => 90, 'S' => 30, _ => 15 };
        int all = pack.Trophies.Sum(t => W(t.Grade)), got = pack.Trophies.Where(t => unlocked.ContainsKey(t.Id)).Sum(t => W(t.Grade));
        int n = pack.Trophies.Count(t => unlocked.ContainsKey(t.Id));
        return $"{n} of {pack.Trophies.Count} trophies  ·  {(all == 0 ? 0 : got * 100 / all)}%";
    }
}
