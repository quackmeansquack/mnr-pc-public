using System.Buffers.Binary;
using System.Diagnostics;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>The 3D track editor (launcher/editor: a web page packed into the launcher) and the small web server behind
/// it. The page runs in the launcher's own window (a browser window where the system has no web view) and reads the player's own copy of the game through this server; tracks are
/// saved where Track Studio keeps its own (USRDIR/1/DATA/LOCAL/TRACK), so the game lists them as the player's tracks.
///
/// The server listens on 127.0.0.1 only. A window gets in with a random key in its first address, kept as a cookie from
/// then on; requests without it, from another site or under another host name are refused. Of the game it hands out only the
/// files an editor needs (<see cref="GameFiles"/>), and it writes only tracks and the editor's own drafts and settings.</summary>
public sealed class TrackEditor : IDisposable
{
    /// <summary>Starts the game for Test Drive; returns what went wrong, or null.</summary>
    public Func<Task<string?>>? Play { get; set; }
    /// <summary>The text on the clipboard, for Paste in the page's own menu.</summary>
    public Func<Task<string?>>? Clipboard { get; set; }

    readonly TcpListener listener = null!;
    readonly string key;
    readonly CancellationTokenSource stop = new();
    readonly Func<Settings> settings;
    readonly object saving = new();

    /// <summary>Starts the server, on the port and with the key of the last time when that port is free: an editor window that
    /// outlived the launcher works again as soon as the editor is opened once more.</summary>
    public TrackEditor(Func<Settings> settings)
    {
        this.settings = settings;
        var last = Array.Empty<string>();
        try { last = File.ReadAllLines(LastFile); } catch (Exception) { }
        if (last.Length == 2 && ushort.TryParse(last[0], out var port) && last[1].Length == 48)
            try { listener = new(IPAddress.Loopback, port); listener.ExclusiveAddressUse = true; listener.Start(); key = last[1]; } catch (SocketException) { }
        if (key == null)
        {
            key = Convert.ToHexString(RandomNumberGenerator.GetBytes(24));
            listener = new(IPAddress.Loopback, 0); listener.Start();
            try { Directory.CreateDirectory(StoreDir); File.WriteAllLines(LastFile, [Port.ToString(CultureInfo.InvariantCulture), key]); } catch (Exception) { }
        }
        _ = Task.Run(async () =>
        {
            while (!stop.IsCancellationRequested)
            {
                TcpClient c;
                try { c = await listener!.AcceptTcpClientAsync(stop.Token); }
                catch (Exception) { return; }
                _ = Task.Run(async () => { using (c) try { await Serve(c); } catch (Exception) { /* the page went away */ } });
            }
        });
    }
    public int Port => ((IPEndPoint)listener.LocalEndpoint).Port;
    /// <summary>The address that opens the editor (with its key, so not to be shown or logged).</summary>
    public string Url => $"http://127.0.0.1:{Port}/?t={key}";
    long lastSeen;
    /// <summary>Whether an editor window is open: the page says so now and then, and when it closes (closing the launcher would cut it off).</summary>
    public bool InUse => lastSeen != 0 && Environment.TickCount64 - lastSeen < 75_000;

    /// <summary>The address for the launcher's own window.</summary>
    /// <param name="track">"mine-5001" or "downloaded-10000005": the track to open; null for the start screen.</param>
    /// <param name="resume">Go on with what was open when the page was last unloaded (<see cref="Leave"/>).</param>
    /// <param name="hub">The ModSpot editor: the same page with other tools.</param>
    public string InsideUrl(string? track, bool resume, bool hub = false) => Url + "&app=1" + (hub ? "&hub=1" : "") + (track != null ? "&open=" + track : resume ? "&resume=1" : "");
    /// <summary>A track was opened or closed on the page (not on the UI thread).</summary>
    public event Action<bool>? Editing;
    /// <summary>What came of leaving the page. Stay: the player had changes that aren't saved, was asked, and stays. Resume: there is a track to go on with the next time.</summary>
    public sealed record Left(bool Ok, bool Stay = false, bool Resume = false, string? Name = null, string? Error = null);
    TaskCompletionSource<Left>? leaving;

    /// <summary>The address of the replay viewer (the same page files and game data) for one replay.</summary>
    public string ReplayUrl(string file) => Url + "&replay=" + Uri.EscapeDataString(file);
    /// <summary>The replay viewer wants to go back to the list (not on the UI thread).</summary>
    public event Action? ReplayClosed;
    /// <summary>Full screen on, off, or the other way round (null), for the launcher's window. Set by the launcher.</summary>
    public Func<bool?, Task>? Full { get; set; }
    /// <summary>Asks the page whether it can go, and waits for its answer.</summary>
    /// <param name="leave">Runs editor.leave() on the page: "ask" when it asks the player about changes, "wait" when it only
    /// notes what is open, else nothing is loaded yet.</param>
    /// <param name="asking">The page asks the player: that takes as long as it takes.</param>
    public async Task<Left> Leave(Func<Task<string?>> leave, Action? asking, TimeSpan wait)
    {
        var t = leaving = new(TaskCreationOptions.RunContinuationsAsynchronously);
        try
        {
            var what = await leave().WaitAsync(wait) ?? "";
            if (what.Contains("ask")) { asking?.Invoke(); return await t.Task; }
            return what.Contains("wait") ? await t.Task.WaitAsync(wait) : new Left(true);
        }
        catch (TimeoutException) { return new Left(false, Error: "The track editor did not answer."); }
        finally { leaving = null; }
    }
    /// <summary>The page is gone (it stopped): nobody answers any more.</summary>
    public void Gone() => leaving?.TrySetResult(new Left(true));
    public void Dispose() { stop.Cancel(); listener.Stop(); }

