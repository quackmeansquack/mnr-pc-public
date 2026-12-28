using System.Globalization;
using System.IO.Compression;
using System.Text;
using System.Text.Json;

namespace MNRLauncher.Core;

/// <summary>One character, kart or track on the Creations page.</summary>
public class LibraryItem
{
    /// <summary>LOCAL (made here), UPLOAD (shared), DOWNLOAD, or CACHE (another racer's, kept by the game while racing).</summary>
    public string Area { get; init; } = "";
    public string Kind { get; init; } = "";                     // Character, Kart or Track
    public uint Id { get; init; }                               // (0: the file name has none)
    public string Name { get; init; } = "";
    public string Creator { get; init; } = "";
    public string Description { get; init; } = "";
    /// <summary>Its files' path without the ending; a shared track also has a listing of its own (<see cref="Listing"/>).</summary>
    public string Stem { get; init; } = "";
    public string? Listing { get; set; }
    /// <summary>All of its files (full paths), the listing's too.</summary>
    public List<string> Files { get; init; } = new();
    public string? Picture { get; init; }
    public long Bytes { get; set; }
    public DateTime Modified { get; init; }
    /// <summary>False when it was turned off: its files are in the launcher's folder, where the game doesn't look.</summary>
    public bool On { get; init; } = true;
    public bool Mine { get; set; }
    public bool Shared => Area == "UPLOAD" || Listing != null;
    /// <summary>What is wrong with it, a sentence each (empty: nothing).</summary>
    public List<string> Problems { get; } = new();
    /// <summary>The folder it is in under Recently deleted, and when it went there.</summary>
    public string? Bin { get; init; }
    public DateTime Deleted { get; init; }
    /// <summary>The same creation keeps its key when it is turned off or on.</summary>
    public string Key => $"{Area}/{Kind}/{Path.GetFileName(Stem).ToUpperInvariant()}";
    /// <summary>The name the track editor knows it by ("mine-5001"), or null when it can't open it.</summary>
    public string? EditorTrack => Kind == "Track" && On && Bin == null && Id != 0 && (Area is "LOCAL" or "DOWNLOAD")
        && Files.Any(f => f.EndsWith(".TRK", StringComparison.OrdinalIgnoreCase)) ? $"{(Area == "LOCAL" ? "mine" : "downloaded")}-{Id}" : null;
}

/// <summary>The player's creations as the Creations page shows them: on or off, Recently deleted, and what the game keeps of
/// other racers.
///
/// The game lists every creation in USRDIR/1/DATA/{LOCAL,UPLOAD,DOWNLOAD}/{CHARACTER,VEHICLE,TRACK} and has no switch for
/// one. Turning one off therefore moves its files to launcher/data/creations_off (the same folders), and deleting it to a
/// folder of its own in launcher/data/creations_deleted, until it is deleted for good.
/// What the game fetches by itself while racing (other racers' karts and characters, the tracks of online series and Track
/// Shuffle) it keeps apart, in CACHE (HEADERS/&lt;id&gt;.CRH: 1708 bytes with the name at 680, the creator at 948 and the type at
/// 1207; CREATIONS/&lt;id&gt;.CRB; THUMBNAILS), a track being raced also in REMOTE. It fetches them again when they are gone.</summary>
public static class CreationLibrary
{
    static readonly string[] Areas = { "LOCAL", "UPLOAD", "DOWNLOAD" };
    static readonly (string kind, string folder, string ext)[] Kinds = { ("Character", "CHARACTER", ".SAV"), ("Kart", "VEHICLE", ".SAV"), ("Track", "TRACK", ".TRK") };

    static string DataDir => Paths.CreationsData;
    public static string OffDir => Path.Combine(Paths.LauncherData, "creations_off");
    public static string BinDir => Path.Combine(Paths.LauncherData, "creations_deleted");
    static string ClearedDir => Path.Combine(Paths.LauncherData, "creations_cleared");
    static string OwnerFile => Path.Combine(Paths.LauncherData, "creations_mine.json");

