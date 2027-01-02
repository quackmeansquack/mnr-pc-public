using System.IO.Compression;
using System.Security.Cryptography;
using System.Text.Json;

namespace MNRLauncher.Core;

/// <summary>The new ModSpot: the game's own hub with an island of roads and a kart park behind its bridge.
///
/// It is made on the player's PC from their own game files. launcher/hub/modspot.hub (a resource of this library) says how
/// each of its eight files is put together: which parts of the player's files go where, and what is new (the roads, kerbs
/// and walls, where the props stand, the AI karts' routes). It holds no model, picture or other file of the game. The files go into a folder of their own
/// (<see cref="Folder"/>), laid out like a mod; the game's files stay as they are, and without the folder the game has its old ModSpot.
///
/// The recipe: "MNRHUB1\n", then Brotli of: the length of a JSON header (4 bytes, little endian), the header (the files it
/// reads and makes, with sizes and SHA-256), then for each file made its steps. A step is a byte and numbers of 7 bits a byte:
///   0 n bytes...              new bytes
///   1 file at n               a part of one of the player's files
///   2 file at n flags gain    a picture of theirs: flags 1 = without its alpha half, 2 = its colours times gain (8 bytes, always there), 4 = with an alpha half
/// Every file read and made is checked, so game files of another kind end in a message, never in a broken ModSpot.</summary>
public static class ModSpotHub
{
    public static string Folder => Path.Combine(Paths.Root, "modspot");
    static string Stamp => Path.Combine(Folder, "version.txt");
    static readonly object gate = new();

    record Part(string File, long Size, string Sha256, int Code = 0);
    record Header(int Version, Part[] Sources, Part[] Files);

    static byte[] Packed() { using var s = typeof(ModSpotHub).Assembly.GetManifestResourceStream("hub/modspot.hub") ?? throw new InvalidDataException("This launcher has no new ModSpot in it."); var b = new byte[s.Length]; s.ReadExactly(b); return b; }
    static string? id; static string Id => id ??= Convert.ToHexString(SHA256.HashData(Packed()))[..16];

    /// <summary>The files it replaces, as "DATA/...". They belong together: never some of them with a mod's.</summary>
    public static readonly string[] Files = [.. new[] { "CHUNKS.BIN", "PHYSICS.BIN", "SCENECHUNKS.BIN", "THEME99MODELPACKSTREAMING.BIN", "THEME99MODELPACKSTREAMING.IDX", "THEME99TEXTUREPACK.PERM.BIN", "THEME99TEXTUREPACK.PERM.IDX" }.Select(f => "DATA/WORLD/TRACKSTUDIO/THEME99/" + f), "DATA/ROM/TRACK/0000014A_T99_MODSPOT.TRK"];

    /// <summary>Whether the files of this launcher's ModSpot are here, all of them.</summary>
    public static bool Ready
    {
        get { try { return File.Exists(Stamp) && File.ReadAllText(Stamp).Trim() == Id && Files.All(f => File.Exists(Path.Combine([Folder, "files", .. f.Split('/')]))); } catch (IOException) { return false; } catch (UnauthorizedAccessException) { return false; } }
    }

