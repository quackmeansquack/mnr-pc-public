using System.Buffers.Binary;
using System.IO.MemoryMappedFiles;
using System.Text;

namespace MNRLauncher.Core;

/// <summary>Finds single models and pictures in the player's own copy of the game by their id, for the replay viewer: a replay
/// only says which ids a race used. The packs (karts, drivers, track parts) hold hundreds of megabytes, so they are indexed
/// once per start and read in place.
///
/// A model pack is a row of records: type (4), size (4, twice), 4 more, then the data with the id at +12. A model lists its
/// meshes (count +0x80, distances from +0xC0), a mesh its material (+0), triangles (+0x20) and points (+0x30, 0x40, 0x50); the
/// bones it bends with are named by its palette (+0x78). A picture pack: an index (.IDX: count +0x54, entries of 20 bytes from
/// +0x58: size in the file +4, unpacked +8, the place +12) over heads and pixels, each packed on its own or not, or two files, the heads (PERM) and one block with every picture (TEMP).</summary>
public static class GameModels
{
    const uint Model = 0x6df963b3, Buffer = 0x7a971479, Material = 0xf5f8516f, Palette = 0x982456db, Texture = 0xcdbfa090, Pixels = 0x5e73cdd7;
    readonly record struct Place(int File, long At, int Size, uint Type);
    readonly record struct Picture(int File, long Head, int HeadSize, int PixelFile, long At, int Stored, int Skip, int Size);   // (Stored: bytes in the file, Skip: what comes before the pixels in them)
    sealed class Index
    {
        public readonly List<string> Files = [];
        public readonly Dictionary<uint, Place> Records = [];
        public readonly Dictionary<uint, Picture> Pictures = [];
    }
    static Task<Index>? index;
    static readonly object gate = new();
    static Task<Index> Get() { lock (gate) { if (index == null || index.IsFaulted) index = Task.Run(Build); return index; } }
    /// <summary>Starts reading the packs, so that they are ready by the time a replay asks.</summary>
    public static void Warm() => _ = Get();
    /// <summary>Forgets the packs (the game was updated, or its folder changed).</summary>
    public static void Forget() { lock (gate) index = null; }

    static readonly string[] Folders = ["CHARACTERS/ROBOTOY", "VEHICLES/KART", "VEHICLES/KART/TEXTURES/RESHI", "CHARACTERS/ROBOTOY/TEXTURES/RESHI", "GLOBAL-KART/PARTS/TEXTURES/RESHI", "GLOBAL-KART", "GLOBAL", "FX", "GLOBAL-KART/FE/RACE"];

    static IEnumerable<string> Packs()
    {
        foreach (var root in new[] { RoadTrip.Ready ? RoadTrip.DataDir : "", Path.Combine(Paths.InstalledUsrdir, "DATA"), Path.Combine(Paths.GameData, "USRDIR", "DATA") }.Where(r => r.Length > 0))
        {
            foreach (var f in Folders)
            {
                var d = PathCase.Resolve(Path.Combine(root, f.Replace('/', Path.DirectorySeparatorChar)));
                if (Directory.Exists(d)) foreach (var p in Directory.GetFiles(d).OrderByDescending(p => p, StringComparer.OrdinalIgnoreCase)) yield return p;   // (patches first)
            }
            var studio = PathCase.Resolve(Path.Combine(root, "WORLD", "TRACKSTUDIO"));
            if (Directory.Exists(studio)) foreach (var d in Directory.GetDirectories(studio).OrderBy(d => d, StringComparer.OrdinalIgnoreCase)) foreach (var p in Directory.GetFiles(d)) yield return p;
        }
    }