    static uint U32(byte[] c, int o) => (uint)(c[o] << 24 | c[o + 1] << 16 | c[o + 2] << 8 | c[o + 3]);
    static uint IdOf(string stem) { var f = Path.GetFileName(stem); return f.Length > 9 && f[8] == '_' && uint.TryParse(f[..8], NumberStyles.HexNumber, null, out var id) ? id : 0; }
    static string PlainName(string stem) { var f = Path.GetFileName(stem); return IdOf(stem) != 0 ? f[9..] : f; }

    /// <summary>The files of one creation: the stem with an ending (x.CMD, x_SMALL.PNG), not those of another whose name only
    /// starts the same.</summary>
    static List<string> FilesOf(string stem)
    {
        var name = Path.GetFileName(stem);
        return PathCase.Files(Path.GetDirectoryName(stem)!, name + "*").Where(f => Ending(Path.GetFileName(f)[name.Length..])).ToList();
    }
    static bool Ending(string rest) => rest.StartsWith('.') || rest.StartsWith("_SMALL.", StringComparison.OrdinalIgnoreCase);
    static string StemOf(string file)
    {
        var n = Path.GetFileName(file); var dot = n.IndexOf('.'); if (dot >= 0) n = n[..dot];
        if (n.EndsWith("_SMALL", StringComparison.OrdinalIgnoreCase)) n = n[..^6];
        return Path.Combine(Path.GetDirectoryName(file)!, n);
    }

    // ---------------------------------------------------------------- the lists

    /// <summary>Everything the game lists as the player's: made here, shared and downloaded, on or off (newest first).
    /// <paramref name="me"/>: the names the player's own creations carry (their accounts').</summary>
    public static List<LibraryItem> Scan(ICollection<string> me)
    {
        var owners = Load<Dictionary<string, bool>>(OwnerFile) ?? new(StringComparer.OrdinalIgnoreCase);
        var old = CreationInstaller.OldInstalls().Select(o => Path.GetFileName(o.stem)).ToHashSet(StringComparer.OrdinalIgnoreCase);
        var list = ScanTree(DataDir, true).Concat(ScanTree(OffDir, false)).ToList();
        foreach (var c in list)
            c.Mine = c.Area != "DOWNLOAD" && (owners.TryGetValue(c.Key, out var m) ? m
                : !old.Contains(Path.GetFileName(c.Stem)) && (c.Area == "UPLOAD" || me.Count == 0 || c.Creator.Length == 0 || me.Contains(c.Creator, StringComparer.OrdinalIgnoreCase)));
        return list.OrderByDescending(c => c.Modified).ToList();
    }

    static List<LibraryItem> ScanTree(string root, bool on, string? bin = null, DateTime deleted = default)
    {
        var list = new List<LibraryItem>();
        foreach (var area in Areas)
            foreach (var (kind, folder, ext) in Kinds)
            {
                var found = new List<LibraryItem>();
                foreach (var g in PathCase.Files(Path.Combine(root, area, folder)).Where(f => !f.EndsWith(".new", StringComparison.OrdinalIgnoreCase))
                             .GroupBy(StemOf, StringComparer.OrdinalIgnoreCase))
                    if (g.Any(f => Path.GetExtension(f).ToUpperInvariant() is ".CMD" or ".SAV" or ".TRK")) found.Add(Read(g.Key, g.ToList(), area, kind, ext, on, bin, deleted));
                foreach (var same in found.Where(c => c.Id != 0).GroupBy(c => c.Id).Where(s => s.Count() > 1))
                    foreach (var c in same) c.Problems.Add($"It has the same number as {string.Join(" and ", same.Where(o => o != c).Select(o => o.Name))}, so the game may show the wrong one.");
                list.AddRange(found);
            }
        // a shared track's listing holds only its info and pictures, its data stays with the original: one entry on the page
        foreach (var u in list.Where(c => c is { Area: "UPLOAD", Kind: "Track" } && !c.Files.Any(f => f.EndsWith(".TRK", StringComparison.OrdinalIgnoreCase))).ToList())
            if (list.FirstOrDefault(c => c is { Area: "LOCAL", Kind: "Track", Listing: null } && c.Name == u.Name) is { } own)
            {
                own.Listing = u.Stem; own.Files.AddRange(u.Files); own.Bytes += u.Bytes;
                list.Remove(u);
            }
        return list;
    }

