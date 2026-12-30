using System.IO.Compression;
using System.Text;
using SkiaSharp;

namespace MNRLauncher.Core;

/// <summary>Imports the tracks a player made in ModNation Racers: Road Trip (PS Vita) as tracks of their own.
///
/// The Vita game saves a track in the PS3 game's format, four files each (.TRK, .CMD, .PNG, _SMALL.PNG), in its save's
/// DATA/LOCAL/TRACK. Tracks it downloaded (DATA/DOWNLOAD-NGP, DATA/DOWNLOAD-PS3) are other players' and are left out, by what
/// the info file says, wherever the files are. The save must be decrypted already: an encrypted one has no info file to read.
///
/// The files come from outside, so they are only read, with bounds on their number and size, and both of the game's checksums
/// must hold. The track gets the next free number and a mark (<see cref="Marked"/>) in bytes of its header that the game leaves
/// zero and the track editor keeps: the server leaves marked tracks out of its Hot Lap pick.</summary>
public static class VitaImport
{
    const int MaxTrack = 8 << 20, MaxCmd = 64 << 10, MaxPng = 4 << 20, MaxLook = 50000, MaxTracks = 200, MaxDepth = 12;
    const int MarkAt = 0x28;
    static readonly byte[] Mark = "VITA"u8.ToArray();

    /// <summary>What an import did: the names of the tracks added, those there already, how many are other players', and
    /// what couldn't be read (a sentence each).</summary>
    public sealed class Result
    {
        public List<string> Added { get; } = new();
        public List<string> Had { get; } = new();
        public int Others { get; set; }
        public List<string> Failed { get; } = new();
    }

    sealed record Source(string Name, long Length, Func<byte[]> Read);

    /// <summary>Whether a track file (.TRK) came from the Vita.</summary>
    public static bool Marked(ReadOnlySpan<byte> trk) => trk.Length >= 0x40 && trk[..4].SequenceEqual("QCMP"u8) && trk.Slice(MarkAt, 4).SequenceEqual(Mark);

    /// <summary>Adds every track of the player's own in a folder (a track folder, the Vita save, or a folder holding it) or a
    /// .zip of one. <paramref name="player"/>: the name the tracks carry from now on (empty: the one they have).</summary>
    public static Result Import(string path, string player = "")
    {
        if (File.Exists(path)) { using var zip = ZipFile.OpenRead(path); return Add(InZip(zip), player); }
        if (Directory.Exists(path)) return Add(InFolder(path), player);
        throw new FileNotFoundException("Not found: " + path);
    }

    static bool Wanted(string name) => Path.GetExtension(name).ToUpperInvariant() is ".TRK" or ".CMD" or ".PNG";

    static List<Source> InZip(ZipArchive zip)
    {
        if (zip.Entries.Count > MaxLook) throw new InvalidDataException("There are too many files in this zip. Zip only the Road Trip save.");
        return zip.Entries.Where(e => Wanted(e.FullName)).Select(e => new Source(e.FullName.Replace('\\', '/'), e.Length, () =>
        {
            using var s = e.Open(); var b = new byte[e.Length];   // (the length is checked before; a zip that lies about it ends here)
            s.ReadExactly(b); if (s.ReadByte() >= 0) throw new InvalidDataException("the zip is damaged."); return b;
        })).ToList();
    }

    static List<Source> InFolder(string root)
    {
        var list = new List<Source>(); int looked = 0;
        var opt = new EnumerationOptions { RecurseSubdirectories = true, MaxRecursionDepth = MaxDepth, IgnoreInaccessible = true, AttributesToSkip = FileAttributes.ReparsePoint };
        foreach (var f in new DirectoryInfo(root).EnumerateFiles("*", opt))
        {
            if (++looked > MaxLook) throw new InvalidDataException("There are too many files in this folder. Pick the Road Trip save itself.");
            if (Wanted(f.Name)) list.Add(new(Path.GetRelativePath(root, f.FullName).Replace('\\', '/'), f.Length, () => File.ReadAllBytes(f.FullName)));
        }
        return list;
    }

    static uint U32(byte[] c, int o) => (uint)(c[o] << 24 | c[o + 1] << 16 | c[o + 2] << 8 | c[o + 3]);
    static ulong DataCheck(byte[] cmd) => (ulong)U32(cmd, 0x50) << 32 | U32(cmd, 0x54);

