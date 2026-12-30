using System.Text;
using System.Text.Json;
using SkiaSharp;

namespace MNRLauncher.Core;

/// <summary>Turns a downloaded creation (data.bin from the server) into the files the game loads.
///
/// data.bin ("CTH" container, the same thing the game downloads from PlayerConnect):
///   char[4] "CTH\x01"; u32 bodySize; u32 cmdSize (big-endian); body[bodySize]; cmd[cmdSize]
///   body: the creation itself, a QCMP-compressed .SAV (characters, karts) or .TRK (tracks)
///   cmd:  its metadata file (.CMD, magic BF DB 1A CD): the creation's own id (u32 at 0x60, given by its creator's
///         console) and its name (at 0x2C)
///
/// The game finds a creation by the id and name in its .CMD and loads it from
/// hdd0/game/BCUS98167_UCC/USRDIR/1/DATA/LOCAL/&lt;CHARACTER|VEHICLE|TRACK&gt;/&lt;id as 8 hex digits&gt;_&lt;name&gt;.SAV|.TRK
/// (selecting a downloaded WildDuck read Data/Local/Character/00001661_WildDuck.sav), with .CMD, .PNG and _SMALL.PNG
/// beside it, like the built-in ones in USRDIR/DATA/ROM. Files named by the online id under DOWNLOAD were listed but
/// couldn't be loaded. Which online creation went where is kept in launcher/data/installed.json.
///
/// Every PS3 name here is found ignoring case (<see cref="PathCase"/>): the game writes "00001661_WildDuck.sav" where the
/// launcher writes ".SAV", and on Linux those are different files to the file system though the game treats them as one.</summary>
public static class CreationInstaller
{
    public static string DataDir => Paths.CreationsData;
    static string IndexFile => Path.Combine(Paths.LauncherData, "installed.json");
    static readonly string[] Exts = { ".SAV", ".TRK", ".CMD", ".PNG", "_SMALL.PNG", ".STAT" };

    /// <summary>Parsed CTH container: the decompressed creation body, metadata .CMD, local id, and creation name.</summary>
    public record Parsed(byte[] Body, byte[] Cmd, uint LocalId, string Name);

    /// <summary>Index entry for an installed creation: type (KART/CHARACTER/TRACK), file stem, and whether the .CMD was
    /// patched by launcher 2026.10.23.2245 (which set bit 0x80 of byte 0x8C to allow remixing).</summary>
    public record Entry(string Type, string Stem, bool RemixPatched = false);

    /// <summary>Parses a CTH container (data.bin from the server). Validates the header, decompresses the body,
    /// and extracts the creation id and name from the metadata. Throws if the data is invalid.</summary>
    public static Parsed Parse(byte[] d)
    {
        if (d.Length < 12 || d[0] != 'C' || d[1] != 'T' || d[2] != 'H') throw new InvalidDataException("Not a creation file (no CTH header).");
        uint body = BE(d, 4), cmd = BE(d, 8);
        if (12L + body + cmd > d.Length) throw new InvalidDataException("The creation file is cut short.");
        var b = d.AsSpan(12, (int)body).ToArray();
        var c = d.AsSpan(12 + (int)body, (int)cmd).ToArray();
        if (b.Length < 4 || Encoding.ASCII.GetString(b, 0, 4) != "QCMP") throw new InvalidDataException("Unexpected creation data (no QCMP).");
        var (id, name) = ParseCmd(c);
        return new Parsed(b, c, id, name);
    }

    /// <summary>Parses a .CMD file: extracts the creation id (u32 at offset 0x60) and name (null-terminated string at 0x2C).
    /// Reads up to 25 characters (ends at 0x46) to avoid truncating names like "Sonic Kart - Transformed2".</summary>
    public static (uint id, string name) ParseCmd(byte[] c)
    {
        if (c.Length < 0x64 || c[0] != 0xBF || c[1] != 0xDB || c[2] != 0x1A || c[3] != 0xCD) throw new InvalidDataException("Unexpected creation metadata.");
        // the name field runs to 0x46: up to 25 characters and a zero ("Sonic Kart - Transformed2" ends at 0x45; reading
        // only to 0x44 installed it as "...Transformed", a file the game asked for under the full name and never found)
        int end = Array.IndexOf(c, (byte)0, 0x2C, 0x46 - 0x2C); if (end < 0) end = 0x46;
        return (BE(c, 0x60), Encoding.Latin1.GetString(c, 0x2C, end - 0x2C));
    }

