using System.Net.Http;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace MNRLauncher.Core;

/// <summary>The catalogue of the server the game plays on (our PLGarage add-on, mnrpc/catalog): the community archive
/// and what players share, with search, a type filter, sorting and the packs the archive came in. Creations download
/// from the same server (CreationDownload.Install), so what the Creations page shows is exactly what the game can get.</summary>
public class CatalogApi
{
    static readonly HttpClient Http = MakeHttp();
    static HttpClient MakeHttp()
    {
        var h = new HttpClient { Timeout = TimeSpan.FromSeconds(30) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNR-PC/1.0 (+https://github.com/quackmeansquack/mnr-pc-public)");
        return h;
    }

    readonly string server;
    public CatalogApi(Settings s) { server = CreationDownload.ServerBase(s); }

    /// <summary>The server's address, for the page's description.</summary>
    public string ServerName => new Uri(server).Host;
    public string PreviewUrl(int id) => $"{server}/player_creations/{id}/preview_image.png";

    sealed class Row
    {
        [JsonPropertyName("id")] public int Id { get; set; }
        [JsonPropertyName("name")] public string Name { get; set; } = "";
        [JsonPropertyName("description")] public string? Description { get; set; }
        [JsonPropertyName("type")] public string Type { get; set; } = "";
        [JsonPropertyName("creator")] public string Creator { get; set; } = "";
        [JsonPropertyName("downloads")] public int Downloads { get; set; }
        [JsonPropertyName("created")] public DateTime Created { get; set; }
        [JsonPropertyName("requires_dlc")] public bool RequiresDlc { get; set; }
        [JsonPropertyName("needs_road_trip")] public bool NeedsRoadTrip { get; set; }
    }
    sealed class Page
    {
        [JsonPropertyName("total")] public int Total { get; set; }
        [JsonPropertyName("creations")] public List<Row> Creations { get; set; } = new();
    }
    public sealed class Pack
    {
        [JsonPropertyName("name")] public string Name { get; set; } = "";
        [JsonPropertyName("count")] public int Count { get; set; }
    }

    static RemoteCreation ToRemote(Row r) => new()
    {
        Id = r.Id, Name = r.Name, Description = r.Description, Type = r.Type, Creator = r.Creator,
        CreatedAt = r.Created.ToString("yyyy-MM-dd"), Downloads = new Counts { AllTime = r.Downloads },
        Tags = r.NeedsRoadTrip ? r.RequiresDlc ? "needs Road Trip, uses DLC parts" : "needs Road Trip" : r.RequiresDlc ? "uses DLC parts" : null,
    };

    /// <summary>Whether the server has a catalogue at all (other servers: stock PLGarage and the like).</summary>
    public async Task<bool> Available()
    {
        try { return (await Http.GetStringAsync($"{server}/mnrpc/caps")).Contains("catalog"); } catch (Exception) { return false; }
    }

    /// <summary>One page of the catalogue. type: ANY, CHARACTER, KART, TRACK; sort: newest, oldest, name, downloads.</summary>
    public async Task<SearchResult> Search(string query, string type, string sort, string? pack, int page, int perPage = 24, CancellationToken ct = default)
    {
        var url = $"{server}/mnrpc/catalog?query={Uri.EscapeDataString(query ?? "")}&sort={sort}&page={page}&per_page={perPage}"
                  + (type != "ANY" ? $"&type={type}" : "") + (string.IsNullOrEmpty(pack) ? "" : $"&pack={Uri.EscapeDataString(pack)}");
        var p = JsonSerializer.Deserialize<Page>(await Http.GetStringAsync(url, ct)) ?? new Page();
        return new SearchResult { Total = p.Total, Creations = p.Creations.Select(ToRemote).ToList() };
    }

    /// <summary>The packs the server's archive came in.</summary>
    public async Task<List<Pack>> Packs(CancellationToken ct = default) =>
        JsonSerializer.Deserialize<List<Pack>>(await Http.GetStringAsync($"{server}/mnrpc/packs", ct)) ?? new();

    /// <summary>Every creation of a pack (all its pages).</summary>
    public async Task<List<RemoteCreation>> PackContents(string pack, CancellationToken ct = default)
    {
        var all = new List<RemoteCreation>();
        for (int page = 1; ; page++)
        {
            var r = await Search("", "ANY", "name", pack, page, 100, ct);
            all.AddRange(r.Creations);
            if (r.Creations.Count == 0 || all.Count >= r.Total) return all;
        }
    }
}