    // ---------------------------------------------------------------- the folders

    static string UpdateData => Path.Combine(Paths.InstalledUsrdir, "DATA");
    static string DiscData => Path.Combine(Paths.GameData, "USRDIR", "DATA");
    static string StoreDir => Path.Combine(Paths.LauncherData, "track-editor");
    static string LastFile => Path.Combine(StoreDir, "server.txt");
    static string TracksOf(string from) => from switch
    {
        "mine" => Path.Combine(Paths.CreationsData, "LOCAL", "TRACK"),
        "downloaded" => Path.Combine(Paths.CreationsData, "DOWNLOAD", "TRACK"),
        _ => Path.Combine(UpdateData, "ROM", "TRACK"),
    };
    /// <summary>What the page may read of the game: the building parts, their models, pictures and movements, how its racers move and look and when, the shaders with their settings, the paint of its own racers, the texts and the game's tracks.</summary>
    static readonly Regex GameFiles = new(@"^(WORLD/TRACKSTUDIO/|ANIMATION/KARTWORLD/[A-Z0-9_]+\.HKX$|ANIMATION/KART\.BIN$|GLOBAL/ACT/(ROBOTOY|ROBOTOYLITE|CHASSIS|CHASSISLITE)\.ACT$|GLOBAL/ACT/(KARTBLEND\.BTR|CHASSISWEIGHTSETS\.XML|ROBOTOY\.AUD)$|GLOBAL-KART/PARTS\.BIN$|GLOBAL-KART/TEXTUREPACK\.(PERM|TEMP)\.BIN$|GLOBAL-KART/FE/TRACKSTUDIO/|GLOBAL/(STATEBLOCKS|EFFECTS)\.BIN$|SHADERS/[A-Z0-9_]+\.(TEMPLATE|CGV|CGF)$|COMPOSITES/ROM/COMPRESSED/[0-9A-F]{16}_(FINAL|BASE)_[DNS]_[15]\.BIN$|LOCALIZATION/ENGLISH\.XML$|ROM/TRACK/0000014A_T99_MODSPOT\.TRK$)", RegexOptions.IgnoreCase);

    static Dictionary<string, byte[]>? grounds;
    /// <summary>The grounds of the two themes that came with the update: their colour (TERRAINDIFFUSE_n), and what lights them and the edges of their roads
    /// (DYNAMICTERRAINn and SKTERRAINSKIRTn, both halves one after the other).
    /// They are not on the disc and not a file of their own: the update keeps its shaders inside the game's program, in the order of the themes. Read from the player's own copy.</summary>
    static byte[]? Ground(string rel)
    {
        if (!Regex.IsMatch(rel, @"^SHADERS/(TERRAINDIFFUSE_|DYNAMICTERRAIN|SKTERRAINSKIRT)[67]\.CGF$") || !File.Exists(Paths.Eboot)) return null;
        if (grounds == null)
        {
            var d = File.ReadAllBytes(Paths.Eboot); var found = new Dictionary<string, byte[]>(); var colours = new List<byte[]>(); var lights = new List<byte[]>(); var edges = new List<byte[]>(); byte[]? vertex = null;
            uint At(int o) => BinaryPrimitives.ReadUInt32BigEndian(d.AsSpan(o));
            for (var i = 0; i + 32 <= d.Length; i += 16)
            {
                var kind = At(i); if (kind is not (0x1B5B or 0x1B5C)) continue;
                uint size = At(i + 8), count = At(i + 12), first = At(i + 16); if (size is < 64 or > 200_000 || count is 0 or > 200 || first + 48 * count > size || i + size > d.Length) continue;
                var me = d.AsSpan(i, (int)size); if (kind == 0x1B5B) { vertex = me.ToArray(); continue; }
                var used = new List<string>(); // (the pictures it really looks at)
                for (var k = 0; k < count; k++)
                {
                    var o = (int)(first + 48 * k); uint name = BinaryPrimitives.ReadUInt32BigEndian(me[(o + 16)..]), uses = BinaryPrimitives.ReadUInt32BigEndian(me[(o + 40)..]); if (name == 0 || name >= size || uses == 0) continue;
                    var n = me[(int)name..]; var end = n.IndexOf((byte)0); if (end > 4 && n[0] == '_') used.Add(Encoding.ASCII.GetString(n[4..end]));
                }
                if (ColourNames(me).SequenceEqual(["Diffuse", "Diffuse2", "Specular", "LightMap", "Normal"]) && size < 2000) colours.Add(me.ToArray());
                else if (vertex != null)
                {
                    var u = string.Join(",", used); if (u is "Diffuse,Diffuse2,Bump,LightMap,Ambient,Specular2" or "Diffuse,Diffuse2,Bump,LightMap,Ambient,Specular2,EnvMap") lights.Add([.. vertex, .. me]);
                    else if (u == "Diffuse2,LightMap,Specular,Bump,Normal,DetailMap") edges.Add([.. vertex, .. me]);
                }
            }
            // (seven of each, one per theme)
            if (colours.Count == 7) for (var n = 6; n < 8; n++) found[$"SHADERS/TERRAINDIFFUSE_{n}.CGF"] = colours[n - 1];
            if (lights.Count == 7) for (var n = 6; n < 8; n++) found[$"SHADERS/DYNAMICTERRAIN{n}.CGF"] = lights[n - 1];
            if (edges.Count == 7) for (var n = 6; n < 8; n++) found[$"SHADERS/SKTERRAINSKIRT{n}.CGF"] = edges[n - 1];
            grounds = found;
        }
        return grounds.GetValueOrDefault(rel);

        static List<string> ColourNames(ReadOnlySpan<byte> p)
        {
            var l = new List<string>(); uint count = BinaryPrimitives.ReadUInt32BigEndian(p[12..]), first = BinaryPrimitives.ReadUInt32BigEndian(p[16..]);
            for (var k = 0; k < count; k++) { var name = BinaryPrimitives.ReadUInt32BigEndian(p[(int)(first + 48 * k + 16)..]); if (name == 0 || name >= p.Length) continue; var n = p[(int)name..]; var end = n.IndexOf((byte)0); if (end > 4 && n[0] == '_') l.Add(Encoding.ASCII.GetString(n[4..end])); }
            return l;
        }
    }

