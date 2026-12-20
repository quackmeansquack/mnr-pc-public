using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>A PS3 save checked by <see cref="SaveImport.Read"/>: its files (name -> bytes) and what PARAM.SFO says.</summary>
public class Ps3Save
{
    public string Directory { get; init; } = "";    // SAVEDATA_DIRECTORY, e.g. BCUS98167
    public string Title { get; init; } = "";
    public string SubTitle { get; init; } = "";
    public string Detail { get; init; } = "";
    public uint Attribute { get; init; }
    public string ListParam { get; init; } = "";
    public Dictionary<string, byte[]> Files { get; init; } = new(StringComparer.OrdinalIgnoreCase);
    /// <summary>The protected files PARAM.PFD lists (PARAM.SFO left out): encrypted until the game first loads them.</summary>
    public List<string> Protected { get; init; } = new();
}

/// <summary>Imports a save copied off a PS3 (a folder, or a zip of one, as shared by players: PARAM.SFO, PARAM.PFD,
/// ICON0.PNG and the game's files UP-SAVE, UP-OPS, UP-STAT, UP-CREA, UP-SYS) into a new save profile.
///
/// Checks before anything is written (a shared save is untrusted): only the file names a PS3 save of this game can
/// have, nothing in sub-folders or outside the save, sizes bounded, PARAM.SFO and PARAM.PFD well formed, a ModNation
/// Racers save (any edition: it goes into the installed game's save folder), every game file listed in PARAM.PFD,
/// ICON0.PNG a real PNG. The files are only ever copied, never run or opened by another program.
///
/// The game files stay encrypted as the PS3 wrote them: the game decrypts them itself the first time it loads the save
/// (re/recomp/host.c, ps3_import: on a PS3 the system does it, with the key the game hands it). Here PARAM.SFO becomes
/// the PC version's PARAM.BIN, and PARAM.PFD and PARAM.SFO go to the save's PS3IMPORT folder for the game to use.</summary>
public static class SaveImport
{
    /// <summary>The save directory of the US game (the default when no disc is installed).</summary>
    public const string GameDir = "BCUS98167";
    /// <summary>ModNation Racers' disc and download editions (demos and betas left out): their saves share one secure file
    /// ID (the game decrypts them, see host.c ps3_import) and the same files, so any of them can be imported.</summary>
    public static readonly string[] MnrTitles = { "BCUS98167", "BCES00764", "BCES00701", "BCAS20105", "BCAS20112", "BCJS30041", "BCJS30040", "NPUA80535", "NPEA00291", "NPEK00184" };
    /// <summary>The save directory the installed game uses: its title id (BCUS98167, BCES00764 or BCES00701).</summary>
    public static string InstalledDir => GameSetup.DiscEdition?.TitleId ?? GameDir;
    /// <summary>The folder inside the save that holds PARAM.PFD until the game has decrypted the save.</summary>
    public const string ImportFolder = "PS3IMPORT";