    static Result Add(List<Source> files, string player)
    {
        var by = files.GroupBy(f => f.Name, StringComparer.OrdinalIgnoreCase).ToDictionary(g => g.Key, g => g.First(), StringComparer.OrdinalIgnoreCase);
        var tracks = by.Values.Where(f => f.Name.EndsWith(".TRK", StringComparison.OrdinalIgnoreCase)).OrderBy(f => f.Name, StringComparer.OrdinalIgnoreCase).ToList();
        if (tracks.Count == 0) throw new InvalidDataException("No tracks here. A Road Trip save keeps them in DATA/LOCAL/TRACK, as .TRK and .CMD files.");
        var r = new Result(); HashSet<ulong>? have = null;
        foreach (var t in tracks)
        {
            var stem = t.Name[..^4]; var shown = Path.GetFileName(stem); if (shown.Length > 9 && shown[8] == '_') shown = shown[9..];
            try
            {
                if (!by.TryGetValue(stem + ".CMD", out var c)) throw new InvalidDataException("its info file (.CMD) is missing.");
                if (t.Length > MaxTrack || c.Length > MaxCmd) throw new InvalidDataException("it is too big for a track.");
                var cmd = c.Read(); var trk = t.Read();
                if (cmd.Length < 0xB8 || U32(cmd, 0) != 0xBFDB1ACD || trk.Length < 0x40 || !trk.AsSpan(0, 4).SequenceEqual("QCMP"u8))
                    throw new InvalidDataException("it isn't a track the game can read. An encrypted Vita save has to be decrypted first.");
                bool sound; try { sound = CreationDownload.Valid(cmd, trk); } catch (Exception e) when (e is ArgumentException or IndexOutOfRangeException or OverflowException) { sound = false; }
                if (!sound) throw new InvalidDataException("it is damaged (its checksums don't match).");
                if (U32(cmd, 0x84) != 1) throw new InvalidDataException("it isn't a track.");
                if (U32(cmd, 0x88) is not (0 or 2)) { r.Others++; continue; }   // 0 made here, 2 made here and shared; the rest is someone else's
                if (r.Added.Count >= MaxTracks) throw new InvalidDataException($"only {MaxTracks} tracks are added at a time. Import again for the rest.");

                Mark.CopyTo(trk, MarkAt);
                var check = CreationDownload.Crc64(trk);
                var name = Encoding.UTF8.GetString(Encoding.Latin1.GetBytes(CreationDownload.TextInCmd(cmd, 0))); if (name.Length == 0) name = shown;
                have ??= Checks();
                if (!have.Add(check)) { r.Had.Add(name); continue; }

                for (int i = 0; i < 8; i++) cmd[0x50 + i] = (byte)(check >> (56 - 8 * i));
                var me = TrackEditor.PlayerId().ToString(); var by_ = player.Length > 0 ? player : CreationDownload.TextInCmd(cmd, 2);
                var made = CreationDownload.Rebuild(cmd, new Dictionary<string, string>
                {   // the ids of the Vita's own server mean nothing here; whose track it was made from stays readable
                    ["id"] = CreationLibrary.FreeId().ToString(), ["player_id"] = me, ["original_player_id"] = me, ["username"] = by_, ["original_player_username"] = by_,
                    ["parent_creation_name"] = CreationDownload.TextInCmd(cmd, 3), ["parent_player_username"] = CreationDownload.TextInCmd(cmd, 4),
                }, 0);
                var id = TrackEditor.Save(trk, made, Picture(by, stem), null);
                CreationLibrary.SetMine(CreationLibrary.Scan([]).Where(x => x is { Area: "LOCAL", Kind: "Track" } && x.Id == id), true);
                r.Added.Add(name);
            }
            catch (Exception e) when (e is InvalidDataException or IOException or UnauthorizedAccessException) { r.Failed.Add($"{shown}: {e.Message}"); }
        }
        if (r.Added.Count > 0) CreationInstaller.FixLargePreviews();
        return r;
    }

    /// <summary>The track's picture, if it is one that can be read.</summary>
    static byte[]? Picture(Dictionary<string, Source> by, string stem)
    {
        foreach (var end in new[] { ".PNG", "_SMALL.PNG" })
            if (by.TryGetValue(stem + end, out var p) && p.Length <= MaxPng)
                try { var b = p.Read(); if (IsPicture(b)) return b; } catch (Exception e) when (e is IOException or InvalidDataException or UnauthorizedAccessException) { }
        return null;
    }

    static bool IsPicture(byte[] b)
    {
        if (b.Length < 24 || !b.AsSpan(0, 8).SequenceEqual(new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A })) return false;
        try { var i = SKBitmap.DecodeBounds(b); return i.Width is > 0 and <= 2048 && i.Height is > 0 and <= 2048; } catch (Exception) { return false; }
    }

    /// <summary>The checksums of the player's own tracks, so the same one isn't added twice.</summary>
    static HashSet<ulong> Checks()
    {
        var set = new HashSet<ulong>();
        foreach (var c in CreationLibrary.Scan([]).Where(c => c is { Area: "LOCAL", Kind: "Track" }))
            if (c.Files.FirstOrDefault(f => f.EndsWith(".CMD", StringComparison.OrdinalIgnoreCase)) is { } f)
                try { var b = File.ReadAllBytes(f); if (b.Length >= 0xB8) set.Add(DataCheck(b)); } catch (IOException) { }
        return set;
    }
}
