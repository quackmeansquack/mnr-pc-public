using System.Globalization;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>
/// Which DLC is unlocked, by name. Each installed DLC has a license file (DRM-n.EDAT in the game's folder) with the keys it
/// unlocks; a key is the CRC-32 (MPEG-2) of the name the game's own data gives the item (KARTPREMADES.XML, CHARACTERPREMADES.XML),
/// or stands in THEMEDEFS.XML as it is. The names shown come from the player's own game files too.
/// </summary>
public static class DlcList
{
    /// <summary>The unlocked items by kind, and how many license files hold only keys that name none of them (parts, outfits).</summary>
    public sealed record Result(List<string> Packs, List<string> Characters, List<string> Karts, int Licenses, int Other);

    /// <summary>The key the game makes of an item's name.</summary>
    public static uint Key(string name)
    {
        uint h = 0xFFFFFFFF;
        foreach (var c in name.ToUpperInvariant())
        {
            h ^= (uint)(byte)c << 24;
            for (int i = 0; i < 8; i++) h = (h & 0x80000000) != 0 ? (h << 1) ^ 0x04C11DB7 : h << 1;
        }
        return h;
    }

    /// <summary>The DLC of the installed game.</summary>
    public static Result Read() => Read(Paths.InstalledUsrdir, [Path.Combine(Paths.InstalledUsrdir, "DATA"), Path.Combine(Paths.GameData, "USRDIR", "DATA")]);

    /// <summary>The DLC licensed in a folder, named by the first of the data folders that has each file (the update's, then the disc's).</summary>
    public static Result Read(string licenses, IReadOnlyList<string> data)
    {
        string Text(params string[] rel)
        {
            foreach (var d in data)
                try { var f = PathCase.Resolve(Path.Combine([d, .. rel])); if (File.Exists(f)) return Regex.Replace(File.ReadAllText(f), "<!--.*?-->", "", RegexOptions.Singleline); }
                catch (IOException) { } catch (UnauthorizedAccessException) { }
            return "";
        }
        var sets = new List<HashSet<uint>>();
        foreach (var f in PathCase.Files(licenses, "DRM-*.EDAT"))
            try { sets.Add(Regex.Matches(File.ReadAllText(f), @"<DRMKey>\s*(\d+)").Select(m => uint.TryParse(m.Groups[1].Value, out var k) ? k : 0).Where(k => k != 0).ToHashSet()); }
            catch (IOException) { } catch (UnauthorizedAccessException) { }
        if (sets.Count == 0) return new([], [], [], 0, 0);

        var words = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (Match m in Regex.Matches(Text("LOCALIZATION", "ENGLISH.XML"), "<entry\\s+key=\"([^\"]+)\"\\s+value=\"([^\"]*)\"")) words[m.Groups[1].Value] = System.Net.WebUtility.HtmlDecode(m.Groups[2].Value);
        string Name(string key, string otherwise) => words.TryGetValue(key, out var w) && w.Trim().Length > 0 ? w.Trim() : otherwise;
        var all = sets.SelectMany(s => s).ToHashSet(); var known = new HashSet<uint>();
        static string Attribute(string tag, string name) => Regex.Match(tag, "\\b" + name + "=\"([^\"]*)\"") is { Success: true } m ? m.Groups[1].Value : "";

        List<string> Items(string file)
        {
            var l = new List<string>();
            foreach (Match m in Regex.Matches(Text("FE_KART", "CONFIG", file), "<Item\\s[^>]*>"))
            {
                var lockName = Attribute(m.Value, "DRMKey"); if (lockName.Length == 0) continue;
                var k = Key(lockName); if (!all.Contains(k)) continue;
                known.Add(k); l.Add(Name(Attribute(m.Value, "name"), Attribute(m.Value, "name")));
            }
            return l.Distinct().ToList();
        }
        var packs = new List<string>();
        foreach (Match m in Regex.Matches(Text("WORLD", "THEMEDEFS.XML"), "<ThemeDef\\s[^>]*>"))
        {
            if (!uint.TryParse(Attribute(m.Value, "DrmKey"), NumberStyles.HexNumber, null, out var k) || !all.Contains(k)) continue;
            var number = Attribute(m.Value, "Number");
            var shop = number switch { "5" => "DLC_ASIAN_TITLE", "6" => "DLC_WINTER_TITLE", "7" => "DLC_CITY_TITLE", _ => Attribute(m.Value, "LocalizedName").TrimStart('$') };
            known.Add(k); packs.Add(Name(shop, Attribute(m.Value, "Name")));
        }
        var characters = Items("CHARACTERPREMADES.XML"); var karts = Items("KARTPREMADES.XML");
        return new(packs.Distinct().ToList(), characters, karts, sets.Count, sets.Count(s => !s.Overlaps(known)));
    }
}