    const int MaxFile = 4 << 20, MaxTotal = 16 << 20, MaxFiles = 32;
    static readonly HashSet<string> Content = new(StringComparer.OrdinalIgnoreCase) { "ICON0.PNG", "ICON1.PAM", "PIC1.PNG", "SND0.AT3" };
    static readonly Regex GameFile = new(@"^[A-Z0-9][A-Z0-9_\-]{0,11}(\.[A-Z0-9]{1,3})?$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

    /// <summary>Reads and checks a PS3 save from a folder (the save folder itself, or a folder holding exactly one) or a
    /// .zip. Throws InvalidDataException saying what is wrong.</summary>
    public static Ps3Save Read(string path)
    {
        Dictionary<string, byte[]> files;
        if (File.Exists(path)) files = FromZip(path);
        else if (System.IO.Directory.Exists(path)) files = FromFolder(path);
        else throw new FileNotFoundException("Not found: " + path);
        return Check(files);
    }

    static Dictionary<string, byte[]> FromFolder(string dir)
    {
        if (!File.Exists(Path.Combine(dir, "PARAM.SFO")))   // a folder holding the save folder
        {
            var subs = System.IO.Directory.GetDirectories(dir).Where(d => File.Exists(Path.Combine(d, "PARAM.SFO"))).ToList();
            if (subs.Count != 1) throw new InvalidDataException(subs.Count == 0 ? "No PS3 save here: the save's folder holds PARAM.SFO and PARAM.PFD." : "This folder holds several saves: pick one of them.");
            dir = subs[0];
        }
        var info = new DirectoryInfo(dir);
        if (info.EnumerateDirectories().Any()) throw new InvalidDataException("A PS3 save folder has no folders inside it; this one does.");
        var list = info.GetFiles();
        if (list.Length > MaxFiles) throw new InvalidDataException("Too many files for a PS3 save.");
        var files = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
        long total = 0;
        foreach (var f in list)
        {
            if (f.Attributes.HasFlag(FileAttributes.ReparsePoint)) throw new InvalidDataException($"{f.Name} is a link, not a file.");
            if (f.Length > MaxFile || (total += f.Length) > MaxTotal) throw new InvalidDataException($"{f.Name} is too big for a save file.");
            files[f.Name] = File.ReadAllBytes(f.FullName);
        }
        return files;
    }

    static Dictionary<string, byte[]> FromZip(string zip)
    {
        using var z = ZipFile.OpenRead(zip);
        var entries = z.Entries.Where(e => !e.FullName.EndsWith('/') && !e.FullName.EndsWith('\\')).ToList();
        if (entries.Count > MaxFiles) throw new InvalidDataException("Too many files in the zip for a PS3 save.");
        // the save's folder: the one holding PARAM.SFO (the zip's root or one folder)
        var sfo = entries.Where(e => e.Name.Equals("PARAM.SFO", StringComparison.OrdinalIgnoreCase)).ToList();
        if (sfo.Count != 1) throw new InvalidDataException(sfo.Count == 0 ? "No PS3 save in this zip (no PARAM.SFO)." : "This zip holds several saves: unzip it and pick one.");
        var root = sfo[0].FullName[..^sfo[0].Name.Length];
        var files = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
        long total = 0;
        foreach (var e in entries)
        {
            var name = e.FullName.Replace('\\', '/');
            if (!name.StartsWith(root.Replace('\\', '/'), StringComparison.Ordinal) || name[root.Length..].Contains('/'))
                throw new InvalidDataException($"The zip has files outside the save's folder ({e.FullName}).");
            if (e.Length > MaxFile || (total += e.Length) > MaxTotal) throw new InvalidDataException($"{e.Name} is too big for a save file.");
            using var s = e.Open();
            var ms = new MemoryStream();
            var buf = new byte[81920]; int n; long got = 0;
            while ((n = s.Read(buf, 0, buf.Length)) > 0) { if ((got += n) > MaxFile) throw new InvalidDataException($"{e.Name} is too big for a save file."); ms.Write(buf, 0, n); }
            files[e.Name] = ms.ToArray();
        }
        return files;
    }

    /// <summary>Checks the files of one save (name -> bytes); the parsed save, or InvalidDataException.</summary>
    public static Ps3Save Check(Dictionary<string, byte[]> files)
    {
        if (!files.TryGetValue("PARAM.SFO", out var sfoBytes)) throw new InvalidDataException("PARAM.SFO is missing: this isn't a PS3 save.");
        if (!files.TryGetValue("PARAM.PFD", out var pfd)) throw new InvalidDataException("PARAM.PFD is missing: the save isn't complete.");
        var sfo = ParseSfo(sfoBytes);
        string S(string k) => sfo.TryGetValue(k, out var v) && v is string s ? s : "";
        if (S("CATEGORY") != "SD") throw new InvalidDataException("PARAM.SFO doesn't describe saved data.");
        var dir = S("SAVEDATA_DIRECTORY");
        if (!MnrTitles.Any(t => dir.Equals(t, StringComparison.OrdinalIgnoreCase)))
            throw new InvalidDataException($"This save is from “{S("TITLE")}” ({dir}), not ModNation Racers.");
        var listed = ParsePfd(pfd);
        foreach (var name in files.Keys)
        {
            if (name.Equals("PARAM.SFO", StringComparison.OrdinalIgnoreCase) || name.Equals("PARAM.PFD", StringComparison.OrdinalIgnoreCase)) continue;
            if (Content.Contains(name)) continue;
            if (!GameFile.IsMatch(name)) throw new InvalidDataException($"“{name}” doesn't belong in a PS3 save.");
            if (!listed.Contains(name, StringComparer.OrdinalIgnoreCase)) throw new InvalidDataException($"“{name}” isn't one of the save's files (PARAM.PFD doesn't list it).");
        }
        var prot = listed.Where(n => !n.Equals("PARAM.SFO", StringComparison.OrdinalIgnoreCase)).ToList();
        foreach (var n in prot)
        {
            if (!files.TryGetValue(n, out var d)) throw new InvalidDataException($"{n} is missing from the save.");
            if (d.Length == 0 || d.Length % 16 != 0) throw new InvalidDataException($"{n} isn't an encrypted PS3 save file.");
        }
        if (files.TryGetValue("ICON0.PNG", out var icon) && !IsPng(icon)) throw new InvalidDataException("ICON0.PNG isn't a PNG picture.");
        if (files.TryGetValue("PIC1.PNG", out var pic) && !IsPng(pic)) throw new InvalidDataException("PIC1.PNG isn't a PNG picture.");
        return new Ps3Save
        {
            Directory = dir.ToUpperInvariant(), Title = S("TITLE"), SubTitle = S("SUB_TITLE"), Detail = S("DETAIL"), ListParam = S("SAVEDATA_LIST_PARAM"),
            Attribute = sfo.TryGetValue("ATTRIBUTE", out var a) && a is uint u ? u : 0,
            Files = files, Protected = prot,
        };
    }

    /// <summary>Writes the save into &lt;savedata folder&gt;\&lt;gameDir&gt; (default: the installed game's, InstalledDir), which
    /// must not exist yet: import into a new profile.</summary>
    public static string Install(Ps3Save save, string savedataFolder, string? gameDir = null)
    {
        var dest = Path.Combine(savedataFolder, gameDir ?? InstalledDir);
        if (System.IO.Directory.Exists(dest) && System.IO.Directory.EnumerateFileSystemEntries(dest).Any())
            throw new IOException("This profile already has a save; import into a new profile.");
        var tmp = dest + ".importing";
        if (System.IO.Directory.Exists(tmp)) System.IO.Directory.Delete(tmp, true);
        System.IO.Directory.CreateDirectory(Path.Combine(tmp, ImportFolder));
        foreach (var (name, data) in save.Files)
        {
            var upper = name.ToUpperInvariant();
            var to = upper is "PARAM.SFO" or "PARAM.PFD" ? Path.Combine(tmp, ImportFolder, upper) : Path.Combine(tmp, upper);
            File.WriteAllBytes(to, data);
        }
        File.WriteAllBytes(Path.Combine(tmp, "PARAM.BIN"), ParamBin(save));
        if (System.IO.Directory.Exists(dest)) System.IO.Directory.Delete(dest);
        System.IO.Directory.Move(tmp, dest);
        return dest;
    }

    /// <summary>True while the save in this savedata folder is an imported PS3 save the game hasn't decrypted yet.</summary>
    public static bool Pending(string savedataFolder) => MnrTitles.Any(t => File.Exists(Path.Combine(savedataFolder, t, ImportFolder, "PARAM.PFD")));

    /// <summary>The PC version's PARAM.BIN (CellSaveDataSystemFileParam, 1552 bytes): title[128], subTitle[128],
    /// detail[1024], attribute (u32 big endian), reserved[4], listParam[8], reserved[256].</summary>
    public static byte[] ParamBin(Ps3Save s)
    {
        var b = new byte[1552];
        void Put(string v, int at, int max) { var x = Encoding.UTF8.GetBytes(v); Array.Copy(x, 0, b, at, Math.Min(x.Length, max - 1)); }
        Put(s.Title, 0, 128); Put(s.SubTitle, 128, 128); Put(s.Detail, 256, 1024);
        BinaryPrimitives.WriteUInt32BigEndian(b.AsSpan(1280), s.Attribute);
        Put(s.ListParam, 1288, 8);
        return b;
    }

    static bool IsPng(byte[] d) => d.Length > 8 && d.AsSpan(0, 8).SequenceEqual(new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A });