    /// <summary>A file of the game: the update's, else the disc's (as the game itself looks). Null if it isn't there or isn't the page's business.</summary>
    static string? GameFile(string rel)
    {
        if (!GameFiles.IsMatch(rel) || rel.Contains('\\') || rel.Contains(':') || rel.Split('/').Any(p => p is "" or "." or "..")) return null;
        if (RoadTrip.WorldFile(rel) is { } added) return added;   // (the game's own, with Road Trip's landmarks added)
        foreach (var root in new[] { UpdateData, DiscData })
        {
            var f = PathCase.Resolve(Path.Combine(root, rel.Replace('/', Path.DirectorySeparatorChar)));
            if (File.Exists(f) && PathCase.IsInside(f, PathCase.Resolve(root))) return f;
        }
        return null;
    }

    /// <summary>The theme packs this copy of the game has.</summary>
    static List<string> Packs() => new[] { UpdateData, DiscData }.Select(r => PathCase.Resolve(Path.Combine(r, "WORLD", "TRACKSTUDIO"))).Where(Directory.Exists)
        .SelectMany(d => Directory.GetDirectories(d)).Select(d => Path.GetFileName(d)!).Distinct(StringComparer.OrdinalIgnoreCase).ToList();

    /// <summary>The models that move, by the names of their animation files.</summary>
    static List<string> Movers() => new[] { UpdateData, DiscData }.Select(r => PathCase.Resolve(Path.Combine(r, "ANIMATION", "KARTWORLD"))).Where(Directory.Exists)
        .SelectMany(d => PathCase.Files(d, "*.HKX")).Select(f => Path.GetFileNameWithoutExtension(f)!).Distinct(StringComparer.OrdinalIgnoreCase).ToList();

    // ---------------------------------------------------------------- the tracks

    static string? FindTrack(string from, uint id)
    {
        var dir = PathCase.Resolve(from == "game" && RoadTrip.IsTrack(id) && RoadTrip.Ready ? RoadTrip.TracksDir : TracksOf(from));
        return Directory.Exists(dir) ? PathCase.Files(dir, $"{id:X8}_*.TRK").FirstOrDefault() : null;
    }

    /// <summary>The picture of a track, wherever it is; null if there is none.</summary>
    public static string? PictureOf(uint id)
    {
        foreach (var from in new[] { "mine", "downloaded", "game" })
            try { if (FindTrack(from, id) is { } f) foreach (var end in new[] { ".PNG", "_SMALL.PNG" }) { var p = PathCase.Resolve(f[..^4] + end); if (File.Exists(p)) return p; } } catch (Exception) { }
        return null;
    }

    /// <summary>Every track there is, as the page lists them.</summary>
    static List<object> Tracks()
    {
        var list = new List<object>();
        foreach (var (from, at) in new[] { "mine", "downloaded", "game" }.Select(k => (k, TracksOf(k))).Concat(RoadTrip.Ready ? [("game", RoadTrip.TracksDir)] : []))
        {
            var dir = PathCase.Resolve(at);
            if (!Directory.Exists(dir)) continue;
            foreach (var f in PathCase.Files(dir, "*.TRK"))
            {
                var stem = f[..^4]; var file = Path.GetFileName(stem);
                if (file.Length < 10 || file[8] != '_' || !uint.TryParse(file[..8], NumberStyles.HexNumber, null, out var id)) continue;
                string name = file[9..];
                try { var n = CreationDownload.NameInCmd(File.ReadAllBytes(PathCase.Resolve(stem + ".CMD"))); if (n.Length > 0) name = Encoding.UTF8.GetString(Encoding.Latin1.GetBytes(n)); }
                catch (Exception) { }
                var i = new FileInfo(f);
                list.Add(new { id, name, from, changed = Ms(i.LastWriteTimeUtc), size = i.Length, picture = PathCase.FileExists(stem + ".PNG") });
            }
        }
        return list;
    }
    static long Ms(DateTime utc) => new DateTimeOffset(utc).ToUnixTimeMilliseconds();