    static Index Build()
    {
        var x = new Index(); var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var f in Packs())
        {
            var n = Path.GetFileName(f).ToUpperInvariant();
            // the update's copy of a pack stands in for the disc's
            if (!n.EndsWith(".BIN", StringComparison.Ordinal) || !seen.Add(Path.GetFileName(Path.GetDirectoryName(f)) + "/" + n) || new FileInfo(f).Length < 0x100) continue;
            try
            {
                if (n.Contains("MODEL")) ReadModels(x, f);
                else if (n.Contains("TEXTUREPACK") && !n.Contains("PATTERN") && n.EndsWith(".PERM.BIN", StringComparison.Ordinal)) ReadPictures(x, f);   // (patterns are what the game bakes paint from: a replay has the baked pictures)
            }
            catch (Exception) { /* a pack that can't be read is left out */ }
        }
        return x;
    }

    static uint U32(MemoryMappedViewAccessor v, long at) => BinaryPrimitives.ReverseEndianness(v.ReadUInt32(at));
    static MemoryMappedFile Open(string f) => MemoryMappedFile.CreateFromFile(new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete), null, 0, MemoryMappedFileAccess.Read, HandleInheritability.None, false);

    static void ReadModels(Index x, string f)
    {
        long len = new FileInfo(f).Length; using var m = Open(f); using var v = m.CreateViewAccessor(0, len, MemoryMappedFileAccess.Read);
        x.Files.Add(f); int file = x.Files.Count - 1;
        for (long o = 0; o + 0x20 <= len;)
        {
            uint type = U32(v, o), size = U32(v, o + 4); if (type == 0 || size > len - o - 16) break;
            if (type is Model or Buffer or Material or Palette) x.Records.TryAdd(U32(v, o + 0x1c), new Place(file, o, (int)size + 16, type));
            o += 16 + size;
        }
    }

    static void ReadPictures(Index x, string f)
    {
        long len = new FileInfo(f).Length; using var m = Open(f); using var v = m.CreateViewAccessor(0, len, MemoryMappedFileAccess.Read);
        var idx = PathCase.Resolve(f[..^4] + ".IDX"); var temp = PathCase.Resolve(f[..^9] + ".TEMP.BIN");
        x.Files.Add(f); int file = x.Files.Count - 1;
        if (File.Exists(idx))
        {
            var i = File.ReadAllBytes(idx); uint n = BinaryPrimitives.ReadUInt32BigEndian(i.AsSpan(0x54)); var pixels = new Dictionary<uint, (long at, int stored, int size)>(); var heads = new List<(long at, int stored, uint id, uint pixels)>();
            var some = new byte[0x1000]; Span<byte> head = stackalloc byte[0x100];
            for (int k = 0; k < n && 0x58 + 20 * k + 20 <= i.Length; k++)
            {
                uint U(int q) => BinaryPrimitives.ReadUInt32BigEndian(i.AsSpan(0x58 + 20 * k + q));
                long o = U(12); int stored = (int)U(4), size = (int)U(8); if (size == 0) size = stored; if (stored < 0x40 || size < 0x100 || o + stored > len) continue;   // (0: not packed)
                int have = v.ReadArray(o, some, 0, Math.Min(stored, some.Length)); if (Unpack(some.AsSpan(0, have), head) < 0x100) continue;
                uint H(ReadOnlySpan<byte> d, int q) => BinaryPrimitives.ReadUInt32BigEndian(d[q..]);
                uint t = H(head, 0); if (t == Pixels) pixels[H(head, 0x8c)] = (o, stored, size); else if (t == Texture) heads.Add((o, stored, H(head, 0x1c), H(head, 0x74)));
            }
            foreach (var h in heads) if (pixels.TryGetValue(h.pixels, out var p)) x.Pictures.TryAdd(h.id, new Picture(file, h.at, h.stored, file, p.at, p.stored, 0x100, p.size - 0x100));
        }
        else if (File.Exists(temp))
        {
            long tlen = new FileInfo(temp).Length; x.Files.Add(temp);
            for (long o = 0; o + 0x100 <= len; o += 16 + U32(v, o + 4))
            {
                if (U32(v, o) != Texture) continue; uint size = U32(v, o + 0x7c); long at = (long)U32(v, o + 0x78) + U32(v, o + 0x80);   // (its record in the block, and how long that one's head is)
                if (size > 0 && at + size <= tlen) x.Pictures.TryAdd(U32(v, o + 0x1c), new Picture(file, o, 0x100, file + 1, at, (int)size, 0, (int)size));
            }
        }
    }

    /// <summary>Unpacks what the game packed ("PMCQ" with little endian numbers, "QCMP" with big endian ones), as far as there is room and data; other data is copied. Returns how much came out.</summary>
    internal static int Unpack(ReadOnlySpan<byte> b, Span<byte> o)
    {
        var big = b.Length >= 0x40 && BinaryPrimitives.ReadUInt32BigEndian(b) == 0x51434D50;
        if (b.Length < 0x40 || !big && BinaryPrimitives.ReadUInt32BigEndian(b) != 0x504D4351) { int c = Math.Min(b.Length, o.Length); b[..c].CopyTo(o); return c; }
        int i = big ? BinaryPrimitives.ReadInt32BigEndian(b[8..]) : BinaryPrimitives.ReadInt32LittleEndian(b[8..]), n = (int)Math.Min(o.Length, big ? BinaryPrimitives.ReadInt64BigEndian(b[0x18..]) : BinaryPrimitives.ReadInt64LittleEndian(b[0x18..])), p = 0, h = 0; Span<int> lengths = stackalloc int[32], backs = stackalloc int[32];
        while (i < b.Length && p < n)
        {
            int c = b[i++];
            if (c < 32) { int e = Math.Min(Math.Min(c + 1, n - p), b.Length - i); b.Slice(i, e).CopyTo(o[p..]); p += e; i += e; if (e < c + 1) break; continue; }
            int l = c >> 5, f;
            if (l == 1) { l = lengths[c & 31]; f = backs[c & 31]; }
            else { if (i + 2 > b.Length) break; f = (c & 31) << 8 | b[i++]; if (l == 7) l = b[i++]; l++; lengths[h] = l; backs[h] = f; h = h + 1 & 31; }
            if (f < 1 || f > p) return p;
            for (int e = Math.Min(p + l, n); p < e; p++) o[p] = o[p - f];
        }
        return p;
    }

    static byte[] Read(Index x, int file, long at, int size)
    {
        using var f = new FileStream(x.Files[file], FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 1); f.Position = at;
        var b = new byte[size]; f.ReadExactly(b); return b;
    }

    /// <summary>A model with all it needs, as a small pack of its own: the model first, then its materials, triangles, points and palette. Null if this copy of the game doesn't have it.</summary>
    public static async Task<byte[]?> ModelOf(uint id)
    {
        var x = await Get(); if (!x.Records.TryGetValue(id, out var p) || p.Type != Model) return null;
        var m = Read(x, p.File, p.At, p.Size); var d = m.AsMemory(16); var want = new List<uint>();
        uint At(int o) => o >= 0 && o + 4 <= d.Length ? BinaryPrimitives.ReadUInt32BigEndian(d.Span[o..]) : 0;
        want.Add(At(0x78));
        for (int i = 0, n = (int)Math.Min(At(0x80), 256); i < n; i++) { int at = 0xc0 + 4 * i, o = at + (int)At(at) + 0xc; foreach (var k in new[] { 0, 0x20, 0x30, 0x40, 0x50 }) want.Add(At(o + k)); }
        using var all = new MemoryStream(); all.Write(m);
        foreach (var w in want.Distinct()) if (w != id && x.Records.TryGetValue(w, out var q) && q.Type != Model) all.Write(Read(x, q.File, q.At, q.Size));
        return all.ToArray();
    }

    /// <summary>A picture: width, height, mips, format (0 plain, 1, 3 or 5 DXT), all 4 bytes little endian, 48 bytes of name (at +40: format, 1 for a block of colours or 2 for a cube, and 1 for holes, 2 for see-through or 3 for a glow), then the pixels. Null if there is none.</summary>
    public static async Task<byte[]?> PictureOf(uint id)
    {
        var x = await Get(); if (!x.Pictures.TryGetValue(id, out var p)) return null;
        var h = new byte[0x100]; Unpack(Read(x, p.File, p.Head, p.HeadSize), h); int w = BinaryPrimitives.ReadUInt16BigEndian(h.AsSpan(0x5c)), t = BinaryPrimitives.ReadUInt16BigEndian(h.AsSpan(0x5e));
        int dxt = h[0x54] switch { 0 => 0, 1 => 1, 2 => 3, _ => 5 };
        var o = new byte[64 + p.Size]; foreach (var (v, i) in new[] { w, t, h[0x60], dxt }.Select((v, i) => (v, i))) BinaryPrimitives.WriteInt32LittleEndian(o.AsSpan(4 * i), v);
        h.AsSpan(0x2c, 48).CopyTo(o.AsSpan(16)); o[58] = BinaryPrimitives.ReadUInt32BigEndian(h.AsSpan(0x64)) switch { 0x2b068c0a => 1, 0xa3833fde => 2, 0x69dae2d1 => 3, _ => 0 }; var d = new byte[p.Skip + p.Size]; if (Unpack(Read(x, p.PixelFile, p.At, p.Stored), d) < d.Length) return null; d.AsSpan(p.Skip).CopyTo(o.AsSpan(64)); return o;
    }
    /// <summary>(tests) How many records and pictures there are.</summary>
    public static async Task<(int records, int pictures)> Count() { var x = await Get(); return (x.Records.Count, x.Pictures.Count); }
}