    /// <summary>PARAM.SFO's keys: strings (utf8, fmt 0x0204), u32 (0x0404) and raw bytes (0x0004).</summary>
    public static Dictionary<string, object> ParseSfo(byte[] b)
    {
        var r = new Dictionary<string, object>(StringComparer.Ordinal);
        if (b.Length < 20 || b[0] != 0 || b[1] != 'P' || b[2] != 'S' || b[3] != 'F') throw new InvalidDataException("PARAM.SFO is damaged.");
        int keys = (int)BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(8)), data = (int)BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(12));
        int n = (int)BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(16));
        if (n > 64 || 20 + n * 16 > b.Length || keys > b.Length || data > b.Length) throw new InvalidDataException("PARAM.SFO is damaged.");
        for (int i = 0; i < n; i++)
        {
            var e = b.AsSpan(20 + i * 16);
            int ko = BinaryPrimitives.ReadUInt16LittleEndian(e), fmt = BinaryPrimitives.ReadUInt16LittleEndian(e[2..]);
            int len = (int)BinaryPrimitives.ReadUInt32LittleEndian(e[4..]), off = (int)BinaryPrimitives.ReadUInt32LittleEndian(e[12..]);
            int k = keys + ko, end = k < b.Length ? Array.IndexOf(b, (byte)0, k) : -1;
            if (end < 0 || len < 0 || data + off + len > b.Length || data + off < 0) throw new InvalidDataException("PARAM.SFO is damaged.");
            var key = Encoding.ASCII.GetString(b, k, end - k);
            var v = b.AsSpan(data + off, len);
            r[key] = fmt switch
            {
                0x0404 when len >= 4 => BinaryPrimitives.ReadUInt32LittleEndian(v),
                0x0204 => Encoding.UTF8.GetString(v).TrimEnd('\0'),
                _ => v.ToArray(),
            };
        }
        return r;
    }

    /// <summary>The file names PARAM.PFD (version 3 or 4) lists: header 0x60 bytes, the hash table (capacity, reserved,
    /// used, then capacity u64s), then the entries (272 bytes: u64 index, name[65], pad[7], key[64], 4 hashes, pad, u64
    /// size), all big endian.</summary>
    public static List<string> ParsePfd(byte[] b)
    {
        if (b.Length < 0x78 || BinaryPrimitives.ReadUInt64BigEndian(b) != 0x50464442) throw new InvalidDataException("PARAM.PFD is damaged.");
        var ver = BinaryPrimitives.ReadUInt64BigEndian(b.AsSpan(8));
        if (ver != 3 && ver != 4) throw new InvalidDataException($"PARAM.PFD version {ver} isn't known.");
        ulong cap = BinaryPrimitives.ReadUInt64BigEndian(b.AsSpan(0x60)), res = BinaryPrimitives.ReadUInt64BigEndian(b.AsSpan(0x68));
        if (cap > 1024 || res > 1024 || 0x78 + (long)cap * 8 + (long)res * 272 > b.Length) throw new InvalidDataException("PARAM.PFD is damaged.");
        var names = new List<string>();
        long et = 0x78 + (long)cap * 8;
        var seen = new HashSet<ulong>();
        for (int h = 0; h < (int)cap; h++)   // each hash bucket chains its entries through their first u64 (res ends it)
        {
            ulong idx = BinaryPrimitives.ReadUInt64BigEndian(b.AsSpan(0x78 + h * 8));
            while (idx < res && seen.Add(idx))
            {
                var e = b.AsSpan((int)(et + (long)idx * 272), 272);
                var raw = e.Slice(8, 65);
                int z = raw.IndexOf((byte)0); if (z < 0) z = 65;
                var name = Encoding.ASCII.GetString(raw[..z]);
                if (name != "PARAM.SFO" && !GameFile.IsMatch(name)) throw new InvalidDataException($"PARAM.PFD lists a strange file name ({name}).");
                names.Add(name);
                idx = BinaryPrimitives.ReadUInt64BigEndian(e);
            }
        }
        if (names.Count == 0) throw new InvalidDataException("PARAM.PFD lists no files.");
        return names;
    }
}
