using System.Globalization;
using System.IO.Compression;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>The ModSpots a player makes in the ModSpot editor (launcher/editor, opened with hub=1), a folder each: design.json (what the player drew and placed)
/// and picture.jpg, plus hub.bin after an export or a try in the game: the recipe that makes the game's files from it (<see cref="ModSpotHub"/>).
///
/// A hub file (.mnrhub, a zip) holds the same three. There is no file of the game in it. Of a hub file somebody sent only the design and the picture are taken;
/// the editor reads the design as data and leaves out whatever it doesn't know.</summary>
public static class ModSpotDesigns
{
    // (not in Paths.Root/modspot: that folder is made anew with every new version of the ModSpot)
    static string Dir => Path.Combine(Paths.LauncherData, "modspots");
    const int MaxDesign = 16 << 20, MaxPicture = 8 << 20, MaxRecipe = 64 << 20;
    public const string Extension = ".mnrhub";

    /// <param name="Made">It was made for the game (hub.bin).</param>
    /// <param name="Fresh">... and the design wasn't changed since.</param>
    public sealed record Entry(string Id, string Name, string Author, long Changed, bool Picture, bool Made, bool Fresh);

    static string FolderOf(string id) => Regex.IsMatch(id, "^[a-z0-9-]{1,40}$") ? Path.Combine(Dir, id) : throw new InvalidDataException("There is no such ModSpot.");
    /// <summary>design.json or picture.jpg of one; null if it isn't there.</summary>
    public static string? FileOf(string id, string name) { var f = Path.Combine(FolderOf(id), name); return File.Exists(f) ? f : null; }

    public static List<Entry> List()
    {
        var l = new List<Entry>();
        if (Directory.Exists(Dir)) foreach (var d in Directory.GetDirectories(Dir))
            try
            {
                var f = Path.Combine(d, "design.json"); if (!File.Exists(f)) continue;
                using var j = JsonDocument.Parse(File.ReadAllBytes(f)); var made = Path.Combine(d, "hub.bin"); bool has = File.Exists(made);
                l.Add(new(Path.GetFileName(d), Text(j.RootElement, "name", "ModSpot"), Text(j.RootElement, "author", ""), new DateTimeOffset(File.GetLastWriteTimeUtc(f)).ToUnixTimeMilliseconds(), File.Exists(Path.Combine(d, "picture.jpg")), has, has && File.GetLastWriteTimeUtc(made) >= File.GetLastWriteTimeUtc(f)));
            }
            catch (Exception ex) when (ex is IOException or JsonException or UnauthorizedAccessException or InvalidDataException) { }
        return l;
    }
    static string Text(JsonElement e, string name, string other) => e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String && v.GetString()!.Trim() is { Length: > 0 } s ? s.Length > 60 ? s[..60] : s : other;

    /// <summary>Checks that it is a design as the editor writes them, as far as the launcher has to know.</summary>
    static void Check(byte[] design)
    {
        if (design.Length > MaxDesign) throw new InvalidDataException("The ModSpot is too large.");
        try
        {
            using var j = JsonDocument.Parse(design); var e = j.RootElement;
            if (e.ValueKind == JsonValueKind.Object && e.TryGetProperty("items", out var a) && a.ValueKind == JsonValueKind.Array && e.TryGetProperty("props", out var b) && b.ValueKind == JsonValueKind.Array) return;
        }
        catch (JsonException) { }
        throw new InvalidDataException("That is not a ModSpot.");
    }
    static bool IsJpeg(byte[] b) => b.Length is > 100 and <= MaxPicture && b[0] == 0xFF && b[1] == 0xD8;
    static void Write(string file, byte[] data) { File.WriteAllBytes(file + ".new", data); File.Move(file + ".new", file, true); }