    static uint BE(byte[] d, int o) => (uint)(d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]);

    /// <summary>Maps the API type string to the folder name the game expects: CHARACTER -> CHARACTER, KART -> VEHICLE, TRACK -> TRACK.</summary>
    public static string Folder(string apiType) => apiType switch { "CHARACTER" => "CHARACTER", "KART" => "VEHICLE", "TRACK" => "TRACK", _ => throw new InvalidDataException($"Unknown creation type {apiType}.") };

    /// <summary>Sanitizes a creation name for use in filenames: replaces characters Windows can't store with underscores (on every OS).</summary>
    static string FileName(string name)
    {
        var s = new string(name.Select(ch => PathCase.InvalidFileNameChars.Contains(ch) ? '_' : ch).ToArray()).Trim();
        return s.Length == 0 ? "Creation" : s;
    }

    /// <summary>Loads the installed.json index file, which tracks which online creations are installed where.
    /// Returns an empty dictionary if the file doesn't exist or can't be read.</summary>
    static Dictionary<string, Entry> LoadIndex()
    {
        try { if (File.Exists(IndexFile)) return JsonSerializer.Deserialize<Dictionary<string, Entry>>(File.ReadAllText(IndexFile)) ?? new(); }
        catch (Exception) { }
        return new();
    }
    static void SaveIndex(Dictionary<string, Entry> ix)
    {
        Directory.CreateDirectory(Paths.LauncherData);
        File.WriteAllText(IndexFile, JsonSerializer.Serialize(ix, new JsonSerializerOptions { WriteIndented = true }));
    }

    /// <summary>The installed files' common stem (without extension), if this creation is installed.
    /// Returns null if the creation is not installed or its .CMD file is missing.</summary>
    public static string? Installed(RemoteCreation c)
    {
        var ix = LoadIndex();
        return ix.TryGetValue(c.Id.ToString(), out var e) && PathCase.FileExists(e.Stem + ".CMD") ? e.Stem : null;
    }

    /// <summary>Installs a downloaded creation from a launcher download folder (data.bin, preview.png, preview_small.png).
    /// Writes the creation body, .CMD, .PNG, and _SMALL.PNG to the LOCAL folder. Returns the installed files' stem.
    /// Throws if another creation already uses the same id.</summary>
    public static string Install(RemoteCreation c, string downloadDir)
    {
        var p = Parse(File.ReadAllBytes(Path.Combine(downloadDir, "data.bin")));
        var dir = PathCase.CreateDir(Path.Combine(DataDir, "LOCAL", Folder(c.Type)));
        var ix = LoadIndex();
        // another creation already using this id (one of the player's own, or another download)?
        var mine = ix.TryGetValue(c.Id.ToString(), out var old) ? old.Stem : null;
        foreach (var other in PathCase.Files(dir, $"{p.LocalId:X8}_*.CMD"))
            if (!string.Equals(other[..^4], mine, StringComparison.OrdinalIgnoreCase))   // (a case-only difference is the same creation)
                throw new IOException($"“{Path.GetFileNameWithoutExtension(other)}” already uses this creation's id ({p.LocalId:X8}); installing would replace it.");
        Remove(c);   // an older version (maybe under another name)
        var stem = Path.Combine(dir, $"{p.LocalId:X8}_{FileName(p.Name.Length > 0 ? p.Name : c.Name)}");
        File.WriteAllBytes(PathCase.Resolve(stem + (c.Type == "TRACK" ? ".TRK" : ".SAV")), p.Body);
        File.WriteAllBytes(PathCase.Resolve(stem + ".CMD"), p.Cmd);
        var big = Path.Combine(downloadDir, "preview.png"); var small = Path.Combine(downloadDir, "preview_small.png");
        if (File.Exists(big)) File.Copy(big, PathCase.Resolve(stem + ".PNG"), true);
        if (File.Exists(big) || File.Exists(small)) WriteSmall(File.Exists(big) ? big : small, stem + "_SMALL.PNG");
        ix = LoadIndex(); ix[c.Id.ToString()] = new Entry(c.Type, stem); SaveIndex(ix);
        return stem;
    }

    /// <summary>Launcher 2026.10.23.2245 set bit 0x80 of the .CMD byte at 0x8C on downloads to allow remixing;
    /// the game's permission doesn't come from there (the studios' checks are overridden in the game instead,
    /// MNR_ALLOW_REMIX), so those bytes are put back. Returns how many were fixed.</summary>
    const int RemixByte = 0x8C; const byte RemixBit = 0x80;
    /// <summary>Reverts the old remix permission bit on downloads recorded in the index; returns how many were fixed.</summary>
    public static int UndoRemixPatches()
    {
        var ix = LoadIndex(); int n = 0;
        foreach (var (key, e) in ix.ToList())
        {
            if (!e.RemixPatched) continue;
            var cmd = PathCase.Resolve(e.Stem + ".CMD");
            try
            {
                if (File.Exists(cmd))
                {
                    var d = File.ReadAllBytes(cmd);
                    if (d.Length > RemixByte && (d[RemixByte] & RemixBit) != 0) { d[RemixByte] &= unchecked((byte)~RemixBit); File.WriteAllBytes(cmd, d); }
                }
                ix[key] = e with { RemixPatched = false }; n++;
            }
            catch (Exception) { /* leave a file we can't read or write as it is */ }
        }
        if (n > 0) SaveIndex(ix);
        return n;
    }

    /// <summary>Downloads the first launchers installed in Data/Local (as if one's own creations, under their
    /// creators' console ids, which the game then rejected online): their creation ids and files. CreationSync installs
    /// them again as the game's own downloads (CreationDownload) and then forgets these.</summary>
    public static List<(int id, string stem)> OldInstalls() =>
        LoadIndex().Where(kv => int.TryParse(kv.Key, out _) && PathCase.FileExists(kv.Value.Stem + ".CMD"))
                   .Select(kv => (int.Parse(kv.Key), kv.Value.Stem)).ToList();
    /// <summary>Deletes the old install's files and removes its index entry.</summary>
    public static void ForgetOldInstall(string key, string stem)
    {
        foreach (var ext in Exts) PathCase.DeleteFile(stem + ext);
        var ix = LoadIndex(); ix.Remove(key); SaveIndex(ix);
    }
    /// <summary>Writes a 128x128 _SMALL.PNG from the full preview.</summary>
    public static void WriteSmallFrom(string big, string small) => WriteSmall(big, small);

    /// <summary>The game's menus draw _SMALL.PNG into a 128x128 slot (every thumbnail the game makes is that size);
    /// the site's 64x64 preview showed as a quarter-size picture in the corner. Scaled from the full preview.</summary>
    public const int SmallSize = 128;

    /// <summary>Decodes the picture (any format Skia reads: PNG, JPEG...), stretches it to 128x128 with Mitchell filtering
    /// when it isn't that size already, and writes it as a PNG. (The WPF launcher did the same with BitmapImage,
    /// TransformedBitmap and PngBitmapEncoder.)</summary>
    static void WriteSmall(string from, string to)
    {
        using var src = Decode(File.ReadAllBytes(PathCase.Resolve(from))) ?? throw new InvalidDataException("The picture couldn't be read: " + from);
        SKBitmap? scaled = null;
        try
        {
            if (src.Width != SmallSize || src.Height != SmallSize)
                scaled = src.Resize(new SKImageInfo(SmallSize, SmallSize, SKColorType.Bgra8888, SKAlphaType.Unpremul), new SKSamplingOptions(SKCubicResampler.Mitchell));
            using var image = SKImage.FromBitmap(scaled ?? src);
            using var data = image.Encode(SKEncodedImageFormat.Png, 100) ?? throw new InvalidDataException("The picture couldn't be written: " + to);
            File.WriteAllBytes(PathCase.Resolve(to), data.ToArray());
        }
        finally { scaled?.Dispose(); }
    }

    /// <summary>The size of the previews the game makes. The server refuses larger ones, and the game then only says that
    /// sharing failed.</summary>
    public const int BigSize = 256;

    /// <summary>Makes 256x256 previews of larger ones among the player's own tracks, cut from the middle: the track editor
    /// saved 640x360 at first, and those tracks could not be shared. Returns how many were fixed.</summary>
    public static int FixLargePreviews()
    {
        int n = 0; var dir = PathCase.Resolve(Path.Combine(DataDir, "LOCAL", Folder("TRACK")));
        if (!Directory.Exists(dir)) return 0;
        foreach (var f in PathCase.Files(dir, "*.PNG"))
        {
            var (w, h) = PngSize(f);
            if (w <= BigSize && h <= BigSize) continue;
            try
            {
                using var src = Decode(File.ReadAllBytes(f)); if (src == null) continue;
                int side = Math.Min(src.Width, src.Height), x = (src.Width - side) / 2, y = (src.Height - side) / 2;
                using var cut = new SKBitmap();
                if (!src.ExtractSubset(cut, SKRectI.Create(x, y, side, side))) continue;
                using var scaled = cut.Resize(new SKImageInfo(BigSize, BigSize, SKColorType.Bgra8888, SKAlphaType.Unpremul), new SKSamplingOptions(SKCubicResampler.Mitchell));
                using var image = SKImage.FromBitmap(scaled);
                using var data = image?.Encode(SKEncodedImageFormat.Png, 100); if (data == null) continue;
                File.WriteAllBytes(f + ".new", data.ToArray());   // (beside it first: a full disk leaves the old picture)
                File.Move(f + ".new", f, true); n++;
            }
            catch (Exception) { try { File.Delete(f + ".new"); } catch (Exception) { } }
        }
        return n;
    }

    /// <summary>SKBitmap.Decode, which throws ArgumentNullException (no codec) for data that isn't a picture, as null.</summary>
    static SKBitmap? Decode(byte[] data)
    {
        try { return SKBitmap.Decode(data); }
        catch (ArgumentNullException) { return null; }
    }

    /// <summary>The size in pixels of a PNG file, read from its header (no decoding); (0, 0) if it isn't a PNG.</summary>
    public static (int width, int height) PngSize(string path)
    {
        try
        {
            using var f = File.OpenRead(path);
            var h = new byte[24];
            if (f.Read(h, 0, 24) < 24 || h[0] != 0x89 || h[1] != 'P' || h[2] != 'N' || h[3] != 'G' || h[12] != 'I' || h[13] != 'H' || h[14] != 'D' || h[15] != 'R') return (0, 0);
            return ((int)BE(h, 16), (int)BE(h, 20));
        }
        catch (Exception) { return (0, 0); }
    }

    /// <summary>Redoes 64x64 small thumbnails left by earlier launcher versions. Returns how many were fixed.</summary>
    public static int FixSmallThumbnails()
    {
        int n = 0;
        foreach (var e in LoadIndex().Values)
        {
            string small = PathCase.Resolve(e.Stem + "_SMALL.PNG"), big = PathCase.Resolve(e.Stem + ".PNG");
            if (!File.Exists(small) || !File.Exists(big)) continue;
            try
            {
                if (PngSize(small) == (SmallSize, SmallSize)) continue;
                WriteSmall(big, small); n++;
            }
            catch (Exception) { }
        }
        return n;
    }

    /// <summary>Renames downloads that earlier launcher versions installed under a name cut to 24 characters, so their
    /// files carry the full name the game asks for. Returns how many were renamed.</summary>
    public static int FixCutNames()
    {
        var ix = LoadIndex(); int n = 0;
        foreach (var (key, e) in ix.ToList())
        {
            try
            {
                if (!PathCase.FileExists(e.Stem + ".CMD")) continue;
                var (id, name) = ParseCmd(File.ReadAllBytes(PathCase.Resolve(e.Stem + ".CMD")));
                var stem = Path.Combine(Path.GetDirectoryName(e.Stem)!, $"{id:X8}_{FileName(name)}");
                // (a name that differs only in case is the same file to the game: left as it is)
                if (string.Equals(stem, e.Stem, StringComparison.OrdinalIgnoreCase) || PathCase.FileExists(stem + ".CMD")) continue;
                foreach (var ext in Exts)
                {
                    var from = PathCase.Resolve(e.Stem + ext);
                    if (File.Exists(from)) File.Move(from, PathCase.Resolve(stem + ext));
                }
                ix[key] = e with { Stem = stem }; n++;
            }
            catch (Exception) { /* leave files we can't read or rename as they are */ }
        }
        if (n > 0) SaveIndex(ix);
        return n;
    }

    /// <summary>Comprehensive health check of every creation the game keeps (LOCAL, UPLOAD, DOWNLOAD; characters, karts, tracks):
    /// renames cut-short downloads, redoes small thumbnails, and checks for missing data/pictures, id mismatches,
    /// and duplicate ids. Returns one line per finding; the first line is a summary.</summary>
    public static List<string> Check()
    {
        var notes = new List<string>();
        int renamed = 0, thumbs = 0, n = 0;
        try { renamed = FixCutNames(); } catch (Exception) { }
        try { thumbs = FixSmallThumbnails(); } catch (Exception) { }
        if (renamed > 0) notes.Add($"Renamed {renamed} download(s) to their full names.");
        if (thumbs > 0) notes.Add($"Remade {thumbs} small menu picture(s).");
        foreach (var area in new[] { "LOCAL", "UPLOAD", "DOWNLOAD" })
            foreach (var folder in new[] { "CHARACTER", "VEHICLE", "TRACK" })
            {
                var dir = PathCase.Resolve(Path.Combine(DataDir, area, folder));
                if (!Directory.Exists(dir)) continue;
                var byId = new Dictionary<uint, List<string>>();
                foreach (var cmd in PathCase.Files(dir, "*.CMD"))
                {
                    n++;
                    var stem = cmd[..^4]; var file = Path.GetFileName(stem); var where = $"{area}/{folder}/{file}";
                    if (file.Length < 10 || file[8] != '_' || !uint.TryParse(file[..8], System.Globalization.NumberStyles.HexNumber, null, out var fid))
                    { notes.Add($"{where}: the name doesn't start with an id, so the game can't find it."); continue; }
                    try { var (id, _) = ParseCmd(File.ReadAllBytes(cmd)); if (id != fid) notes.Add($"{where}: named {fid:X8} but its .CMD says {id:X8}."); }
                    catch (Exception) { notes.Add($"{where}: its .CMD (the creation's info) is damaged."); }
                    var dataExt = folder == "TRACK" ? ".TRK" : ".SAV";
                    // (a published track keeps only its info and pictures in UPLOAD: its data stays in LOCAL)
                    if (!(area == "UPLOAD" && folder == "TRACK") && !PathCase.FileExists(stem + dataExt)) notes.Add($"{where}: the creation itself ({dataExt}) is missing.");
                    if (!PathCase.FileExists(stem + ".PNG")) notes.Add($"{where}: no picture (.PNG); it shows blank in the menus.");
                    var data = PathCase.Resolve(stem + dataExt);
                    if (area != "LOCAL" && File.Exists(data))   // the game's own checks of a published creation (CreationDownload)
                        try { if (!CreationDownload.Valid(File.ReadAllBytes(cmd), File.ReadAllBytes(data))) notes.Add($"{where}: its checksums don't match its contents; the game will delete it."); }
                        catch (Exception) { }
                    if (!byId.TryGetValue(fid, out var l)) byId[fid] = l = new();
                    l.Add(file);
                }
                foreach (var (id, files) in byId.Where(k => k.Value.Count > 1))
                    notes.Add($"{area}/{folder}: {string.Join(" and ", files)} share the id {id:X8}; the game may load the wrong one.");
            }
        notes.Insert(0, $"Checked {n} creation(s).{(notes.Count == 0 ? " Everything is in order." : "")}");
        return notes;
    }

    /// <summary>Removes all files for a downloaded creation from the LOCAL folder and updates the index.</summary>
    public static void Remove(RemoteCreation c)
    {
        var ix = LoadIndex();
        if (ix.TryGetValue(c.Id.ToString(), out var e))
        {
            foreach (var ext in Exts) PathCase.DeleteFile(e.Stem + ext);
            ix.Remove(c.Id.ToString()); SaveIndex(ix);
        }
    }
}