    static LibraryItem Read(string stem, List<string> files, string area, string kind, string ext, bool on, string? bin, DateTime deleted)
    {
        string? File_(string end) => files.FirstOrDefault(f => Path.GetFileName(f).Length == Path.GetFileName(stem).Length + end.Length && f.EndsWith(end, StringComparison.OrdinalIgnoreCase));
        byte[] cmd = [];
        try { if (File_(".CMD") is { } f) cmd = File.ReadAllBytes(f); } catch (IOException) { }
        string[] text = ["", "", ""];
        bool info = cmd.Length >= 0x64 && U32(cmd, 0) == 0xBFDB1ACD;
        if (info) try { text = Enumerable.Range(0, 3).Select(i => CreationDownload.TextInCmd(cmd, i)).ToArray(); } catch (Exception) { }
        if (info && text[0].Length == 0) try { text[0] = CreationInstaller.ParseCmd(cmd).name; } catch (Exception) { }
        var id = IdOf(stem);
        var c = new LibraryItem
        {
            Area = area, Kind = kind, Id = id, Stem = stem, Files = files, On = on, Bin = bin, Deleted = deleted,
            Name = text[0].Trim().Length > 0 ? text[0].Trim() : PlainName(stem), Description = text[1].Trim(), Creator = text[2].Trim(),
            Picture = File_(".PNG") ?? File_("_SMALL.PNG"),
            Bytes = files.Sum(f => new FileInfo(f).Length), Modified = files.Max(File.GetLastWriteTime),
        };
        if (File_(".CMD") == null) c.Problems.Add("Its info file (.CMD) is missing, so the game doesn't list it.");
        else if (!info) c.Problems.Add("Its info file (.CMD) is damaged, so the game can't read it.");
        if (id == 0) c.Problems.Add("Its file name doesn't start with a number, so the game can't find it.");
        else if (info && U32(cmd, 0x60) != id) c.Problems.Add($"Its file name says number {id:X8} but its info file says {U32(cmd, 0x60):X8}, so the game can't load it.");
        if (File_(ext) == null && !(area == "UPLOAD" && kind == "Track")) c.Problems.Add($"The {kind.ToLowerInvariant()} itself ({ext}) is missing, so the game can't load it.");
        if (c.Picture == null) c.Problems.Add("It has no picture, so it's blank in the game's menus.");
        return c;
    }

    /// <summary>The slow part of a check: whether the published ones' contents match their checksums (the game deletes those that
    /// don't). Adds to each item's problems.</summary>
    public static void CheckContents(IEnumerable<LibraryItem> items)
    {
        foreach (var c in items.Where(c => c.Area != "LOCAL" && c.Bin == null))
        {
            string? F(string e) => c.Files.FirstOrDefault(f => f.EndsWith(e, StringComparison.OrdinalIgnoreCase));
            if (F(".CMD") is not { } cmd || (F(".TRK") ?? F(".SAV")) is not { } data) continue;
            try { if (!CreationDownload.Valid(File.ReadAllBytes(cmd), File.ReadAllBytes(data))) c.Problems.Add("Its contents don't match its checksum: the game deletes it when you play online. Download it again."); }
            catch (Exception) { }
        }
    }

    /// <summary>Marks creations as made by the player, or not (the names in them don't always tell: a remix, a name from the PS3).</summary>
    public static void SetMine(IEnumerable<LibraryItem> items, bool mine)
    {
        var owners = Load<Dictionary<string, bool>>(OwnerFile) ?? new();
        foreach (var c in items.Where(c => c.Area == "LOCAL")) { owners[c.Key] = mine; c.Mine = mine; }
        SaveJson(OwnerFile, owners);
    }

    // ---------------------------------------------------------------- on, off, delete

    /// <summary>Moves a creation's files (and its listing's) between the folders under two roots.</summary>
    static void Move(LibraryItem c, string from, string to)
    {
        var moved = new List<(string from, string to)>();
        try
        {
            foreach (var f in c.Files)
            {
                var dest = PathCase.Resolve(Path.Combine(to, Path.GetRelativePath(from, f)));
                Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                File.Move(f, dest, true); moved.Add((f, dest));
            }
        }
        catch (Exception)
        {   // all of it or nothing: half a creation is one the game can't load
            foreach (var (a, b) in moved) try { File.Move(b, a, true); } catch (Exception) { }
            throw;
        }
    }

