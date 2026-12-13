using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>What the player is doing, as the game writes it to launcher/data/status.json (MNR_STATUS_FILE, host.c
/// pcst_*): the game state it last entered (GameStateKart_* names without the prefix: KartPark, Race, Studio, ...),
/// whether it is in an online room or race, the race's mode (the gameplay Lua's GameModeStartupList name), the online
/// race type ($KARTPARK_ACTION ...), the track (its name online; offline only its file, named from its .CMD) and the
/// karts in the race. Rewritten every 5 s while the game runs.</summary>
public sealed record GameStatus(string State, bool Online, string Mode, string RaceType, string Track, string TrackFile, int Karts, long Time)
{
    /// <summary>The file the launcher asks the game to write (MNR_STATUS_FILE).</summary>
    public static string File => Path.Combine(Paths.LauncherData, "status.json");

    /// <summary>Parses the file's JSON; null if it isn't the game's status.</summary>
    public static GameStatus? Parse(string json)
    {
        try
        {
            using var d = JsonDocument.Parse(json);
            var r = d.RootElement;
            if (r.ValueKind != JsonValueKind.Object) return null;
            string S(string k) => r.TryGetProperty(k, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? "" : "";
            int I(string k) => r.TryGetProperty(k, out var v) && v.ValueKind == JsonValueKind.Number && v.TryGetInt32(out var i) ? i : 0;
            long L(string k) => r.TryGetProperty(k, out var v) && v.ValueKind == JsonValueKind.Number && v.TryGetInt64(out var i) ? i : 0;
            bool online = r.TryGetProperty("online", out var o) && o.ValueKind == JsonValueKind.True;
            return new GameStatus(S("state"), online, S("mode"), S("race_type"), S("track"), S("track_file"), I("karts"), L("time"));
        }
        catch (JsonException) { return null; }
    }

    /// <summary>Reads the file (the game replaces it whole, so a read never sees half of it); null if missing or bad.</summary>
    public static GameStatus? Read(string path)
    {
        try { return System.IO.File.Exists(path) ? Parse(System.IO.File.ReadAllText(path)) : null; }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    /// <summary>What the player is doing, in a few words.</summary>
    public enum Activity { Menus, Modspot, Racing, Creating, Lobby }

    /// <summary>The activity of a game state; null for a passing state (Exit*, Boot) that should leave the last one shown.</summary>
    public static Activity? ActivityOf(string state)
    {
        if (state.Length == 0 || state == "Boot" || state.StartsWith("Exit", StringComparison.Ordinal) && state != "ExitRaceForRace") return null;
        if (state is "KartPark" or "EnterKartPark") return Activity.Modspot;
        if (state is "Race" or "NIS" or "ExitRaceForRace" || state.StartsWith("EnterRace", StringComparison.Ordinal) || state.StartsWith("PostRace", StringComparison.Ordinal)) return Activity.Racing;
        if (state is "Studio" or "EnterStudio" or "TrackEdit" or "EnterTrackEdit") return Activity.Creating;
        if (state.Contains("OnlineGameRoom", StringComparison.Ordinal)) return Activity.Lobby;
        return Activity.Menus;
    }

    /// <summary>The race's mode for people: the Lua mode name (HotSeat = Hot Lap), else the online race type; "" for a
    /// plain offline race.</summary>
    public string ModeName()
    {
        string m = Mode switch
        {
            "HotSeat" => "Hot Lap",
            "LastKartStanding" => "Last Kart Standing",
            "" or "NoLogic" or "?" => "",
            _ => Words(Mode),
        };
        if (m.Length > 0) return m;
        return RaceType switch
        {
            "" => "",
            "$KARTPARK_ACTION" => "Action Race",
            "$KARTPARK_PURE" => "Pure Race",
            "$KARTPARK_HOT_SEAT" => "Hot Lap",
            "$RACE_SETUP_TYPE_LAST_KART" => "Last Kart Standing",
            "$RACE_SETUP_TIME_TRIAL" => "Time Trial",
            _ => Words(RaceType.TrimStart('$').Replace("KARTPARK_", "").Replace("RACE_SETUP_TYPE_", "").Replace("RACE_SETUP_", "")),
        };
    }

    /// <summary>The track's name: the online name, else the name in the track's .CMD next to its file.</summary>
    public string TrackName(string? root = null)
    {
        if (Track.Length > 0) return Track;
        if (TrackFile.Length == 0) return "";
        var host = HostPath(TrackFile, root);
        if (host != null)
        {
            var cmd = Path.ChangeExtension(host, ".CMD");
            var found = PathCase.Resolve(cmd);
            if (!System.IO.File.Exists(found)) found = PathCase.Resolve(Path.ChangeExtension(host, ".cmd"));
            try { if (System.IO.File.Exists(found) && NameFromCmd(System.IO.File.ReadAllBytes(found)) is { Length: > 0 } n) return n; }
            catch (IOException) { }
        }
        // no .CMD: the file name (0000027A_T7_SUBWAYMAYHEM.TRK) is all there is
        var stem = Path.GetFileNameWithoutExtension(TrackFile.Replace('\\', '/'));
        stem = Regex.Replace(stem, "^[0-9A-Fa-f]{8}_", "");
        stem = Regex.Replace(stem, "^T\\d+_", "");
        return Words(stem.Replace('_', ' '));
    }

    /// <summary>The host file of a game path: /dev_hdd0/... under MNR/hdd0, /dev_bdvd/PS3_GAME/... under the extracted disc.
    /// The game mixes / and \ (".../USRDIR/Data\ROM\Track\...").</summary>
    public static string? HostPath(string guest, string? root = null)
    {
        root ??= Paths.Root;
        var g = guest.Replace('\\', '/');
        string? rest = null, baseDir = null;
        if (g.StartsWith("/dev_hdd0/", StringComparison.OrdinalIgnoreCase)) { baseDir = Path.Combine(root, "hdd0"); rest = g[10..]; }
        else if (g.StartsWith("/dev_bdvd/", StringComparison.OrdinalIgnoreCase)) { baseDir = Path.Combine(root, "extracted"); rest = g[10..]; }
        if (rest == null || baseDir == null || rest.Split('/').Contains("..")) return null;
        return Path.Combine(new[] { baseDir }.Concat(rest.Split('/', StringSplitOptions.RemoveEmptyEntries)).ToArray());
    }

    /// <summary>A track's name from its .CMD (magic BF DB 1A CD): the name at 0x2C, except for the game's own tracks, whose
    /// name there is internal ("T4_SpeedJungle"): their shown name ("Rumble Jungle") is a later string of the file.</summary>
    public static string? NameFromCmd(byte[] c)
    {
        if (c.Length < 0x64 || c[0] != 0xBF || c[1] != 0xDB || c[2] != 0x1A || c[3] != 0xCD) return null;
        int end = Array.IndexOf(c, (byte)0, 0x2C, 0x46 - 0x2C); if (end < 0) end = 0x46;
        var name = Encoding.Latin1.GetString(c, 0x2C, end - 0x2C);
        if (!Regex.IsMatch(name, "^T\\d+_\\w+$")) return name;
        for (int i = 0xB0, s = -1; i < c.Length; i++)
        {
            if (c[i] >= 0x20 && c[i] < 0x7F) { if (s < 0) s = i; continue; }
            if (s >= 0 && c[i] == 0)
            {
                var t = Encoding.ASCII.GetString(c, s, i - s);
                if (t != name && t != "UFG" && t.Length >= 3 && t.Any(char.IsLetter)) return t;
            }
            s = -1;
        }
        return Words(Regex.Replace(name, "^T\\d+_", ""));
    }

    /// <summary>"SpeedJungle" → "Speed Jungle", "HOT_SEAT" → "Hot Seat".</summary>
    static string Words(string s)
    {
        s = s.Replace('_', ' ').Trim();
        if (s.Length > 0 && s.All(ch => !char.IsLetter(ch) || char.IsUpper(ch)))   // ALL CAPS: title case
            return string.Join(' ', s.Split(' ', StringSplitOptions.RemoveEmptyEntries).Select(w => w[..1] + w[1..].ToLowerInvariant()));
        return Regex.Replace(s, "(?<=[a-z])(?=[A-Z])", " ");
    }

    /// <summary>The two lines of the Discord status: what (e.g. "Hot Lap · Rumble Jungle", "In the Modspot") and where
    /// ("Online · 8 racers", "Offline"). Null for a passing state.</summary>
    public (string details, string state)? Describe(string? root = null)
    {
        var a = ActivityOf(State);
        if (a == null) return null;
        string where = Online ? "Online" : "Offline";
        string details;
        switch (a.Value)
        {
            case Activity.Racing:
                var parts = new[] { ModeName(), TrackName(root) }.Where(x => x.Length > 0).ToList();
                details = parts.Count > 0 ? string.Join(" · ", parts) : "In a race";
                if (Karts > 1) where += $" · {Karts} racers";
                break;
            case Activity.Modspot: details = "In the Modspot"; break;
            case Activity.Creating: details = State.Contains("TrackEdit") ? "Building a track" : "In the Creation Station"; break;
            case Activity.Lobby: details = "In an online lobby"; where = "Online"; break;
            default: details = State == "CareerCentral" ? "In Career" : "In the menus"; break;
        }
        return (details, where);
    }
}