    /// <summary>Makes the files unless they are here. Returns why it couldn't (the game then has its old ModSpot), or null.</summary>
    public static string? Ensure()
    {
        lock (gate)
        {
            if (Ready) return null;
            try { Make(); return null; }
            catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException or JsonException or IndexOutOfRangeException or ArgumentException or OverflowException) { return ex.Message; }
        }
    }

    public static void Remove() { lock (gate) if (Directory.Exists(Folder)) Directory.Delete(Folder, true); }

    /// <summary>Whether the game should have it. Online everyone is in the new ModSpot; the setting is for playing offline.</summary>
    public static bool Wanted(Settings s) => s.OnlineEnabled || s.NewModSpot;

    /// <summary>The game's list of mod folders (the first with a file wins) with this one in it. Online it comes first. Offline
    /// a mod with one of the same files keeps its own ModSpot, and this one stays out as a whole.</summary>
    public static string AddTo(string folders, Settings s, IEnumerable<Mod> mods)
    {
        if (!Wanted(s) || !Ready || !s.OnlineEnabled && mods.Any(m => Files.Any(f => File.Exists(PathCase.Resolve(Path.Combine([m.FilesDir, .. f.Split('/')])))))) return folders;
        return folders.Length > 0 ? Folder + ";" + folders : Folder;
    }

    const int MostRecipe = 128 << 20, MostFile = 128 << 20;
    /// <summary>A recipe as it is kept: what js/hub/recipe.js makes, packed.</summary>
    internal static byte[] Pack(byte[] recipe)
    {
        var m = new MemoryStream(); m.Write("MNRHUB1\n"u8);
        using (var z = new BrotliStream(m, new BrotliCompressionOptions { Quality = 9 }, true)) z.Write(recipe);
        return m.ToArray();
    }
    /// <summary>Makes the files of a recipe in memory only: throws when it doesn't work with the game files of this PC.</summary>
    internal static void Try(byte[] packed) { int n = 0; foreach (var _ in Made(packed)) n++; if (n != Files.Length) throw new InvalidDataException("The ModSpot's recipe is not complete."); }

    /// <summary>The files a recipe makes, one after the other, each checked. Whoever wrote the recipe, it can make nothing but the ModSpot's own files (<see cref="Files"/>), each once.</summary>
    static IEnumerable<(string File, byte[] Data)> Made(byte[] p)
    {
        if (!p.AsSpan(0, 8).SequenceEqual("MNRHUB1\n"u8)) throw new InvalidDataException("The new ModSpot's recipe is damaged.");
        byte[] r; using (var z = new BrotliStream(new MemoryStream(p, 8, p.Length - 8), CompressionMode.Decompress))
        {
            var m = new MemoryStream(); var b = new byte[1 << 16]; for (int k; (k = z.Read(b)) > 0;) { m.Write(b, 0, k); if (m.Length > MostRecipe) throw new InvalidDataException("The ModSpot's recipe is too large."); }
            r = m.ToArray();
        }
        int hn = BitConverter.ToInt32(r, 0), o = 4 + hn; var head = JsonSerializer.Deserialize<Header>(r.AsSpan(4, hn), new JsonSerializerOptions { PropertyNameCaseInsensitive = true })!;
        if (head.Files.Length != head.Files.Select(f => f.File).Distinct().Count() || head.Files.Any(f => !Files.Contains("DATA/" + f.File) || f.Size is < 0 or > MostFile || f.Code < 0)) throw new InvalidDataException("The ModSpot's recipe is damaged.");
        List<string> gone = [], other = [];   // all of them, so the player hears it once
        var src = head.Sources.Select(s =>
        {
            if (!System.Text.RegularExpressions.Regex.IsMatch(s.File, @"^(WORLD/TRACKSTUDIO/THEME\d\d/[A-Z0-9.]+|ROM/TRACK/0000014A_T99_MODSPOT\.TRK)\z")) throw new InvalidDataException("The ModSpot's recipe is damaged.");
            var f = PathCase.Resolve(Path.Combine([Paths.InstalledUsrdir, "DATA", .. s.File.Split('/')])); if (!File.Exists(f)) { gone.Add(Path.GetFileName(s.File)); return []; }
            var b = new FileInfo(f).Length == s.Size ? File.ReadAllBytes(f) : []; if (Sha(b) != s.Sha256) other.Add(Path.GetFileName(s.File));
            return b;
        }).ToArray();
        static string Names(List<string> l, string one, string more) => l.Count == 0 ? "" : (l.Count > 4 ? string.Join(", ", l.Take(3)) + $" and {l.Count - 3} more" : string.Join(" and ", l)) + (l.Count == 1 ? one : more) + " ";
        if (gone.Count + other.Count > 0) throw new InvalidDataException(Names(gone, " isn't in the game's 1.11 update.", " aren't in the game's 1.11 update.") + Names(other, " isn't the 1.11 update's own.", " aren't the 1.11 update's own.") + "\"Repair the 1.11 update\" on the Updates page puts that right.");
        foreach (var f in head.Files)
        {
            var b = Build(r.AsSpan(o, f.Code), src, checked((int)f.Size)); o += f.Code; if (Sha(b) != f.Sha256) throw new InvalidDataException($"{f.File} didn't come out right.");
            yield return (f.File, b);
        }
    }

    static void Make()
    {
        var temp = Folder + ".new"; if (Directory.Exists(temp)) Directory.Delete(temp, true);
        try
        {
            foreach (var (file, b) in Made(Packed())) { var to = Path.Combine([temp, "files", "DATA", .. file.Split('/')]); Directory.CreateDirectory(Path.GetDirectoryName(to)!); File.WriteAllBytes(to, b); }
            File.WriteAllText(Path.Combine(temp, "version.txt"), Id);
            if (Directory.Exists(Folder)) Directory.Delete(Folder, true);
            Directory.Move(temp, Folder);
        }
        finally { if (Directory.Exists(temp)) Directory.Delete(temp, true); }
    }
    static string Sha(byte[] b) => Convert.ToHexStringLower(SHA256.HashData(b));

    static byte[] Build(ReadOnlySpan<byte> code, byte[][] src, int size)
    {
        var d = new byte[size]; int n = 0, i = 0;
        static int Num(ReadOnlySpan<byte> c, ref int i) { int v = 0; for (int s = 0; ; s += 7) { byte b = c[i++]; v |= (b & 127) << s; if (b < 128) return v; } }
        while (i < code.Length)
        {
            int op = code[i++];
            if (op == 0) { int k = Num(code, ref i); code.Slice(i, k).CopyTo(d.AsSpan(n)); i += k; n += k; continue; }
            int f = code[i++], at = Num(code, ref i), len = Num(code, ref i); var part = src[f].AsSpan(at, len);
            if (op == 1) { part.CopyTo(d.AsSpan(n)); n += len; continue; }
            int flags = code[i++]; double gain = BitConverter.ToDouble(code.Slice(i, 8)); i += 8;
            var q = part.ToArray(); if ((flags & 1) != 0) q = Opaque(q); if ((flags & 2) != 0) Dim(q, (flags & 4) != 0 ? 16 : 8, gain);
            q.CopyTo(d, n); n += q.Length;
        }
        return n == size ? d : throw new InvalidDataException("The new ModSpot's recipe is damaged.");
    }

    static int Le(byte[] d, int o) => d[o] | d[o + 1] << 8;
    static void Le(byte[] d, int o, int v) { d[o] = (byte)v; d[o + 1] = (byte)(v >> 8); }

    /// <summary>A DXT5 picture as DXT1: the colour half of each block, in the order that means no see-through points.</summary>
    static byte[] Opaque(byte[] src)
    {
        var d = new byte[src.Length / 2];
        for (int o = 0, q = 0; o + 16 <= src.Length; o += 16, q += 8)
        {
            Array.Copy(src, o + 8, d, q, 8); int x = Le(d, q), y = Le(d, q + 2);
            if (x < y) { Le(d, q, y); Le(d, q + 2, x); for (int i = 4; i < 8; i++) d[q + i] ^= 0x55; } else if (x == y) Array.Clear(d, q + 4, 4);
        }
        return d;
    }

    /// <summary>The colours of a DXT picture times gain: the two of each block, which then may have to change places.</summary>
    static void Dim(byte[] d, int block, double gain)
    {
        int Q(int c) { int S(int v, int max) => Math.Min(max, (int)Math.Floor(v * gain + .5)); return S(c >> 11, 31) << 11 | S(c >> 5 & 63, 63) << 5 | S(c & 31, 31); }
        for (int o = block - 8; o + 8 <= d.Length; o += block)
        {
            int a = Le(d, o), b = Le(d, o + 2), x = Q(a), y = Q(b); bool four = a > b;
            if (four != x > y || x == y && four) { if (x == y) Array.Clear(d, o + 4, 4); else if (four) { (x, y) = (y, x); for (int i = 4; i < 8; i++) d[o + i] ^= 0x55; } else y = x; }
            Le(d, o, x); Le(d, o + 2, y);
        }
    }
}
