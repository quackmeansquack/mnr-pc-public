using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace MNRLauncher.Core;

/// <summary>The ModSpot everyone is in online can change without a new launcher: the website says which one is the current one,
/// and the launcher gets it before the game starts with Play online on.
///
/// https://mnr.quackcraft.net/modspot/current.json is {"hub": "...", "sig": "..."}. The hub is JSON in a string, so what is signed is
/// exactly what is read: {"format":1,"number":2,"name":"...","author":"...","file":"....hub","size":n,"sha256":"..."}. The file beside it is a
/// recipe like launcher/hub/modspot.hub (ModSpotHub.cs): it holds no file of the game, and can make only the ModSpot's own files.
/// The signature is the server owner's (server/scripts/publish_modspot.py), by a key that is not on the server.
///
/// It is kept in launcher/data/modspot-current. Anything wrong on the way leaves the one the player has.</summary>
public static class ModSpotServer
{
    /// <summary>The number of the ModSpot inside this launcher (launcher/hub/modspot.hub). One from the server counts from the next number on.
    /// When the launcher gets a newer one built in, this becomes its number.</summary>
    public const int BuiltIn = 1;
    const int Format = 1, MostFile = 32 << 20, MostNote = 16 << 10;

    public sealed record Hub(int Format, int Number, string Name, string Author, string File, long Size, string Sha256);
    sealed record Note(string Hub, string Sig);
    static readonly JsonSerializerOptions Json = new() { PropertyNameCaseInsensitive = true };

    // (not constant for the tests only)
    internal static string Url = "https://mnr.quackcraft.net/modspot/", Key = "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEqSTBCcoU1GIopnxAMBR/ElohCng76Ay0NWnElJeW2Vwk9NG5RVsOV+LZ6nNg566pEiAeubEVhHi0bpojK5hxnA==";
    static readonly HttpClient Http = MakeHttp();
    static HttpClient MakeHttp()
    {
        var h = new HttpClient { Timeout = Timeout.InfiniteTimeSpan };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNR-PC/1.0 (+https://github.com/quackmeansquack/mnr-pc-public)");
        return h;
    }

    static string Dir => Path.Combine(Paths.LauncherData, "modspot-current");
    /// <summary>Somebody's own game server has no say in this, and its players have the one in their launcher.</summary>
    static bool Ours(Settings s) => string.Equals(s.ServerAddress.Trim(), new Settings().ServerAddress, StringComparison.OrdinalIgnoreCase);

    /// <summary>What the note says, if the owner signed it and this launcher can use it.</summary>
    static Hub? Read(byte[] note)
    {
        try
        {
            var n = JsonSerializer.Deserialize<Note>(note, Json); if (n?.Hub == null || n.Sig == null) return null;
            using var k = ECDsa.Create(); k.ImportSubjectPublicKeyInfo(Convert.FromBase64String(Key), out _);
            if (!k.VerifyData(Encoding.UTF8.GetBytes(n.Hub), Convert.FromBase64String(n.Sig), HashAlgorithmName.SHA256, DSASignatureFormat.Rfc3279DerSequence)) return null;
            var h = JsonSerializer.Deserialize<Hub>(n.Hub, Json);
            return h is { Format: Format, Number: > 0, Size: > 8 and <= MostFile, Sha256.Length: 64, Name: not null, Author: not null, File: not null } && System.Text.RegularExpressions.Regex.IsMatch(h.File, @"^[0-9a-z]{1,40}\.hub\z") ? h : null;
        }
        catch (Exception ex) when (ex is JsonException or FormatException or CryptographicException) { return null; }
    }
    static bool Right(Hub h, byte[] file) => file.Length == h.Size && Convert.ToHexStringLower(SHA256.HashData(file)) == h.Sha256;

    /// <summary>The one from the server that is kept here, with its recipe, if it is newer than the launcher's.</summary>
    static (Hub Hub, byte[] Packed)? Kept()
    {
        try
        {
            var note = Path.Combine(Dir, "current.json"); if (!File.Exists(note) || Read(File.ReadAllBytes(note)) is not { } h || h.Number <= BuiltIn) return null;
            var b = File.ReadAllBytes(Path.Combine(Dir, h.File)); return Right(h, b) ? (h, b) : null;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return null; }
    }

    /// <summary>The recipe of the current ModSpot if it is one from the server; null = the one in the launcher.</summary>
    internal static byte[]? Current(Settings s) => s.OnlineEnabled && !Ours(s) ? null : Kept()?.Packed;
    /// <summary>The current ModSpot from the server, as far as this PC knows; null = the one in the launcher.</summary>
    public static Hub? Known => Kept()?.Hub;

    /// <summary>Gets the current ModSpot if the server has another one. To be called before the game starts online. Returns a sentence for
    /// the player when there is a new one they don't get, or null. No answer from the server is not worth one: the game says so itself.</summary>
    public static async Task<string?> Update(Settings s, Action<string>? status = null)
    {
        if (!s.OnlineEnabled || !Ours(s)) return null;
        byte[] note; Hub? h;
        try { note = await Get("current.json", MostNote, 4); } catch (Exception ex) when (Failed(ex)) { return null; }
        if ((h = Read(note)) == null || h.Number <= (Known?.Number ?? BuiltIn)) return null;
        try
        {
            status?.Invoke("Getting the new ModSpot…");
            var b = await Get(h.File, (int)h.Size, 60); if (!Right(h, b)) throw new InvalidDataException("the download was damaged.");
            var temp = Dir + ".new"; if (Directory.Exists(temp)) Directory.Delete(temp, true); Directory.CreateDirectory(temp);
            File.WriteAllBytes(Path.Combine(temp, h.File), b); File.WriteAllBytes(Path.Combine(temp, "current.json"), note);
            if (Directory.Exists(Dir)) Directory.Delete(Dir, true); Directory.Move(temp, Dir);
            return null;
        }
        catch (Exception ex) when (Failed(ex)) { return "There is a new ModSpot, but you have the one from before this time: " + (ex is OperationCanceledException ? "the download took too long." : ex.Message); }
    }
    static bool Failed(Exception ex) => ex is HttpRequestException or IOException or OperationCanceledException or InvalidDataException or UnauthorizedAccessException;

    static async Task<byte[]> Get(string file, int most, int seconds)
    {
        using var stop = new CancellationTokenSource(TimeSpan.FromSeconds(seconds));
        using var r = await Http.GetAsync(Url + file, HttpCompletionOption.ResponseHeadersRead, stop.Token); r.EnsureSuccessStatusCode();
        using var from = await r.Content.ReadAsStreamAsync(stop.Token); var m = new MemoryStream(); var b = new byte[1 << 16];
        for (int k; (k = await from.ReadAsync(b, stop.Token)) > 0;) { m.Write(b, 0, k); if (m.Length > most) throw new InvalidDataException("the download was damaged."); }
        return m.ToArray();
    }
}
