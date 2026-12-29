using System.Buffers.Binary;

namespace MNRLauncher.Core;

/// <summary>Finds the character a racer drives as, by the number the game gives the pictures it bakes for it (DATA\COMPOSITES, and in
/// every replay): the file says which eyes and which mouth the racer has and where they sit, which the baked picture alone doesn't.
///
/// The number is a CRC-64 (Jones, from 0) over every part of the character, in the order the game keeps them in memory, and the four numbers before the first part.</summary>
public static class GameCharacters
{
    const uint Part = 0x5288bf5b; const int PartSize = 0x114, Largest = 1 << 20;
    static readonly Dictionary<string, (DateTime at, ulong key)> seen = [];
    static readonly object gate = new();

    /// <summary>The game's own characters, then the player's and those that came from the server.</summary>
    static IEnumerable<string> Files() => new[]
    {
        Path.Combine(Paths.InstalledUsrdir, "DATA", "ROM", "CHARACTER"), Path.Combine(Paths.GameData, "USRDIR", "DATA", "ROM", "CHARACTER"),
        Path.Combine(Paths.CreationsData, "LOCAL", "CHARACTER"), Path.Combine(Paths.CreationsData, "DOWNLOAD", "CHARACTER"),
    }.Select(d => PathCase.Resolve(d)).Where(Directory.Exists).SelectMany(d => PathCase.Files(d, "*.SAV"));

    /// <summary>A character's file as the game keeps it, or null if this copy of the game doesn't have it.</summary>
    public static byte[]? Of(ulong key)
    {
        if (key == 0) return null;
        lock (gate)
        {
            foreach (var f in Files())
            {
                try
                {
                    var at = File.GetLastWriteTimeUtc(f);
                    if (!seen.TryGetValue(f, out var k) || k.at != at) seen[f] = k = (at, new FileInfo(f).Length <= Largest ? KeyOf(File.ReadAllBytes(f)) : 0);
                    if (k.key == key) return File.ReadAllBytes(f);
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
            }
            return null;
        }
    }

    /// <summary>The number of a character's pictures, 0 if the file isn't one.</summary>
    public static ulong KeyOf(byte[] file)
    {
        if (file.Length < 0x40) return 0;
        var size = BinaryPrimitives.ReadUInt32BigEndian(file) == 0x51434D50 ? BinaryPrimitives.ReadInt64BigEndian(file.AsSpan(0x18)) : file.Length; if (size is < PartSize or > Largest) return 0;
        var d = new byte[size]; if (GameModels.Unpack(file, d) != size) return 0;
        ulong crc = 0; var first = -1;
        for (var a = 16; a + PartSize <= d.Length;)
        {
            if (BinaryPrimitives.ReadUInt32BigEndian(d.AsSpan(a)) != Part) { a += 4; continue; }
            if (first < 0) first = a;
            crc = CreationDownload.Crc64(d.AsSpan(a + 0x50, 0x94), crc); crc = CreationDownload.Crc64(d.AsSpan(a + 0xfc, 0x18), crc); a += PartSize; // (its last six numbers come right after the others in memory)
        }
        return first < 0 ? 0 : CreationDownload.Crc64(d.AsSpan(first - 16, 16), crc);
    }
}