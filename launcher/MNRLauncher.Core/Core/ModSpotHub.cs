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
/// Every file read and made is checked, so game files of another kind end in a message, never in a broken ModSpot. An installed
/// file that is another one than the recipe's is read from the player's disc copy instead, which has the same files. (Some update
/// packages have a changed picture file in them, and repairing from such a package puts that one back.) A picture file that is
/// another one in both places is used as it is if its size is right: the ModSpot then has the player's pictures.</summary>
public static class ModSpotHub
{
    public static string Folder => Path.Combine(Paths.Root, "modspot");
    /// <summary>The player's own ModSpot, made from a design of the ModSpot editor. A folder of its own, so changing between the two and going online makes nothing anew.</summary>
    public static string OwnFolder => Path.Combine(Paths.LauncherData, "modspot-own");
    static readonly object gate = new();

    record Part(string File, long Size, string Sha256, int Code = 0);
    record Header(int Version, Part[] Sources, Part[] Files);

    static byte[] Packed() { using var s = typeof(ModSpotHub).Assembly.GetManifestResourceStream("hub/modspot.hub") ?? throw new InvalidDataException("This launcher has no new ModSpot in it."); var b = new byte[s.Length]; s.ReadExactly(b); return b; }
    static string? id; static string Id => id ??= IdOf(Packed()); internal static string IdOf(byte[] packed) => Convert.ToHexString(SHA256.HashData(packed))[..16];

    /// <summary>The files it replaces, as "DATA/...". They belong together: never some of them with a mod's.</summary>
    public static readonly string[] Files = [.. new[] { "CHUNKS.BIN", "PHYSICS.BIN", "SCENECHUNKS.BIN", "THEME99MODELPACKSTREAMING.BIN", "THEME99MODELPACKSTREAMING.IDX", "THEME99TEXTUREPACK.PERM.BIN", "THEME99TEXTUREPACK.PERM.IDX" }.Select(f => "DATA/WORLD/TRACKSTUDIO/THEME99/" + f), "DATA/ROM/TRACK/0000014A_T99_MODSPOT.TRK"];

    /// <summary>Whether the files of this launcher's ModSpot are here, all of them.</summary>
    public static bool Ready => IsReady(Folder, Id);
    static bool IsReady(string folder, string id)
    {
        try { var stamp = Path.Combine(folder, "version.txt"); return File.Exists(stamp) && File.ReadAllText(stamp).Trim() == id && Files.All(f => File.Exists(Path.Combine([folder, "files", .. f.Split('/')]))); } catch (IOException) { return false; } catch (UnauthorizedAccessException) { return false; }
    }