    /// <summary>Turns a creation off (the game no longer lists it) or on again.</summary>
    public static void SetOn(LibraryItem c, bool on)
    {
        if (c.On == on || c.Bin != null || c.Area == "CACHE") return;
        if (on) PutBack(c, OffDir); else { Clash(c, OffDir); Move(c, DataDir, OffDir); }
    }

    /// <summary>Moves a creation to Recently deleted.</summary>
    public static void Delete(LibraryItem c)
    {
        if (c.Bin != null || c.Area == "CACHE") return;
        Move(c, c.On ? DataDir : OffDir, NewFolder(BinDir, Path.GetFileName(c.Stem)));
    }
    static string NewFolder(string dir, string name) => ModManager.Unique(Path.Combine(dir, DateTime.Now.ToString("yyyyMMdd-HHmmss-fff", CultureInfo.InvariantCulture) + " " + name));

    /// <summary>What is in Recently deleted, the latest first.</summary>
    public static List<LibraryItem> Deleted()
    {
        var list = new List<LibraryItem>();
        if (Directory.Exists(BinDir))
            foreach (var d in Directory.GetDirectories(BinDir).OrderByDescending(d => d, StringComparer.Ordinal))
                list.AddRange(ScanTree(d, true, d, DateTime.TryParseExact(Path.GetFileName(d).Split(' ')[0], "yyyyMMdd-HHmmss-fff", CultureInfo.InvariantCulture, DateTimeStyles.None, out var t) ? t : Directory.GetCreationTime(d)));
        return list;
    }

