using System.Net.Http;
using System.Text.Json;

namespace MNRLauncher.Core;

/// <summary>Who is online on the server, for the Play page: the website's public GET /api/online,
/// {"up": true, "count": n, "players": [{"name": "...", "where": "Racing", "since": unix}]} (names and places only;
/// where is one of Racing, Kart Park, ModSpot, Online, In menus). Only the server at
/// mnr.quackcraft.net has it; for any other server the Play page shows nothing.</summary>
public static class OnlinePlayers
{
    public sealed record Player(string Name, string Where);
    /// <summary>Up = false: the server is down or its status can't be read (then Count 0, no players).</summary>
    public sealed record List(int Count, IReadOnlyList<Player> Players, bool Up = true);

    static readonly HttpClient Http = MakeHttp();
    static HttpClient MakeHttp()
    {
        var h = new HttpClient { Timeout = TimeSpan.FromSeconds(10) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNR-PC/1.0 (+https://github.com/quackmeansquack/mnr-pc-public)");
        return h;
    }

    /// <summary>The endpoint for the configured server; null when the server has none.</summary>
    public static string? Url(Settings s) =>
        string.Equals(s.ServerAddress.Trim(), "mnr.quackcraft.net", StringComparison.OrdinalIgnoreCase) ? "https://mnr.quackcraft.net/api/online" : null;

    /// <summary>Parses the endpoint's JSON; null if it isn't that shape. A missing count is the list's length.</summary>
    public static List? Parse(string json)
    {
        try
        {
            using var d = JsonDocument.Parse(json);
            var r = d.RootElement;
            if (r.ValueKind != JsonValueKind.Object) return null;
            var players = new System.Collections.Generic.List<Player>();
            if (r.TryGetProperty("players", out var arr) && arr.ValueKind == JsonValueKind.Array)
                foreach (var p in arr.EnumerateArray())
                {
                    if (p.ValueKind == JsonValueKind.String) { players.Add(new Player(p.GetString() ?? "", "")); continue; }
                    if (p.ValueKind != JsonValueKind.Object) continue;
                    string S(string k) => p.TryGetProperty(k, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? "" : "";
                    if (S("name") is { Length: > 0 } n) players.Add(new Player(n, S("where")));
                }
            int count = r.TryGetProperty("count", out var c) && c.ValueKind == JsonValueKind.Number && c.TryGetInt32(out var i) ? i : players.Count;
            if (!r.TryGetProperty("count", out _) && !r.TryGetProperty("players", out _)) return null;
            bool up = !(r.TryGetProperty("up", out var u) && u.ValueKind == JsonValueKind.False);
            return new List(Math.Max(count, players.Count), players, up);
        }
        catch (JsonException) { return null; }
    }

    /// <summary>Fetches the list; null when the server has no list or can't be reached.</summary>
    public static async Task<List?> Fetch(Settings s, CancellationToken ct = default)
    {
        if (Url(s) is not string url) return null;
        try { return Parse(await Http.GetStringAsync(url, ct)); }
        catch (Exception) { return null; }
    }

    /// <summary>The Play page's text: "3 players online: A (Modspot), B, C"; "Nobody is online right now".</summary>
    public static string Describe(List l, int max = 12)
    {
        if (!l.Up) return "The server is down right now.";
        if (l.Count == 0) return "Nobody is online right now.";
        var head = l.Count == 1 ? "1 player online" : $"{l.Count} players online";
        if (l.Players.Count == 0) return head + ".";
        var names = l.Players.Take(max).Select(p => p.Where.Length > 0 ? $"{p.Name} ({p.Where})" : p.Name).ToList();
        var more = l.Count - names.Count;
        return $"{head}: {string.Join(", ", names)}" + (more > 0 ? $" and {more} more" : "");
    }
}
