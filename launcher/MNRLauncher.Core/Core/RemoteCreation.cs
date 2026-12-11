using System.Collections.Generic;
using System.Text.Json.Serialization;

namespace MNRLauncher.Core;

/// <summary>Download count statistics broken down by time period.</summary>
public class Counts
{
    [JsonPropertyName("all_time")] public int AllTime { get; set; }
    [JsonPropertyName("this_week")] public int ThisWeek { get; set; }
}

/// <summary>A creation on the server, as the Browse page lists it.</summary>
public class RemoteCreation
{
    [JsonPropertyName("playerCreationId")] public int Id { get; set; }
    /// <summary>Alternative id field; merged into Id if Id is 0.</summary>
    [JsonPropertyName("id")] public int AltId { set { if (Id == 0) Id = value; } get => Id; }
    /// <summary>The creation's title as listed.</summary>
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    /// <summary>The creation's description text.</summary>
    [JsonPropertyName("description")] public string? Description { get; set; }
    /// <summary>Star rating string (e.g. "4.5").</summary>
    [JsonPropertyName("rating")] public string? Rating { get; set; }
    /// <summary>The username of the creation's creator.</summary>
    [JsonPropertyName("creatorUsername")] public string Creator { get; set; } = "";
    /// <summary>The creation type: "CHARACTER", "KART", or "TRACK".</summary>
    [JsonPropertyName("type")] public string Type { get; set; } = "";
    /// <summary>Comma-separated tags associated with the creation.</summary>
    [JsonPropertyName("tags")] public string? Tags { get; set; }
    /// <summary>ISO 8601 creation timestamp.</summary>
    [JsonPropertyName("createdAt")] public string? CreatedAt { get; set; }
    /// <summary>Download count statistics for this creation.</summary>
    [JsonPropertyName("downloads")] public Counts? Downloads { get; set; }

    /// <summary>Human-readable type name: "CHARACTER" → "Character", "KART" → "Kart", "TRACK" → "Track".</summary>
    public string TypeName => Type switch { "CHARACTER" => "Character", "KART" => "Kart", "TRACK" => "Track", _ => Type };
    /// <summary>Formatted summary string combining type, creator, rating, download count, and date.</summary>
    public string Summary
    {
        get
        {
            var parts = new List<string> { TypeName, "by " + Creator };
            if (!string.IsNullOrEmpty(Rating) && Rating != "0.0") parts.Add("★ " + Rating);
            if (Downloads != null) parts.Add($"{Downloads.AllTime} downloads");
            if (CreatedAt is { Length: >= 10 }) parts.Add(CreatedAt[..10]);
            return string.Join("  ·  ", parts);
        }
    }
}

/// <summary>Search result wrapper containing the total count and matching creations list.</summary>
public class SearchResult
{
    [JsonPropertyName("total")] public int Total { get; set; }
    [JsonPropertyName("creations")] public List<RemoteCreation> Creations { get; set; } = new();
}
