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

    /// <summary>Handshakes on a connected stream (the pipe, or a test's socket); throws if Discord refuses the application.
    /// Afterwards a reader thread takes every frame: answers go to the command waiting for them (by nonce), events
    /// (ACTIVITY_JOIN: someone pressed Join on our status) to Event.</summary>
    public static DiscordIpc Connect(Stream s, string clientId)
    {
        var c = new DiscordIpc(s);
        try
        {
            c.Send(0, new JsonObject { ["v"] = 1, ["client_id"] = clientId });
            var (op, reply) = c.Receive(TimeSpan.FromSeconds(5));
            if (op != 1 || reply?["evt"]?.GetValue<string>() != "READY") throw new IOException("Discord refused the connection: " + reply?.ToJsonString());
            new Thread(c.ReadLoop) { IsBackground = true, Name = "Discord IPC" }.Start();
            return c;
        }
        catch { c.Dispose(); throw; }
    }

    /// <summary>An event from Discord: its name and data (on the reader thread).</summary>
    public event Action<string, JsonNode?>? Event;
    /// <summary>False once Discord closed the connection or a read failed.</summary>
    public bool Alive => !dead;
    volatile bool dead;
    readonly System.Collections.Concurrent.ConcurrentDictionary<string, TaskCompletionSource<(int, JsonNode?)>> waiting = new();

    void ReadLoop()
    {
        try
        {
            while (true)
            {
                var (op, body) = Receive(null);
                var nonce = body?["nonce"] is JsonValue nv && nv.TryGetValue<string>(out var ns) ? ns : null;
                if (nonce != null && waiting.TryRemove(nonce, out var w)) { w.TrySetResult((op, body)); continue; }
                if (op == 2) break;
                var evt = body?["evt"] is JsonValue ev && ev.TryGetValue<string>(out var es) ? es : null;
                if (evt != null && body?["cmd"]?.GetValue<string>() == "DISPATCH") try { Event?.Invoke(evt, body?["data"]); } catch (Exception) { }
            }
        }
        catch (Exception) { }
        dead = true;
        foreach (var w in waiting.Values) w.TrySetResult((2, null));
    }

    /// <summary>Sends a command and waits up to 5 s for Discord's answer; throws on an error or a closed connection.</summary>
    JsonNode? Command(string cmd, JsonObject args, string? evt = null)
    {
        if (dead) throw new IOException("Discord closed the connection.");
        var nonce = Guid.NewGuid().ToString();
        var w = new TaskCompletionSource<(int, JsonNode?)>(TaskCreationOptions.RunContinuationsAsynchronously);
        waiting[nonce] = w;
        var body = new JsonObject { ["cmd"] = cmd, ["args"] = args, ["nonce"] = nonce };
        if (evt != null) body["evt"] = evt;
        Send(1, body);
        if (!w.Task.Wait(TimeSpan.FromSeconds(5))) { waiting.TryRemove(nonce, out _); throw new IOException("Discord didn't answer."); }
        var (op, reply) = w.Task.Result;
        if (op == 2) throw new IOException("Discord closed the connection: " + reply?.ToJsonString());
        if (reply?["evt"] is JsonValue e && e.TryGetValue<string>(out var es) && es == "ERROR") throw new IOException("Discord: " + reply["data"]?.ToJsonString());
        return reply;
    }

    /// <summary>Sets (activity non-null) or clears (null) this process's activity; returns Discord's answer.</summary>
    public JsonNode? SetActivity(int pid, JsonObject? activity) => Command("SET_ACTIVITY", new JsonObject { ["pid"] = pid, ["activity"] = activity });

    /// <summary>Asks for an event (ACTIVITY_JOIN), which then arrives through Event.</summary>
    public void Subscribe(string evt) => Command("SUBSCRIBE", new JsonObject(), evt);

    readonly object sendGate = new();
    void Send(int op, JsonNode body)
    {
        var data = Encoding.UTF8.GetBytes(body.ToJsonString());
        var frame = new byte[8 + data.Length];
        BinaryPrimitives.WriteInt32LittleEndian(frame, op);
        BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4), data.Length);
        data.CopyTo(frame, 8);
        lock (sendGate) { stream.Write(frame); stream.Flush(); }
    }

    (int op, JsonNode? body) Receive(TimeSpan? timeout)
    {
        var head = new byte[8];
        ReadAll(head, timeout);
        int op = BinaryPrimitives.ReadInt32LittleEndian(head), len = BinaryPrimitives.ReadInt32LittleEndian(head.AsSpan(4));
        if (len < 0 || len > 1 << 20) throw new IOException("Bad frame from Discord.");
        var body = new byte[len];
        ReadAll(body, TimeSpan.FromSeconds(5));
        try { return (op, JsonNode.Parse(body)); } catch (JsonException) { return (op, null); }
    }

    void ReadAll(byte[] b, TimeSpan? timeout)
    {
        using var cts = timeout is { } t ? new CancellationTokenSource(t) : new CancellationTokenSource();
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

/// <summary>Who may join the player from their Discord status (Settings.DiscordJoin): nobody (no Join button), their
/// friends in the game (RPCN friends), or anyone. Friends can always join from the game's own friends list.</summary>
public enum JoinPolicy { Closed, Friends, Open }

/// <summary>A player to join (or ourselves, as the host): their online name and whom they let join.</summary>
public sealed record JoinTarget(string Npid, JoinPolicy Policy)
{
    static readonly System.Text.RegularExpressions.Regex SecretRx = new(@"^mnr1 ([of]) ([A-Za-z0-9_-]{3,16})$");

    /// <summary>The Discord join secret: "mnr1 o|f name". Discord hands it only to someone who pressed Join.</summary>
    public string Secret => $"mnr1 {(Policy == JoinPolicy.Open ? 'o' : 'f')} {Npid}";
    /// <summary>The line for the game's MNR_JOIN_FILE (host.c npb_join_check): "o|f name".</summary>
    public string FileLine => $"{(Policy == JoinPolicy.Open ? 'o' : 'f')} {Npid}";

    /// <summary>A join secret back to the player; null if it isn't ours.</summary>
    public static JoinTarget? FromSecret(string? secret)
    {
        var m = SecretRx.Match(secret ?? "");
        return m.Success ? new JoinTarget(m.Groups[2].Value, m.Groups[1].Value == "o" ? JoinPolicy.Open : JoinPolicy.Friends) : null;
    }

    /// <summary>The setting's value ("closed", "friends", "open"; anything else = friends).</summary>
    public static JoinPolicy PolicyOf(string? setting) => setting?.Trim().ToLowerInvariant() switch
    {
        "closed" => JoinPolicy.Closed,
        "open" => JoinPolicy.Open,
        _ => JoinPolicy.Friends,
    };

    /// <summary>Us as a host others can join: online play on, an RPCN account, and a policy that isn't Closed.</summary>
    public static JoinTarget? Host(Settings s)
    {
        var policy = PolicyOf(s.DiscordJoin);
        var npid = s.RpcnUser.Trim();
        if (policy == JoinPolicy.Closed || !s.OnlineEnabled || npid.Length == 0 || string.IsNullOrEmpty(s.RpcnPasswordProtected)) return null;
        return SecretRx.IsMatch($"mnr1 o {npid}") ? new JoinTarget(npid, policy) : null;
    }

    /// <summary>The file the launcher writes a player to join into, and the game reads (MNR_JOIN_FILE).</summary>
    public static string File => Path.Combine(Paths.LauncherData, "join.txt");

    /// <summary>The join request the game sends a player to get their game's join data (host.c npb_join_check), as the
    /// relay shows it (RpcnClient.MessageLine: main type 1, these 8 bytes).</summary>
    public const string RequestHex = "0000053B00000000";

    /// <summary>Whether the host's relay passes a message line to their game: a join request from someone who isn't their
    /// friend only when they let anyone join. Every other message passes.</summary>
    public static bool Passes(string line, Func<string, bool> isFriend, JoinPolicy policy)
    {
        var t = line.Split(' ');
        if (t.Length < 7 || t[0] != "msg" || t[3] != "1" || t[6] != RequestHex) return true;
        return policy == JoinPolicy.Open || isFriend(t[1]);
    }
}

/// <summary>The launcher's Discord status: every 5 s while the game runs it reads the game's status.json (GameStatus)
/// and, when the text changed, sets the activity ("Hot Lap · Rumble Jungle", "Online · 8 racers", time elapsed since
/// that activity began). While others can join (JoinTarget.Host, in the Modspot, a room or an online race) the status
/// carries a party and a join secret, so Discord shows a Join button; otherwise it has buttons for the website and the
/// Discord server (Discord takes one or the other, not both). The connection stays open while the launcher runs, so a
/// Join pressed on someone else's status arrives (ACTIVITY_JOIN) even before the game starts: JoinRequested. Nothing at
/// all happens while the Application ID is empty or the Settings switch is off; a Discord that isn't running is tried
/// again every 30 s.</summary>
public sealed class DiscordPresence : IDisposable
{
    /// <summary>The Discord application (developer portal → Applications → its Application ID). Empty = no Discord status.
    /// The status shows the application's name ("Playing ...") and its art asset "logo".</summary>
    public const string ApplicationId = "1581666854672531578";
    public const string WebsiteUrl = "https://mnr.quackcraft.net";
    public const string InviteUrl = "https://discord.gg/CkDggKNHsM";

    readonly string appId, statusFile, root;
    readonly Func<bool> enabled, playing;
    readonly Func<JoinTarget?> host;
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
    /// <summary>Someone pressed Join on a player's Discord status and Discord passed it to us (on Discord's reader thread).</summary>
    public event Action<JoinTarget>? JoinRequested;

    public DiscordPresence(string appId, Func<bool> enabled, string statusFile, int pid, Func<Stream?>? open = null, string? root = null,
                           Func<JoinTarget?>? host = null, Func<bool>? playing = null)
    {
        this.appId = appId; this.enabled = enabled; this.statusFile = statusFile; this.pid = pid;
        this.open = open ?? DiscordIpc.OpenPipe; this.root = root ?? Paths.Root;
        this.host = host ?? (() => null); this.playing = playing ?? (() => true);
    }

    static readonly object startGate = new();
    /// <summary>The launcher's presence once started.</summary>
    public static DiscordPresence? Current { get; private set; }

    /// <summary>Starts the launcher's one presence (again = the one already running): checked every 5 s. register = also
    /// tell Discord how to start the launcher when Join is pressed while it isn't running (the window app, not test modes).
    /// Null when there is no Application ID.</summary>
    public static DiscordPresence? Start(Func<Settings> settings, bool register)
    {
        if (string.IsNullOrWhiteSpace(ApplicationId)) return null;
        lock (startGate)
        {
            if (Current != null) return Current;
            var p = new DiscordPresence(ApplicationId, () => settings().DiscordStatus, GameStatus.File, Environment.ProcessId,
                                        host: () => JoinTarget.Host(settings()), playing: () => GameRunner.IsRunning);
            p.timer = new Timer(_ => { try { p.Tick(DateTimeOffset.UtcNow.ToUnixTimeSeconds()); } catch (Exception) { } }, null, 1000, 5000);
            Current = p;
        }
        if (register) try { RegisterLaunch(ApplicationId); } catch (Exception) { }
        return Current;
    }

    /// <summary>Tells Discord how to start the launcher for a Join pressed while it isn't running (as Discord's own
    /// discord-rpc does): Windows, the per-user URL handler discord-&lt;id&gt;; Linux, a desktop entry for it.</summary>
    static void RegisterLaunch(string id)
    {
        var exe = Environment.ProcessPath;
        if (string.IsNullOrEmpty(exe)) return;
        if (OperatingSystem.IsWindows())
        {
            using var k = Microsoft.Win32.Registry.CurrentUser.CreateSubKey($@"Software\Classes\discord-{id}");
            k.SetValue("", $"URL:Run game {id} protocol");
            k.SetValue("URL Protocol", "");
            using (var icon = k.CreateSubKey("DefaultIcon")) icon.SetValue("", exe);
            using var cmd = k.CreateSubKey(@"shell\open\command");
            cmd.SetValue("", $"\"{exe}\"");
        }
        else if (OperatingSystem.IsLinux())
        {
            var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            var apps = Path.Combine(Environment.GetEnvironmentVariable("XDG_DATA_HOME") is { Length: > 0 } x ? x : Path.Combine(home, ".local", "share"), "applications");
            Directory.CreateDirectory(apps);
            var file = Path.Combine(apps, $"discord-{id}.desktop");
            var text = $"[Desktop Entry]\nName=ModNation Racers PC\nExec=\"{exe}\" %u\nType=Application\nNoDisplay=true\nCategories=Discord;Games;\nMimeType=x-scheme-handler/discord-{id};\n";
            if (!System.IO.File.Exists(file) || System.IO.File.ReadAllText(file) != text)
            {
                System.IO.File.WriteAllText(file, text);
                try { System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("xdg-mime", $"default discord-{id}.desktop x-scheme-handler/discord-{id}") { UseShellExecute = false })?.WaitForExit(5000); } catch (Exception) { }
            }
        }
    }

    /// <summary>Whether others can join while the game shows this status: in the Modspot, a room or an online race.</summary>
    public static bool Joinable(GameStatus st) => GameStatus.ActivityOf(st.State) switch
    {
        GameStatus.Activity.Modspot or GameStatus.Activity.Lobby => true,
        GameStatus.Activity.Racing => st.Online,
        _ => false,
    };

    /// <summary>The activity for a status; with a host (we can be joined) it has a party and a join secret instead of
    /// the link buttons.</summary>
    public static JsonObject Activity((string details, string state) text, long start, JoinTarget? host = null)
    {
        var a = new JsonObject
        {
            ["details"] = text.details,
            ["state"] = text.state,
            ["timestamps"] = new JsonObject { ["start"] = start },
            ["assets"] = new JsonObject { ["large_image"] = "logo", ["large_text"] = "ModNation Racers PC" },
        };
        if (host != null)
        {
            var id = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(Encoding.UTF8.GetBytes("mnr-party " + host.Npid)))[..16].ToLowerInvariant();
            a["party"] = new JsonObject { ["id"] = id };
            a["secrets"] = new JsonObject { ["join"] = host.Secret };
        }
        else
            a["buttons"] = new JsonArray
            {
                new JsonObject { ["label"] = "Website", ["url"] = WebsiteUrl },
                new JsonObject { ["label"] = "Join the Discord", ["url"] = InviteUrl },
            };
        return a;
    }

    /// <summary>One update: keeps the connection (for joins), reads the status file while the game runs and sends the
    /// activity if it changed. now = unix seconds.</summary>
    public void Tick(long now)
    {
        lock (gate)
        {
            if (string.IsNullOrWhiteSpace(appId)) return;
            if (!enabled()) { Clear(); return; }
            if (!Connected()) return;
            if (!playing()) { last = null; Clear(); return; }
            var st = GameStatus.Read(statusFile);
            var text = st?.Describe(root) ?? last;
            if (st != null && st.Time > 0 && now - st.Time > 60) text = null;   // the game stopped writing it
            if (text == null) { Clear(); return; }
            if (last?.details != text.Value.details) since = now;   // the elapsed time counts from the activity's start
            last = text;
            var h = st != null && Joinable(st) ? host() : null;
            var key = $"{text.Value.details}\n{text.Value.state}\n{since}\n{h?.Secret}";
            if (key == shownKey) return;
            var a = Activity(text.Value, since, h);
            if (Send(a)) { shownKey = key; Shown = a; }
        }
    }

    /// <summary>(gate held) Connects if needed (at most every 30 s) and asks for ACTIVITY_JOIN.</summary>
    bool Connected()
    {
        if (ipc is { Alive: true }) return true;
        if (ipc != null) { ipc.Dispose(); ipc = null; shownKey = null; Shown = null; }
        if (DateTime.UtcNow < nextTry) return false;
        nextTry = DateTime.UtcNow.AddSeconds(30);
        var s = open();
        if (s == null) { Problem = "Discord isn't running."; return false; }
        try
        {
            var c = DiscordIpc.Connect(s, appId);
            c.Event += OnEvent;
            try { c.Subscribe("ACTIVITY_JOIN"); } catch (Exception e) { c.Dispose(); throw new IOException("Discord: " + e.Message); }
            ipc = c; Problem = null; shownKey = null;
            return true;
        }
        catch (Exception e) { Problem = e.Message; return false; }
    }

    void OnEvent(string evt, JsonNode? data)
    {
        if (evt != "ACTIVITY_JOIN") return;
        var secret = data?["secret"] is JsonValue v && v.TryGetValue<string>(out var s) ? s : null;
        if (JoinTarget.FromSecret(secret) is { } t) JoinRequested?.Invoke(t);
    }

    bool Send(JsonObject? activity)
    {
        if (ipc == null) return false;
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