    /// <summary>The recipe of the player's own ModSpot if that is the one to play in: offline only.</summary>
    static byte[]? Own(Settings s)
    {
        if (s.OnlineEnabled || !s.NewModSpot || s.OwnModSpot.Length == 0) return null;
        try { return ModSpotDesigns.FileOf(s.OwnModSpot, "hub.bin") is { } f ? File.ReadAllBytes(f) : null; } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException) { return null; }
    }
    /// <summary>The recipe of the current ModSpot: the server's (ModSpotServer.cs) or the one in the launcher.</summary>
    static byte[] Current(Settings s) => ModSpotServer.Current(s) ?? Packed();
    static bool OwnReady(Settings s) => Own(s) is { } p && IsReady(OwnFolder, IdOf(p));

    /// <summary>Makes the files of the launcher's own one unless they are here. Returns why it couldn't (the game then has its old ModSpot), or null.</summary>
    public static string? Ensure()
    {
        lock (gate)
        {
            return Ready ? null : Made(Folder, Packed());
        }
    }
    static string? Made(string folder, byte[] packed)
    {
        try { Make(folder, packed); return null; }
        catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException or JsonException or IndexOutOfRangeException or ArgumentException or OverflowException) { return ex.Message; }
    }

    /// <summary>Whether the ModSpot these settings ask for is still to be made.</summary>
    public static bool ToMake(Settings s) => Wanted(s) && !(Own(s) == null ? IsReady(Folder, IdOf(Current(s))) : OwnReady(s));

    /// <summary>Makes the ModSpot these settings ask for, unless it is here. Returns a sentence for the player when the game gets another one, or null.</summary>
    public static string? Ensure(Settings s)
    {
        if (!Wanted(s)) return null;
        string? note = null;
        if (!s.OnlineEnabled && s.OwnModSpot.Length > 0)
        {
            string? why; lock (gate) why = Own(s) is not { } p ? "it isn't on this PC any more, or was never made for the game." : IsReady(OwnFolder, IdOf(p)) ? null : Made(OwnFolder, p);
            if (why == null) return null;
            note = "You have the current ModSpot this time, not your own: " + why;
        }
        if (ModSpotServer.Current(s) is { } now)
        {
            string? why; lock (gate) why = IsReady(Folder, IdOf(now)) ? null : Made(Folder, now);
            if (why == null) return note; note = "You have an older ModSpot this time: " + why;
        }
        return Ensure() is { } old ? "You have the old ModSpot this time: " + old : note;
    }

    public static void Remove() { lock (gate) if (Directory.Exists(Folder)) Directory.Delete(Folder, true); }
    /// <summary>The files of the player's own one; its design stays. (While the game is using them they stay too.)</summary>
    public static void RemoveOwn() { lock (gate) try { if (Directory.Exists(OwnFolder)) Directory.Delete(OwnFolder, true); } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { } }

    /// <summary>Whether the game should have it. Online everyone is in the new ModSpot; the setting is for playing offline.</summary>
    public static bool Wanted(Settings s) => s.OnlineEnabled || s.NewModSpot;

    /// <summary>The game's list of mod folders (the first with a file wins) with this one in it. Online it comes first. Offline
    /// a mod with one of the same files keeps its own ModSpot, and this one stays out as a whole; the player's own one, which they picked, comes first.</summary>
    public static string AddTo(string folders, Settings s, IEnumerable<Mod> mods)
    {
        if (OwnReady(s)) return folders.Length > 0 ? OwnFolder + ";" + folders : OwnFolder;
        if (!Wanted(s) || !(Ready || IsReady(Folder, IdOf(Current(s)))) || !s.OnlineEnabled && mods.Any(m => Files.Any(f => File.Exists(PathCase.Resolve(Path.Combine([m.FilesDir, .. f.Split('/')])))))) return folders;
        return folders.Length > 0 ? Folder + ";" + folders : Folder;
    }

    const string Pictures = "TEXTUREPACK.PERM.BIN";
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
        bool pictures = false;                // some are the player's own
        var src = head.Sources.Select(s =>
        {
            if (!System.Text.RegularExpressions.Regex.IsMatch(s.File, @"^(WORLD/TRACKSTUDIO/THEME\d\d/[A-Z0-9.]+|ROM/TRACK/0000014A_T99_MODSPOT\.TRK)\z")) throw new InvalidDataException("The ModSpot's recipe is damaged.");
            byte[]? mine = null; bool there = false;
            foreach (var usrdir in new[] { Paths.InstalledUsrdir, Path.Combine(Paths.GameData, "USRDIR") })
            {
                var f = PathCase.Resolve(Path.Combine([usrdir, "DATA", .. s.File.Split('/')])); if (!File.Exists(f)) continue;
                there |= usrdir == Paths.InstalledUsrdir; if (new FileInfo(f).Length != s.Size) continue;
                var b = File.ReadAllBytes(f); if (Sha(b) == s.Sha256) return b; mine ??= b;
            }
            if (mine != null && s.File.EndsWith(Pictures)) { pictures = true; return mine; }
            (there ? other : gone).Add(Path.GetFileName(s.File)); return [];
        }).ToArray();
        static string Names(List<string> l, string one, string more) => l.Count == 0 ? "" : (l.Count > 4 ? string.Join(", ", l.Take(3)) + $" and {l.Count - 3} more" : string.Join(" and ", l)) + (l.Count == 1 ? one : more) + " ";
        if (gone.Count + other.Count > 0) throw new InvalidDataException(Names(gone, " isn't in the game's 1.11 update.", " aren't in the game's 1.11 update.") + Names(other, " isn't the 1.11 update's own.", " aren't the 1.11 update's own.") + "\"Repair the 1.11 update\" on the Updates page puts that right, unless your update package has the same changed file in it.");
        foreach (var f in head.Files)
        {
            var b = Build(r.AsSpan(o, f.Code), src, checked((int)f.Size)); o += f.Code; if (Sha(b) != f.Sha256 && !(pictures && f.File.EndsWith(Pictures))) throw new InvalidDataException($"{f.File} didn't come out right.");
            yield return (f.File, b);
        }
    }

    static void Make(string folder, byte[] packed)
    {
        var temp = folder + ".new"; if (Directory.Exists(temp)) Directory.Delete(temp, true);
        try
        {
            foreach (var (file, b) in Made(packed)) { var to = Path.Combine([temp, "files", "DATA", .. file.Split('/')]); Directory.CreateDirectory(Path.GetDirectoryName(to)!); File.WriteAllBytes(to, b); }
            File.WriteAllText(Path.Combine(temp, "version.txt"), IdOf(packed));
            if (Directory.Exists(folder)) Directory.Delete(folder, true);
            Directory.Move(temp, folder);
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
