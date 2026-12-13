using System.Buffers.Binary;
using System.IO.Pipes;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace MNRLauncher.Core;

/// <summary>Discord's local RPC connection, without the SDK: the Discord app listens on the pipe discord-ipc-0..9
/// (Windows: \\.\pipe\discord-ipc-N; Linux: a Unix socket in $XDG_RUNTIME_DIR, also under app/com.discordapp.Discord
/// for the Flatpak and snap.discord for the Snap). Each frame: op (int32 LE), length (int32 LE), UTF-8 JSON.
/// op 0 = handshake {"v":1,"client_id":...}, answered by a READY dispatch; op 1 = a command such as SET_ACTIVITY.</summary>
public sealed class DiscordIpc : IDisposable
{
    readonly Stream stream;
    DiscordIpc(Stream s) { stream = s; }

    /// <summary>Opens the first discord-ipc pipe that answers; null if Discord isn't running.</summary>
    public static Stream? OpenPipe()
    {
        for (int i = 0; i < 10; i++)
        {
            try
            {
                if (OperatingSystem.IsWindows())
                {
                    var p = new NamedPipeClientStream(".", $"discord-ipc-{i}", PipeDirection.InOut, PipeOptions.Asynchronous);
                    try { p.Connect(200); return p; } catch (Exception) { p.Dispose(); }
                }
                else
                {
                    foreach (var dir in SocketDirs())
                    {
                        var path = Path.Combine(dir, $"discord-ipc-{i}");
                        if (!File.Exists(path)) continue;
                        var s = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
                        try { s.Connect(new UnixDomainSocketEndPoint(path)); return new NetworkStream(s, true); } catch (Exception) { s.Dispose(); }
                    }
                }
            }
            catch (Exception) { }
        }
        return null;
    }

    static IEnumerable<string> SocketDirs()
    {
        foreach (var v in new[] { "XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP" })
            if (Environment.GetEnvironmentVariable(v) is { Length: > 0 } d)
                foreach (var sub in new[] { "", "app/com.discordapp.Discord", "snap.discord", ".flatpak/com.discordapp.Discord/xdg-run" })
                    yield return Path.Combine(d, sub);
        yield return "/tmp";
    }

    /// <summary>Handshakes on a connected stream (the pipe, or a test's socket); throws if Discord refuses the application.</summary>
    public static DiscordIpc Connect(Stream s, string clientId)
    {
        var c = new DiscordIpc(s);
        try
        {
            c.Send(0, new JsonObject { ["v"] = 1, ["client_id"] = clientId });
            var (op, reply) = c.Receive();
            if (op != 1 || reply?["evt"]?.GetValue<string>() != "READY") throw new IOException("Discord refused the connection: " + reply?.ToJsonString());
            return c;
        }
        catch { c.Dispose(); throw; }
    }

    /// <summary>Sets (activity non-null) or clears (null) this process's activity; returns Discord's answer.</summary>
    public JsonNode? SetActivity(int pid, JsonObject? activity)
    {
        Send(1, new JsonObject
        {
            ["cmd"] = "SET_ACTIVITY",
            ["args"] = new JsonObject { ["pid"] = pid, ["activity"] = activity },
            ["nonce"] = Guid.NewGuid().ToString(),
        });
        var (op, reply) = Receive();
        if (op == 2) throw new IOException("Discord closed the connection: " + reply?.ToJsonString());
        if (reply?["evt"]?.GetValue<string>() == "ERROR") throw new IOException("Discord: " + reply["data"]?.ToJsonString());
        return reply;
    }

    void Send(int op, JsonNode body)
    {
        var data = Encoding.UTF8.GetBytes(body.ToJsonString());
        var frame = new byte[8 + data.Length];
        BinaryPrimitives.WriteInt32LittleEndian(frame, op);
        BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4), data.Length);
        data.CopyTo(frame, 8);
        stream.Write(frame); stream.Flush();
    }

    (int op, JsonNode? body) Receive()
    {
        var head = new byte[8];
        ReadAll(head);
        int op = BinaryPrimitives.ReadInt32LittleEndian(head), len = BinaryPrimitives.ReadInt32LittleEndian(head.AsSpan(4));
        if (len < 0 || len > 1 << 20) throw new IOException("Bad frame from Discord.");
        var body = new byte[len];
        ReadAll(body);
        try { return (op, JsonNode.Parse(body)); } catch (JsonException) { return (op, null); }
    }

    void ReadAll(byte[] b)
    {
        using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(5));
        int n = 0;
        while (n < b.Length)
        {
            int r = stream.ReadAsync(b.AsMemory(n), cts.Token).AsTask().GetAwaiter().GetResult();
            if (r <= 0) throw new IOException("Discord closed the connection.");
            n += r;
        }
    }

    public void Dispose() { try { stream.Dispose(); } catch (Exception) { } }
}