    /// <summary>The ids the game gives a player's own creations: 5000 to 9999, one of each kind (made, or shared).</summary>
    public const uint FirstOwn = 5000, LastOwn = 9999;
    /// <summary>The first id no creation of the player's uses yet, of any kind.</summary>
    static uint NextId()
    {
        var used = CreationLibrary.SetAsideIds().ToHashSet();
        foreach (var area in new[] { "LOCAL", "UPLOAD" })
            foreach (var kind in new[] { "TRACK", "VEHICLE", "CHARACTER" })
            {
                var dir = PathCase.Resolve(Path.Combine(Paths.CreationsData, area, kind));
                if (!Directory.Exists(dir)) continue;
                foreach (var f in PathCase.Files(dir)) if (uint.TryParse(Path.GetFileName(f).Split('_')[0], NumberStyles.HexNumber, null, out var id)) used.Add(id);
            }
        for (var id = FirstOwn; id <= LastOwn; id++) if (!used.Contains(id)) return id;
        throw new IOException("There is no room for another creation. Delete one in the game first.");
    }

    sealed class HubRequest { public string? Id { get; set; } public JsonElement Design { get; set; } public string? Picture { get; set; } public string? Recipe { get; set; } public string[] Pictures { get; set; } = []; }
    sealed class SaveRequest { public uint? Id { get; set; } public string Name { get; set; } = ""; public string Trk { get; set; } = ""; public string Cmd { get; set; } = ""; public string? Png { get; set; } }

    /// <summary>Writes a track as Track Studio saves one. The track and its info file must pass the game's own checks (their
    /// checksums and id), and the version it replaces is kept in the launcher's data folder.</summary>
    internal static uint Save(byte[] trk, byte[] cmd, byte[]? png, uint? replaces)
    {
        if (trk.Length < 0x40 || Encoding.ASCII.GetString(trk, 0, 4) != "QCMP") throw new InvalidDataException("That is not a track.");
        if (!CreationDownload.Valid(cmd, trk)) throw new InvalidDataException("The track's checksums don't match, so the game would not load it.");
        var (id, _) = CreationInstaller.ParseCmd(cmd);
        if (id is < FirstOwn or > LastOwn) throw new InvalidDataException("The track has an id the game doesn't use for your own tracks.");
        if (BinaryPrimitives.ReadUInt32BigEndian(cmd.AsSpan(0x68)) is var parent && RoadTrip.IsTrack(parent)) throw new InvalidDataException("Copies of Road Trip's own tracks can't be saved.");
        var old = FindTrack("mine", id);
        if (old != null && replaces != id) throw new IOException("Another track took that id in the meantime. Save again.");
        var dir = PathCase.CreateDir(TracksOf("mine"));
        var stem = Path.Combine(dir, $"{id:X8}_{CreationDownload.FileName(Encoding.UTF8.GetString(Encoding.Latin1.GetBytes(CreationDownload.NameInCmd(cmd))))}");
        // written beside the old files first, so a full disk can't leave half a track
        var exts = new (string ext, byte[]? data)[] { (".TRK", trk), (".CMD", cmd), (".PNG", png) }.Where(x => x.data != null).ToList();
        try { foreach (var (ext, data) in exts) File.WriteAllBytes(stem + ext + ".new", data!); }
        catch (Exception) { foreach (var (ext, _) in exts) try { File.Delete(stem + ext + ".new"); } catch (Exception) { } throw; }
        if (old != null) KeepOld(old[..^4], id);
        foreach (var (ext, _) in exts)
        {
            if (old != null) PathCase.DeleteFile(old[..^4] + ext);   // (its name may have changed)
            File.Move(stem + ext + ".new", PathCase.Resolve(stem + ext), true);
        }
        if (png != null)
        {
            if (old != null) PathCase.DeleteFile(old[..^4] + "_SMALL.PNG");
            CreationInstaller.WriteSmallFrom(stem + ".PNG", stem + "_SMALL.PNG");
        }
        return id;
    }
    const int KeepVersions = 10;
    static void KeepOld(string stem, uint id)
    {
        var dir = Path.Combine(StoreDir, "versions", $"{id:X8}"); Directory.CreateDirectory(dir);
        var to = Path.Combine(dir, DateTime.Now.ToString("yyyy-MM-dd HH.mm.ss", CultureInfo.InvariantCulture) + " " + Path.GetFileName(stem)[9..]);
        foreach (var ext in new[] { ".TRK", ".CMD", ".PNG" }) { var f = PathCase.Resolve(stem + ext); if (File.Exists(f)) File.Copy(f, to + ext, true); }
        foreach (var f in Directory.GetFiles(dir, "*.TRK").OrderByDescending(f => f, StringComparer.Ordinal).Skip(KeepVersions))
            foreach (var ext in new[] { ".TRK", ".CMD", ".PNG" }) File.Delete(f[..^4] + ext);
    }

    /// <summary>Writes one of the player's tracks as a .mnrcreation file in the MNR folder's "exports" and shows it.</summary>
    static string Export(uint id, Settings s)
    {
        var f = FindTrack("mine", id) ?? throw new IOException("Save the track first.");
        var stem = f[..^4]; var name = Path.GetFileName(stem);
        var files = PathCase.Files(Path.GetDirectoryName(f)!, name + "*").Where(x => !x.EndsWith(".new")).Select(x => Path.GetRelativePath(Paths.CreationsDir, x)).ToList();
        var dir = Path.Combine(Paths.Root, "exports"); Directory.CreateDirectory(dir);
        var to = Path.Combine(dir, ModManager.SafeName(name[9..]) + ".mnrcreation");
        CreationStore.Export(new Creation { Name = name[9..], Kind = "Track", Files = files }, to, Accounts.ExportName(s), "");
        Platform.Platform.Current.RevealFile(to);
        return Path.GetFileName(to);
    }