    public static void Restore(LibraryItem c)
    {
        if (c.Bin == null) return;
        PutBack(c, c.Bin); DropEmpty(c.Bin);
    }
    public static void DeleteForGood(LibraryItem c)
    {
        if (c.Bin == null) return;
        foreach (var f in c.Files) File.Delete(f);
        DropEmpty(c.Bin);
    }
    static void DropEmpty(string dir) { if (Directory.Exists(dir) && !Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories).Any()) Directory.Delete(dir, true); }

    /// <summary>Back to where the game looks. Its place can be taken by now: the game gives new creations the first free number,
    /// and a download can have been downloaded again.</summary>
    static void PutBack(LibraryItem c, string from)
    {
        if (c.Area == "LOCAL" && c.Id != 0 && LiveWithId("LOCAL", c.Kind, c.Id) is not null) { Renumber(c, from); return; }
        Clash(c, DataDir);
        Move(c, from, DataDir);
    }

    static string? LiveWithId(string area, string kind, uint id) =>
        PathCase.Files(Path.Combine(DataDir, area, Kinds.First(k => k.kind == kind).folder), $"{id:X8}_*.CMD").Select(f => f[..^4]).FirstOrDefault();

    /// <summary>Another copy of it already at its destination goes to Recently deleted, not under it.</summary>
    static void Clash(LibraryItem c, string root)
    {
        if (c.Id == 0) return;
        foreach (var g in PathCase.Files(Path.Combine(root, c.Area, Kinds.First(k => k.kind == c.Kind).folder), $"{c.Id:X8}_*").GroupBy(StemOf, StringComparer.OrdinalIgnoreCase))
        {
            var o = new LibraryItem { Area = c.Area, Kind = c.Kind, Id = c.Id, Stem = g.Key, Files = g.ToList() };
            if (c.Area != "LOCAL" || o.Key == c.Key) Move(o, root, NewFolder(BinDir, Path.GetFileName(o.Stem)));
        }
    }

    /// <summary>One of the player's own whose number another one has by now: back under the next free one.</summary>
    static void Renumber(LibraryItem c, string from)
    {
        var id = FreeId();
        var name = Path.GetFileName(c.Stem); var fresh = $"{id:X8}{name[8..]}";
        foreach (var f in c.Files.ToList())
        {
            var dest = PathCase.Resolve(Path.Combine(DataDir, Path.GetRelativePath(from, f)));
            if (string.Equals(StemOf(f), c.Stem, StringComparison.OrdinalIgnoreCase)) dest = Path.Combine(Path.GetDirectoryName(dest)!, fresh + Path.GetFileName(f)[name.Length..]);
            Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
            if (dest.EndsWith(".CMD", StringComparison.OrdinalIgnoreCase) && string.Equals(StemOf(f), c.Stem, StringComparison.OrdinalIgnoreCase))
            {
                File.WriteAllBytes(dest, CreationDownload.WithId(File.ReadAllBytes(f), id)); File.Delete(f);
            }
            else File.Move(f, dest, true);
        }
    }

    /// <summary>The numbers of the player's own creations that are turned off or in Recently deleted: not free for a new one.</summary>
    public static IEnumerable<uint> SetAsideIds()
    {
        var roots = new List<string> { OffDir };
        if (Directory.Exists(BinDir)) roots.AddRange(Directory.GetDirectories(BinDir));
        return roots.SelectMany(r => new[] { "LOCAL", "UPLOAD" }.SelectMany(a => PathCase.Files(Path.Combine(r, a), "*.CMD", true))).Select(f => IdOf(f[..^4])).Where(i => i != 0);
    }
    /// <summary>The first number (5000 to 9999) no creation of the player's has, those turned off or deleted included.</summary>
    public static uint FreeId()
    {
        var used = SetAsideIds().ToHashSet();
        foreach (var area in new[] { "LOCAL", "UPLOAD" }) foreach (var f in PathCase.Files(Path.Combine(DataDir, area), "*.CMD", true)) used.Add(IdOf(f[..^4]));
        for (var id = TrackEditor.FirstOwn; id <= TrackEditor.LastOwn; id++) if (!used.Contains(id)) return id;
        throw new IOException("There is no room for another creation. Delete one first.");
    }

    /// <summary>After an import: a creation whose number one of the player's already had gets the next free one.</summary>
    public static void RenumberImported(CreationManifest m)
    {
        foreach (var f in m.Files.Where(f => f.EndsWith(".CMD", StringComparison.OrdinalIgnoreCase) && f.Replace('\\', '/').Contains("/LOCAL/", StringComparison.OrdinalIgnoreCase)))
        {
            var cmd = PathCase.Resolve(Path.GetFullPath(Path.Combine(Paths.CreationsDir, f))); if (!File.Exists(cmd)) continue;
            var stem = cmd[..^4]; var id = IdOf(stem);
            if (id == 0 || PathCase.Files(Path.GetDirectoryName(stem)!, $"{id:X8}_*.CMD").Length < 2) continue;
            var c = new LibraryItem { Area = "LOCAL", Id = id, Stem = stem, Files = FilesOf(stem) };
            Renumber(c, DataDir);
        }
    }

    // ---------------------------------------------------------------- from racing online

    /// <summary>What the game fetched by itself while racing: tracks, and other racers' karts and characters.</summary>
    public static List<LibraryItem> FromRacing()
    {
        var list = new List<LibraryItem>();
        var cache = Path.Combine(DataDir, "CACHE");
        var remote = PathCase.Files(Path.Combine(DataDir, "REMOTE", "TRACK")).GroupBy(f => IdOf(StemOf(f))).Where(g => g.Key != 0).ToDictionary(g => g.Key, g => g.ToList());
        LibraryItem Item(uint id, string kind, string name, string creator, string stem, List<string> files, DateTime when) => new()
        {
            Area = "CACHE", Kind = kind, Id = id, Name = name, Creator = creator, Stem = stem, Files = files, Modified = when, Bytes = files.Sum(f => new FileInfo(f).Length),
            Picture = files.Where(f => f.EndsWith(".PNG", StringComparison.OrdinalIgnoreCase)).MaxBy(f => new FileInfo(f).Length),
        };
        foreach (var h in PathCase.Files(Path.Combine(cache, "HEADERS"), "*.CRH"))
        {
            byte[] b; try { b = File.ReadAllBytes(h); } catch (IOException) { continue; }
            var key = Path.GetFileNameWithoutExtension(h);
            if (b.Length < 1208 || !uint.TryParse(key, NumberStyles.HexNumber, null, out var id)) continue;
            string Z(int o) { int e = Array.IndexOf(b, (byte)0, o); return Encoding.Latin1.GetString(b, o, Math.Clamp((e < 0 ? b.Length : e) - o, 0, 64)).Trim(); }
            var files = new[] { Path.Combine(cache, "HEADERS", key + ".CRH"), Path.Combine(cache, "CREATIONS", key + ".CRB"), Path.Combine(cache, "THUMBNAILS", key + ".PNG"), Path.Combine(cache, "THUMBNAILS", key + "_SMALL.PNG") }
                .Select(PathCase.Resolve).Where(File.Exists).ToList();
            if (remote.Remove(id, out var more)) files.AddRange(more);
            list.Add(Item(id, b[1207] switch { 0 => "Kart", 1 => "Track", _ => "Character" }, Z(680) is { Length: > 0 } n ? n : key, Z(948), Path.Combine(cache, "HEADERS", key), files, File.GetLastWriteTime(h)));
        }
        foreach (var (id, files) in remote)
        {
            string name = PlainName(StemOf(files[0])), by = "";
            try { if (files.FirstOrDefault(f => f.EndsWith(".CMD", StringComparison.OrdinalIgnoreCase)) is { } f) { var c = File.ReadAllBytes(f); name = CreationDownload.NameInCmd(c); by = CreationDownload.TextInCmd(c, 2); } } catch (Exception) { }
            list.Add(Item(id, "Track", name, by, StemOf(files[0]), files, files.Max(File.GetLastWriteTime)));
        }
        return list.OrderByDescending(c => c.Modified).ToList();
    }

    /// <summary>Removes them; they are held until the next clear (or the launcher's next start) so it can be undone.</summary>
    public static void Clear(IReadOnlyCollection<LibraryItem> items)
    {
        ForgetCleared();
        foreach (var c in items.Where(c => c.Area == "CACHE")) Move(c, DataDir, ClearedDir);
    }
    public static void UndoClear()
    {
        if (!Directory.Exists(ClearedDir)) return;
        foreach (var f in Directory.GetFiles(ClearedDir, "*", SearchOption.AllDirectories))
        {
            var dest = PathCase.Resolve(Path.Combine(DataDir, Path.GetRelativePath(ClearedDir, f)));
            Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
            if (File.Exists(dest)) File.Delete(f); else File.Move(f, dest);   // (the game fetched it again meanwhile)
        }
        Directory.Delete(ClearedDir, true);
    }
    public static void ForgetCleared() { if (Directory.Exists(ClearedDir)) Directory.Delete(ClearedDir, true); }

    // ---------------------------------------------------------------- export

    /// <summary>Writes one creation as a .mnrcreation file, on or off (its files are listed where the game keeps them).</summary>
    public static void Export(LibraryItem c, string archive, string author, string description)
    {
        var root = c.On ? DataDir : OffDir;
        if (File.Exists(archive)) File.Delete(archive);
        using var zip = ZipFile.Open(archive, ZipArchiveMode.Create);
        var files = c.Files.Where(f => c.Listing == null || !string.Equals(StemOf(f), c.Listing, StringComparison.OrdinalIgnoreCase))   // (its listing on this server is no use to others)
            .Select(f => (f, rel: "1/DATA/" + Path.GetRelativePath(root, f).Replace('\\', '/'))).ToList();
        var m = new CreationManifest { Name = Path.GetFileName(c.Stem), Kind = c.Kind, Author = author, Description = description, Files = files.Select(f => f.rel).ToList() };
        using (var w = new StreamWriter(zip.CreateEntry("manifest.json").Open())) w.Write(JsonSerializer.Serialize(m, new JsonSerializerOptions { WriteIndented = true }));
        foreach (var (f, rel) in files) zip.CreateEntryFromFile(f, "files/" + rel, CompressionLevel.Optimal);
    }

    static T? Load<T>(string file) where T : class
    {
        try { return File.Exists(file) ? JsonSerializer.Deserialize<T>(File.ReadAllText(file)) : null; } catch (Exception) { return null; }
    }
    static void SaveJson(string file, object o) { Directory.CreateDirectory(Path.GetDirectoryName(file)!); File.WriteAllText(file, JsonSerializer.Serialize(o, new JsonSerializerOptions { WriteIndented = true })); }
}