/// <summary>The launcher's Discord status while the game runs: every 5 s it reads the game's status.json (GameStatus)
/// and, when the text changed, sets the activity ("Hot Lap · Rumble Jungle", "Online · 8 racers", time elapsed since
/// that activity began, buttons for the website and the Discord server). Nothing at all happens while the Application ID
/// is empty (the Discord application isn't made yet) or the Settings switch is off; a Discord that isn't running is
/// tried again every 30 s. The activity is cleared when the game exits.</summary>
public sealed class DiscordPresence : IDisposable
{
    /// <summary>The Discord application (developer portal → Applications → its Application ID). Empty = no Discord status.
    /// The status shows the application's name ("Playing ...") and its art asset "logo".</summary>
    public const string ApplicationId = "1581666854672531578";
    public const string WebsiteUrl = "https://mnr.quackcraft.net";
    public const string InviteUrl = "https://discord.gg/CkDggKNHsM";

    readonly string appId, statusFile, root;
    readonly Func<bool> enabled;
    readonly Func<Stream?> open;
    readonly int pid;
    DiscordIpc? ipc;
    DateTime nextTry = DateTime.MinValue;
    string? shownKey;
    (string details, string state)? last;
    long since;
    Timer? timer;
    readonly object gate = new();

    /// <summary>The last activity sent (null = cleared or none), for tests and the log.</summary>
    public JsonObject? Shown { get; private set; }
    /// <summary>The last connection problem, if any.</summary>
    public string? Problem { get; private set; }

    public DiscordPresence(string appId, Func<bool> enabled, string statusFile, int pid, Func<Stream?>? open = null, string? root = null)
    {
        this.appId = appId; this.enabled = enabled; this.statusFile = statusFile; this.pid = pid;
        this.open = open ?? DiscordIpc.OpenPipe; this.root = root ?? Paths.Root;
    }

    /// <summary>Starts updating every 5 s for the running game; stops (and clears the status) when it exits. Null when
    /// there is no Application ID.</summary>
    public static DiscordPresence? StartFor(System.Diagnostics.Process game, Func<bool> enabled, string statusFile)
    {
        if (string.IsNullOrWhiteSpace(ApplicationId)) return null;
        var p = new DiscordPresence(ApplicationId, enabled, statusFile, Environment.ProcessId);
        p.timer = new Timer(_ => { try { p.Tick(DateTimeOffset.UtcNow.ToUnixTimeSeconds()); } catch (Exception) { } }, null, 3000, 5000);
        game.Exited += (_, _) => p.Dispose();
        return p;
    }

    /// <summary>The activity for a status: null when there's nothing to show.</summary>
    public static JsonObject Activity((string details, string state) text, long start) => new()
    {
        ["details"] = text.details,
        ["state"] = text.state,
        ["timestamps"] = new JsonObject { ["start"] = start },
        ["assets"] = new JsonObject { ["large_image"] = "logo", ["large_text"] = "ModNation Racers PC" },
        ["buttons"] = new JsonArray
        {
            new JsonObject { ["label"] = "Website", ["url"] = WebsiteUrl },
            new JsonObject { ["label"] = "Join the Discord", ["url"] = InviteUrl },
        },
    };

    /// <summary>One update: reads the status file and sends the activity if it changed. now = unix seconds.</summary>
    public void Tick(long now)
    {
        lock (gate)
        {
            if (string.IsNullOrWhiteSpace(appId)) return;
            if (!enabled()) { Clear(); return; }
            var st = GameStatus.Read(statusFile);
            var text = st?.Describe(root) ?? last;
            if (st != null && st.Time > 0 && now - st.Time > 60) text = null;   // the game stopped writing it
            if (text == null) { Clear(); return; }
            if (last?.details != text.Value.details) since = now;   // the elapsed time counts from the activity's start
            last = text;
            var key = $"{text.Value.details}\n{text.Value.state}\n{since}";
            if (key == shownKey && ipc != null) return;
            var a = Activity(text.Value, since);
            if (Send(a)) { shownKey = key; Shown = a; }
        }
    }

    bool Send(JsonObject? activity)
    {
        if (ipc == null)
        {
            if (DateTime.UtcNow < nextTry) return false;
            nextTry = DateTime.UtcNow.AddSeconds(30);
            var s = open();
            if (s == null) { Problem = "Discord isn't running."; return false; }
            try { ipc = DiscordIpc.Connect(s, appId); }
            catch (Exception e) { Problem = e.Message; return false; }
        }
        try { ipc.SetActivity(pid, activity); Problem = null; return true; }
        catch (Exception e) { Problem = e.Message; ipc.Dispose(); ipc = null; return false; }
    }

    void Clear()
    {
        if (shownKey == null) return;
        if (ipc != null) Send(null);
        shownKey = null; Shown = null;
    }

    public void Dispose()
    {
        lock (gate)
        {
            timer?.Dispose(); timer = null;
            try { Clear(); } catch (Exception) { }
            ipc?.Dispose(); ipc = null;
        }
    }
}