    /// <summary>Saves a design, over the one with that id or as a new one (null). Returns its id.</summary>
    public static string Save(string? id, byte[] design, byte[]? picture)
    {
        Check(design);
        if (string.IsNullOrEmpty(id)) { var n = "hub-" + DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture); id = n; for (int i = 2; Directory.Exists(Path.Combine(Dir, id)); i++) id = n + "-" + i; }
        var dir = FolderOf(id); Directory.CreateDirectory(dir);
        Write(Path.Combine(dir, "design.json"), design); if (picture != null && IsJpeg(picture)) Write(Path.Combine(dir, "picture.jpg"), picture);
        return id;
    }

    public static void Delete(string id) { var d = FolderOf(id); if (Directory.Exists(d)) Directory.Delete(d, true); }

    /// <summary>Keeps what the game's files of one are made from. It is tried out first: what it makes on this PC must be what the editor made.</summary>
    /// <param name="recipe">as js/hub/recipe.js makes it, not packed yet</param>
    public static byte[] Make(string id, byte[] recipe)
    {
        if (FileOf(id, "design.json") == null) throw new IOException("Save the ModSpot first.");
        if (recipe.Length > MaxRecipe) throw new InvalidDataException("The ModSpot is too large.");
        var packed = ModSpotHub.Pack(recipe); ModSpotHub.Try(packed); Write(Path.Combine(FolderOf(id), "hub.bin"), packed); return packed;
    }

    /// <summary>Writes the hub file and its pictures into a folder of their own in the MNR folder's "exports" and shows it.</summary>
    public static string Export(string id, byte[] recipe, IReadOnlyList<byte[]> pictures)
    {
        var packed = Make(id, recipe); var design = File.ReadAllBytes(FileOf(id, "design.json")!); string name; using (var j = JsonDocument.Parse(design)) name = Text(j.RootElement, "name", "ModSpot");
        name = ModManager.SafeName(name).TrimEnd('.', ' '); if (name.Length == 0) name = "ModSpot";
        var to = Path.Combine(Paths.Root, "exports", name); Directory.CreateDirectory(to); var hub = Path.Combine(to, name + Extension);
        using (var f = File.Create(hub + ".new")) using (var z = new ZipArchive(f, ZipArchiveMode.Create))
        {
            void Add(string n, byte[] b, CompressionLevel how) { using var s = z.CreateEntry(n, how).Open(); s.Write(b); }
            Add("design.json", design, CompressionLevel.SmallestSize); Add("hub.bin", packed, CompressionLevel.NoCompression); if (pictures.Count > 0 && IsJpeg(pictures[0])) Add("picture.jpg", pictures[0], CompressionLevel.NoCompression);
        }
        File.Move(hub + ".new", hub, true);
        for (int i = 0; i < Math.Min(pictures.Count, 6); i++) if (IsJpeg(pictures[i])) Write(Path.Combine(to, $"{name} {i + 1}.jpg"), pictures[i]);
        Platform.Platform.Current.RevealFile(hub);
        return Path.GetFileName(hub);
    }

    /// <summary>Takes in a hub file somebody made, as a ModSpot of the player's own. Returns its id.</summary>
    public static string Import(byte[] file)
    {
        try
        {
            using var z = new ZipArchive(new MemoryStream(file), ZipArchiveMode.Read);
            byte[]? Read(string n, int most)
            {
                if (z.GetEntry(n) is not { } e) return null; using var s = e.Open(); var m = new MemoryStream(); var b = new byte[1 << 16];
                for (int k; (k = s.Read(b)) > 0;) { m.Write(b, 0, k); if (m.Length > most) throw new InvalidDataException("It is too large to be a ModSpot."); }   // (what the file says about its size proves nothing)
                return m.ToArray();
            }
            return Save(null, Read("design.json", MaxDesign) ?? throw new InvalidDataException("There is no ModSpot in it."), Read("picture.jpg", MaxPicture));
        }
        catch (InvalidDataException ex) when (ex.InnerException != null || ex.StackTrace?.Contains("ZipArchive") == true) { throw new InvalidDataException("It is not a hub file, or it is damaged."); }
    }
}