    /// <summary>The player's id on the server they play on, as the game wrote it into their newest creation (0 before the first).</summary>
    internal static uint PlayerId()
    {
        foreach (var f in new[] { "TRACK", "VEHICLE", "CHARACTER" }.Select(k => PathCase.Resolve(Path.Combine(Paths.CreationsData, "LOCAL", k))).Where(Directory.Exists)
                     .SelectMany(d => PathCase.Files(d, "*.CMD")).OrderByDescending(File.GetLastWriteTimeUtc))
            try { var c = File.ReadAllBytes(f); if (c.Length > 0x68 && c[0] == 0xBF) return (uint)(c[0x64] << 24 | c[0x65] << 16 | c[0x66] << 8 | c[0x67]); } catch (Exception) { }
        return 0;
    }

    // ---------------------------------------------------------------- the server

    const int MaxHead = 32 << 10, MaxBody = 96 << 20;
    sealed record Request(string Method, string Path, Dictionary<string, string> Query, Dictionary<string, string> Head, byte[] Body);
    static readonly JsonSerializerOptions Json = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase, PropertyNameCaseInsensitive = true };

    async Task Serve(TcpClient c)
    {
        c.NoDelay = true;
        using var net = c.GetStream(); using var input = new BufferedStream(net, 1 << 16);
        while (await Read(input) is { } q)
        {
            try { await Answer(net, q); }
            catch (IOException e) when (e.InnerException is SocketException) { return; }
            catch (Exception e) { await Send(net, 500, "application/json", JsonSerializer.SerializeToUtf8Bytes(new { error = e.Message }, Json)); }
        }
    }

    /// <summary>Reads one request; null when the page closed the connection or sent something that isn't one.</summary>
    static async Task<Request?> Read(Stream s)
    {
        var head = new List<byte>(1024); var one = new byte[1];
        while (true)
        {
            if (await s.ReadAsync(one) == 0) return null;
            head.Add(one[0]); int n = head.Count;
            if (n >= 4 && head[n - 1] == '\n' && head[n - 2] == '\r' && head[n - 3] == '\n') break;
            if (n > MaxHead) return null;
        }
        var lines = Encoding.Latin1.GetString(head.ToArray()).Split("\r\n"); var first = lines[0].Split(' ');
        if (first.Length != 3 || !first[1].StartsWith('/')) return null;
        var h = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var l in lines.Skip(1)) { int i = l.IndexOf(':'); if (i > 0) h[l[..i].Trim()] = l[(i + 1)..].Trim(); }
        var body = Array.Empty<byte>();
        if (h.ContainsKey("Transfer-Encoding")) return null;
        if (h.TryGetValue("Content-Length", out var cl)) { if (!int.TryParse(cl, out var len) || len < 0 || len > MaxBody) return null; body = new byte[len]; await s.ReadExactlyAsync(body); }
        var at = first[1].IndexOf('?'); var path = Uri.UnescapeDataString(at < 0 ? first[1] : first[1][..at]);
        var query = (at < 0 ? "" : first[1][(at + 1)..]).Split('&').Select(x => x.Split('=', 2)).Where(x => x.Length == 2)
            .GroupBy(x => Uri.UnescapeDataString(x[0])).ToDictionary(g => g.Key, g => Uri.UnescapeDataString(g.Last()[1]));
        return new Request(first[0], path, query, h, body);
    }

    bool Allowed(Request q)
    {
        bool Same(string? s) => s != null && CryptographicOperations.FixedTimeEquals(Encoding.UTF8.GetBytes(s), Encoding.UTF8.GetBytes(key));
        if (q.Head.GetValueOrDefault("Host") != $"127.0.0.1:{Port}") return false;   // (a web page elsewhere that points its name here)
        if (q.Head.TryGetValue("Origin", out var o) && o != $"http://127.0.0.1:{Port}") return false;
        if (q.Method == "GET" && q.Path == "/" && Same(q.Query.GetValueOrDefault("t"))) return true;
        return (q.Head.GetValueOrDefault("Cookie") ?? "").Split(';').Select(x => x.Trim().Split('=', 2)).Any(x => x.Length == 2 && x[0] == CookieName && Same(x[1]));
    }
    string CookieName => "mnr-editor-" + Port;   // (cookies are shared by all ports of an address)

    /// <summary>What stays in the page's address once the key is out of it.</summary>
    static string PageQuery(Request q)
    {
        if (q.Query.GetValueOrDefault("replay") is { Length: > 0 } r) return "replay.html?file=" + Uri.EscapeDataString(r);
        var l = new List<string>();
        foreach (var k in new[] { "app", "hub", "resume" }) if (q.Query.GetValueOrDefault(k) == "1") l.Add(k + "=1");
        if (Regex.IsMatch(q.Query.GetValueOrDefault("open") ?? "", @"^(mine|downloaded|game)-\d{1,10}$")) l.Add("open=" + q.Query["open"]);
        return l.Count == 0 ? "" : "?" + string.Join('&', l);
    }

    async Task Answer(Stream net, Request q)
    {
        if (!Allowed(q)) { await Send(net, 403, "text/plain; charset=utf-8", "Open the track editor from the launcher."u8.ToArray()); return; }
        Task Ok(object? o, int code = 200) => Send(net, code, "application/json", JsonSerializer.SerializeToUtf8Bytes(o, Json));
        var p = q.Path; Match m;
        if (q.Method == "GET" && p == "/" && q.Query.ContainsKey("t"))
        {   // the key moves from the address into a cookie the page's scripts can't read
            await Send(net, 302, "text/plain", Array.Empty<byte>(), $"Location: /{PageQuery(q)}\r\nSet-Cookie: {CookieName}={key}; Path=/; HttpOnly; SameSite=Strict\r\n"); return;
        }
        lastSeen = p == "/api/bye" ? 0 : Environment.TickCount64;
        var s = settings();
        switch (q.Method, p)
        {
            case ("GET", "/api/here") or ("POST", "/api/bye"): await Ok(new { ok = true }); return;
            case ("POST", "/api/state"): Editing?.Invoke(JsonSerializer.Deserialize<JsonElement>(q.Body).GetProperty("editing").GetBoolean()); await Ok(new { ok = true }); return;
            case ("POST", "/api/left"):
            {
                var left = JsonSerializer.Deserialize<Left>(q.Body, Json);
                await Ok(new { ok = true }); if (left != null) leaving?.TrySetResult(left); return;
            }
            case ("GET", "/api/info"): await Ok(new { player = Accounts.ExportName(s), playerId = PlayerId(), theme = Themes.Get(s.Theme).Name, mph = s.Speedometer == "mph", version = AppInfo.LauncherVersion, remix = s.AllowRemix, packs = Packs(), movers = Movers() }); return;
            case ("GET", "/api/replay"):
            {
                if (Replays.Find(q.Query.GetValueOrDefault("file") ?? "") is { } f) { await SendFile(net, q, f); return; }
                throw new IOException("That replay is gone. The game keeps the last few races; save the ones you like.");
            }
            case ("POST", "/api/replay/save"): await Ok(new { file = Replays.Save(JsonSerializer.Deserialize<JsonElement>(q.Body).GetProperty("file").GetString() ?? "", null) }); return;
            case ("POST", "/api/replay/close"): await Ok(new { ok = true }); ReplayClosed?.Invoke(); return;
            case ("POST", "/api/full"):
            {
                var on = JsonSerializer.Deserialize<JsonElement>(q.Body).GetProperty("on");
                if (Full != null) await Full(on.ValueKind is JsonValueKind.True or JsonValueKind.False ? on.GetBoolean() : null);
                await Ok(new { ok = true }); return;
            }
            case ("GET", "/api/clipboard"): await Ok(new { text = Clipboard == null ? null : await Clipboard() }); return;
            case ("GET", "/api/tracks"): await Ok(Tracks()); return;
            case ("GET", "/api/nextid"): await Ok(new { id = NextId() }); return;
            case ("POST", "/api/save"):
            {
                var r = JsonSerializer.Deserialize<SaveRequest>(q.Body, Json) ?? throw new InvalidDataException("Nothing to save.");
                uint id; lock (saving) id = Save(Convert.FromBase64String(r.Trk), Convert.FromBase64String(r.Cmd), string.IsNullOrEmpty(r.Png) ? null : Convert.FromBase64String(r.Png), r.Id);
                await Ok(new { id }); return;
            }
            case ("POST", "/api/play"):
            {
                // the game starts a race on the track once the player is in the ModSpot, also when it is running already
                uint id = JsonSerializer.Deserialize<JsonElement>(q.Body).GetProperty("id").GetUInt32(); bool running = GameRunner.IsRunning;
                File.WriteAllText(GameRunner.TestDriveFile, id.ToString());
                var problem = running ? null : Play == null ? "Start the game from the launcher." : await Play();
                if (problem != null) { File.Delete(GameRunner.TestDriveFile); throw new InvalidOperationException(problem); }
                await Ok(new { running }); return;
            }
            case ("POST", "/api/export"): await Ok(new { file = Export(JsonSerializer.Deserialize<JsonElement>(q.Body).GetProperty("id").GetUInt32(), s) }); return;
            case ("GET", "/api/hubs"): await Ok(new { list = ModSpotDesigns.List(), used = s.NewModSpot ? s.OwnModSpot : "" }); return;
            case ("POST", "/api/hub/save"):
            {
                var r = JsonSerializer.Deserialize<HubRequest>(q.Body, Json) ?? throw new InvalidDataException("Nothing to save.");
                string id; lock (saving) id = ModSpotDesigns.Save(r.Id, JsonSerializer.SerializeToUtf8Bytes(r.Design), string.IsNullOrEmpty(r.Picture) ? null : Convert.FromBase64String(r.Picture));
                await Ok(new { id, used = s.NewModSpot && s.OwnModSpot == id }); return;
            }
            case ("POST", "/api/hub/export"):
            {
                var r = JsonSerializer.Deserialize<HubRequest>(q.Body, Json) ?? throw new InvalidDataException("Nothing to export.");
                string file; lock (saving) file = ModSpotDesigns.Export(r.Id ?? "", Convert.FromBase64String(r.Recipe ?? ""), [.. r.Pictures.Select(Convert.FromBase64String)]);
                await Ok(new { file }); return;
            }
            case ("POST", "/api/hub/import"): { string id; lock (saving) id = ModSpotDesigns.Import(q.Body); await Ok(new { id }); return; }
            case ("POST", "/api/hub/delete"):
            {
                var id = JsonSerializer.Deserialize<HubRequest>(q.Body, Json)?.Id ?? "";
                lock (saving) { ModSpotDesigns.Delete(id); if (s.OwnModSpot == id) { s.OwnModSpot = ""; s.Save(); ModSpotHub.RemoveOwn(); } }
                await Ok(new { ok = true }); return;
            }
            case ("POST", "/api/hub/use"):
            {
                // the ModSpot to play offline in: one of the player's (made from the recipe, or as it was made before), or with no id the one everyone is in
                var r = JsonSerializer.Deserialize<HubRequest>(q.Body, Json) ?? new();
                lock (saving)
                {
                    if (!string.IsNullOrEmpty(r.Id)) { if (!string.IsNullOrEmpty(r.Recipe)) ModSpotDesigns.Make(r.Id, Convert.FromBase64String(r.Recipe)); else if (ModSpotDesigns.FileOf(r.Id, "hub.bin") == null) throw new InvalidDataException("It has to be made for the game first."); }
                    s.NewModSpot = true; s.OwnModSpot = r.Id ?? ""; s.Save();
                }
                await Ok(new { online = s.OnlineEnabled, running = GameRunner.IsRunning }); return;
            }
            case ("POST", "/api/hub/play"):
            {
                if (GameRunner.IsRunning) throw new InvalidOperationException("The game is running already.");
                if ((Play == null ? "Start the game from the launcher." : await Play()) is { } problem) throw new InvalidOperationException(problem);
                await Ok(new { ok = true }); return;
            }
            case ("GET", "/api/store"):
                await Ok(!Directory.Exists(StoreDir) ? [] : Directory.GetFiles(StoreDir, "*.json").Select(f => new { key = Path.GetFileNameWithoutExtension(f), changed = Ms(File.GetLastWriteTimeUtc(f)), name = DraftName(f) }).ToArray()); return;
        }
        if ((m = Regex.Match(p, "^/api/store/([a-z0-9-]{1,40})$")).Success)
        {
            var f = Path.Combine(StoreDir, m.Groups[1].Value + ".json");
            if (q.Method == "PUT")
            {
                Directory.CreateDirectory(StoreDir);
                await File.WriteAllBytesAsync(f + ".new", q.Body); File.Move(f + ".new", f, true);
                await Ok(new { ok = true });
            }
            else if (q.Method == "DELETE") { File.Delete(f); await Ok(new { ok = true }); }
            else if (File.Exists(f)) await SendFile(net, q, f);
            else await Ok(null);
            return;
        }
        if (q.Method is "GET" or "HEAD")
        {
            if ((m = Regex.Match(p, @"^/api/track/(mine|downloaded|game)/(\d{1,10})/(trk|cmd|png)$")).Success && uint.TryParse(m.Groups[2].Value, out var id))
            {
                var f = FindTrack(m.Groups[1].Value, id); if (f != null) f = PathCase.Resolve(f[..^3] + m.Groups[3].Value.ToUpperInvariant());
                if (f != null && File.Exists(f)) { await SendFile(net, q, f); return; }
            }
            else if ((m = Regex.Match(p, "^/api/hub/([a-z0-9-]{1,40})/(design|picture)$")).Success)
            {
                if (ModSpotDesigns.FileOf(m.Groups[1].Value, m.Groups[2].Value == "design" ? "design.json" : "picture.jpg") is { } f) { await SendFile(net, q, f); return; }
            }
            else if ((m = Regex.Match(p, "^/api/res/(model|picture)/(\\d{1,10})$")).Success && uint.TryParse(m.Groups[2].Value, out var res))
            {   // one model or picture of a kart, a driver or a prop
                var d = m.Groups[1].Value == "model" ? await GameModels.ModelOf(res) : await GameModels.PictureOf(res);
                if (d != null) { await Send(net, 200, "application/octet-stream", d); return; }
            }
            else if ((m = Regex.Match(p, "^/api/res/character/([0-9A-F]{16})$")).Success)
            {   // who a racer is, by the number of its pictures
                if (GameCharacters.Of(Convert.ToUInt64(m.Groups[1].Value, 16)) is { } who) { await Send(net, 200, "application/octet-stream", who); return; }
            }
            else if (p.StartsWith("/game/")) { var f = GameFile(p["/game/".Length..]); if (f != null) { await SendFile(net, q, f); return; } if (Ground(p["/game/".Length..]) is { } g) { await Send(net, 200, "application/octet-stream", g); return; } }
            else if (Page(p == "/" ? "index.html" : p[1..]) is { } page) { await Send(net, 200, Mime(p == "/" ? ".html" : Path.GetExtension(p)), page); return; }
        }
        await Ok(new { error = "Not found" }, 404);
    }

    /// <summary>A draft's track name: the first value in the file ({"name":"…", as the page writes it).</summary>
    static string? DraftName(string file)
    {
        try
        {
            using var f = File.OpenRead(file); var b = new byte[2048]; int n = f.Read(b);
            var r = new Utf8JsonReader(b.AsSpan(0, n), false, default);
            return r.Read() && r.Read() && r.TokenType == JsonTokenType.PropertyName && r.ValueTextEquals("name") && r.Read() ? r.GetString() : null;
        }
        catch (Exception) { return null; }
    }

    /// <summary>One of the page's own files, packed into the launcher (MNRLauncher.Core.csproj).</summary>
    static byte[]? Page(string name)
    {
        using var s = typeof(TrackEditor).Assembly.GetManifestResourceStream("editor/" + name);
        if (s == null) return null;
        using var m = new MemoryStream(); s.CopyTo(m); return m.ToArray();
    }
    static string Mime(string ext) => ext.ToLowerInvariant() switch
    {
        ".html" => "text/html; charset=utf-8", ".js" => "text/javascript; charset=utf-8", ".css" => "text/css; charset=utf-8", ".json" => "application/json",
        ".png" => "image/png", ".jpg" => "image/jpeg", ".ttf" => "font/ttf", _ => "application/octet-stream",
    };

    // the page may only talk to this server, and no other page may show it in a frame
    const string Always = "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n" +
        "Content-Security-Policy: default-src 'self'; img-src 'self' data: blob:; style-src 'self' 'unsafe-inline'; frame-ancestors 'none'\r\n";
    static byte[] Head(int code, string type, long length, string more) => Encoding.Latin1.GetBytes(
        $"HTTP/1.1 {code} {code switch { 200 => "OK", 206 => "Partial Content", 302 => "Found", 403 => "Forbidden", 404 => "Not Found", 416 => "Range Not Satisfiable", _ => "Error" }}\r\n" +
        $"Content-Type: {type}\r\nContent-Length: {length}\r\n{Always}{more}\r\n");
    static async Task Send(Stream net, int code, string type, byte[] body, string more = "")
    {
        await net.WriteAsync(Head(code, type, body.Length, more)); await net.WriteAsync(body); await net.FlushAsync();
    }
    /// <summary>Sends a file, or the part of it the page asked for (the packs are large; it reads the pieces it needs).</summary>
    static async Task SendFile(Stream net, Request q, string file)
    {
        using var f = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 1 << 16, true);
        long from = 0, to = f.Length - 1; int code = 200; var more = "Accept-Ranges: bytes\r\n";
        var m = Regex.Match(q.Head.GetValueOrDefault("Range") ?? "", @"^bytes=(\d{1,18})-(\d{0,18})$");
        if (m.Success)
        {
            from = long.Parse(m.Groups[1].Value); if (m.Groups[2].Length > 0) to = Math.Min(to, long.Parse(m.Groups[2].Value));
            if (from > to) { await Send(net, 416, "text/plain", Array.Empty<byte>(), $"Content-Range: bytes */{f.Length}\r\n"); return; }
            code = 206; more += $"Content-Range: bytes {from}-{to}/{f.Length}\r\n";
        }
        long left = to - from + 1;
        await net.WriteAsync(Head(code, Mime(Path.GetExtension(file)), left, more));
        if (q.Method == "HEAD") return;
        f.Position = from; var b = new byte[1 << 16];
        while (left > 0) { int n = await f.ReadAsync(b.AsMemory(0, (int)Math.Min(b.Length, left))); if (n == 0) throw new IOException("The file got shorter."); await net.WriteAsync(b.AsMemory(0, n)); left -= n; }
        await net.FlushAsync();
    }

    // ---------------------------------------------------------------- without a web view

    /// <summary>For systems without a web view: opens the editor in a window of Edge or Chrome without their toolbars, else in the usual browser.</summary>
    public void OpenInBrowser(string? track = null, bool hub = false)
    {
        var url = Url + (hub ? "&hub=1" : "") + (track == null ? "" : "&open=" + track);
        foreach (var (exe, first) in Browsers())
            try
            {
                var psi = new ProcessStartInfo(exe) { UseShellExecute = false }; foreach (var a in first) psi.ArgumentList.Add(a);
                psi.ArgumentList.Add("--app=" + url); psi.ArgumentList.Add("--window-size=1500,900");
                if (Process.Start(psi) != null) return;
            }
            catch (Exception) { /* the next one */ }
        Platform.Platform.Current.OpenUrl(url);
    }

    static IEnumerable<(string exe, string[] args)> Browsers()
    {
        if (OperatingSystem.IsWindows())
        {
            foreach (var root in new[] { Environment.SpecialFolder.ProgramFilesX86, Environment.SpecialFolder.ProgramFiles, Environment.SpecialFolder.LocalApplicationData }.Select(Environment.GetFolderPath).Where(r => r.Length > 0))
                foreach (var rel in new[] { @"Microsoft\Edge\Application\msedge.exe", @"Google\Chrome\Application\chrome.exe" })
                    if (File.Exists(Path.Combine(root, rel))) yield return (Path.Combine(root, rel), []);
        }
        else if (OperatingSystem.IsMacOS())
        {
            foreach (var app in new[] { "Google Chrome", "Microsoft Edge" })
                if (File.Exists($"/Applications/{app}.app/Contents/MacOS/{app}")) yield return ($"/Applications/{app}.app/Contents/MacOS/{app}", []);
        }
        else
            foreach (var dir in (Environment.GetEnvironmentVariable("PATH") ?? "").Split(':').Where(d => d.StartsWith('/')))
                foreach (var name in new[] { "google-chrome", "chromium", "chromium-browser", "microsoft-edge" })
                    if (File.Exists(Path.Combine(dir, name))) yield return (Path.Combine(dir, name), []);
    }
}
