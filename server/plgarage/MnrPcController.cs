using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Text;
using System.Text.Json;
using System.Xml.Linq;
using GameServer.Models;
using GameServer.Models.GameBrowser;
using GameServer.Models.PlayerData;
using GameServer.Models.PlayerData.PlayerCreations;
using GameServer.Utils;
using System.Threading.Tasks;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.AspNetCore.Mvc;

[assembly: HostingStartup(typeof(GameServer.Controllers.MnrPc.MnrPcGuard))]

namespace GameServer.Controllers.MnrPc
{
    /// <summary>PLGarage's /api/... routes (its moderation API: deleting users and creations, bans, moderator accounts,
    /// plus player and creation lookups) are answered only on this machine, the local network and Tailscale. The game
    /// never uses them (it talks to the .xml routes), so players lose nothing; from anywhere else they answer 404.
    /// Runs as an ASP.NET hosting startup in PLGarage's own assembly, before everything else, so the client's real
    /// address is kept and nothing in PLGarage changes. Each refused request is written to the log.</summary>
    public sealed class MnrPcGuard : IHostingStartup, IStartupFilter
    {
        public void Configure(IWebHostBuilder builder) =>
            builder.ConfigureServices(services =>
            {
                services.AddSingleton<IStartupFilter>(this);
                services.AddHostedService<MnrPcHotLapBoard>();
                services.AddHostedService<MnrPcHotLapPick>();
            });

        public Action<IApplicationBuilder> Configure(Action<IApplicationBuilder> next) => app =>
        {
            app.Use(async (HttpContext ctx, Func<Task> nextStep) =>
            {
                string path = (ctx.Request.Path.Value ?? "").TrimStart('/', '\\');
                if (path.StartsWith("api", StringComparison.OrdinalIgnoreCase) && !Allowed(ctx.Connection.RemoteIpAddress))
                {
                    Console.WriteLine($"[mnrpc guard] refused {ctx.Connection.RemoteIpAddress} {ctx.Request.Method} /{path}");
                    ctx.Response.StatusCode = 404;
                    return;
                }
                await nextStep();
            });
            next(app);
        };

        static bool Allowed(IPAddress ip)
        {
            if (ip == null) return false;
            if (ip.IsIPv4MappedToIPv6) ip = ip.MapToIPv4();
            if (IPAddress.IsLoopback(ip)) return true;
            byte[] b = ip.GetAddressBytes();
            if (b.Length != 4) return false;
            return (b[0] == 192 && b[1] == 168 && b[2] == 137)         // this server's network (the Windows PC's shared connection)
                || (b[0] == 100 && b[1] >= 64 && b[1] <= 127);           // Tailscale
        }
    }
}

namespace GameServer.Controllers.MnrPc
{
    /// <summary>The daily Hot Lap board (scores in sub group 700) is meant for today's Hot Lap track only, but an online
    /// Hot Lap race on any other track is stored there too (Bombd reports it as ONLINE_HOT_SEAT_RACE), and PLGarage's
    /// board doesn't filter by track: the Modspot's Hot Lap booth then mixes tracks. Every 30 seconds this moves such times
    /// to that track's Time Trial board (703), keeping each player's best lap, which is what PLGarage already does with a
    /// single-player Hot Lap on another track (create_finish_and_post_stats). A moved time keeps its ghost: the ghost file
    /// moves from the Hot Lap folder to the Time Trial one, where the game downloads a Time Trial board's ghosts. Today's
    /// track's times are copied to its Time Trial board as they come (Mirror), so their ghosts can be raced the same day.</summary>
    public sealed class MnrPcHotLapBoard(IUGCStorage storage) : Microsoft.Extensions.Hosting.BackgroundService
    {
        protected override async Task ExecuteAsync(System.Threading.CancellationToken stop)
        {
            while (!stop.IsCancellationRequested)
            {
                try { Tidy(); }
                catch (Exception e) { Console.WriteLine($"[mnrpc hotlap] {e.Message}"); }
                try { CheckBooth(); }
                catch (Exception e) { Console.WriteLine($"[mnrpc booth] {e.Message}"); }
                try { await Task.Delay(TimeSpan.FromSeconds(30), stop); } catch (TaskCanceledException) { }
            }
        }

        /// <summary>A moved Hot Lap time's ghost: from ghost_car_data/ONLINE_HOT_SEAT_RACE to ONLINE_TIME_TRIAL_RACE (same
        /// platform, track and player); copied instead with keep. False when it has none or it can't be moved.</summary>
        bool MoveGhost(Score s, bool keep = false)
        {
            if (string.IsNullOrEmpty(s.GhostCarDataMD5)) return false;
            try
            {
                using var src = storage.LoadGhostCarData(GameType.ONLINE_HOT_SEAT_RACE, s.Platform, s.SubKeyId, s.PlayerId);
                if (src == null) return false;
                var data = new MemoryStream();
                src.CopyTo(data);
                if (data.Length == 0) return false;
                data.Position = 0;
                storage.SaveGhostCarData(GameType.ONLINE_TIME_TRIAL_RACE, s.Platform, s.SubKeyId, s.PlayerId, data);
                if (!keep) storage.RemoveGhostCarData(GameType.ONLINE_HOT_SEAT_RACE, s.Platform, s.SubKeyId, s.PlayerId);
                return true;
            }
            catch (Exception e) { Console.WriteLine($"[mnrpc hotlap] ghost of player {s.PlayerId} on {s.SubKeyId} not moved: {e.Message}"); return false; }
        }

        void Tidy()
        {
            var hot = GameServer.Implementation.Common.ContentUpdates.ReadHotlapData();
            if (hot == null || hot.TrackId == 0) return;
            using var db = new Database();
            Mirror(db, hot.TrackId);
            // the Extreme Hot Lap board (HOT_LAP_EXTREME, a fourth speed class of the PC version) is today's track's only: a new day starts it empty
            var old = db.Scores.Where(s => s.IsMNR && s.SubGroupId == (int)GameType.HOT_LAP_EXTREME - 10 && s.SubKeyId != hot.TrackId).ToList();
            if (old.Count > 0)
            {
                db.Scores.RemoveRange(old); db.SaveChanges();
                Console.WriteLine($"[mnrpc hotlap] {old.Count} Extreme Hot Lap time(s) of the last day removed");
            }
            var stray = db.Scores.Where(s => s.IsMNR && s.SubGroupId == 700 && s.SubKeyId != hot.TrackId).ToList();
            if (stray.Count == 0) return;
            foreach (var s in stray)
            {
                var tt = db.Scores.FirstOrDefault(t => t.IsMNR && t.SubGroupId == 703 && t.SubKeyId == s.SubKeyId
                    && t.PlayerId == s.PlayerId && t.Platform == s.Platform);
                if (tt == null) { s.SubGroupId = 703; if (!MoveGhost(s)) s.GhostCarDataMD5 = null; continue; }
                if (s.BestLapTime > 0 && (tt.BestLapTime <= 0 || s.BestLapTime < tt.BestLapTime))
                {
                    tt.BestLapTime = s.BestLapTime; tt.FinishTime = s.FinishTime; tt.Points = s.Points;
                    tt.CharacterIdx = s.CharacterIdx; tt.KartIdx = s.KartIdx;
                    tt.UpdatedAt = s.UpdatedAt;
                    tt.GhostCarDataMD5 = MoveGhost(s) ? s.GhostCarDataMD5 : null;   // (no ghost of this lap: none rather than a slower lap's)
                }
                else if (!string.IsNullOrEmpty(s.GhostCarDataMD5))   // (kept by Mirror already, or slower: its Hot Lap ghost goes)
                {
                    try { storage.RemoveGhostCarData(GameType.ONLINE_HOT_SEAT_RACE, s.Platform, s.SubKeyId, s.PlayerId); }
                    catch (Exception e) { Console.WriteLine($"[mnrpc hotlap] ghost of player {s.PlayerId} on {s.SubKeyId} not removed: {e.Message}"); }
                }
                db.Scores.Remove(s);
            }
            db.SaveChanges();
            Console.WriteLine($"[mnrpc hotlap] moved {stray.Count} Hot Lap time(s) off the daily board (today's track is {hot.TrackId})");
        }

        /// <summary>Today's Hot Lap times on that track's Time Trial board too: the game races the Time Trial board's ghosts
        /// (in Time Trial, and in a single-player Hot Lap on the PC), and it would only get today's laps there at midnight,
        /// when Tidy moves them. Each player's daily best is copied to their Time Trial row when it is better, with its
        /// ghost (copied, the Hot Lap one stays for the Modspot booth). Tidy then finds an equal row and drops the daily one.</summary>
        void Mirror(Database db, int track)
        {
            var today = db.Scores.Where(s => s.IsMNR && s.SubGroupId == 700 && s.SubKeyId == track && s.BestLapTime > 0).ToList();
            int n = 0;
            foreach (var s in today)
            {
                var tt = db.Scores.FirstOrDefault(t => t.IsMNR && t.SubGroupId == 703 && t.SubKeyId == track
                    && t.PlayerId == s.PlayerId && t.Platform == s.Platform);
                if (tt != null && tt.BestLapTime > 0 && tt.BestLapTime <= s.BestLapTime) continue;
                if (tt == null)
                {
                    tt = new Score { CreatedAt = s.CreatedAt, Platform = s.Platform, PlayerId = s.PlayerId, PlaygroupSize = s.PlaygroupSize,
                        SubGroupId = 703, SubKeyId = track, IsMNR = true, Latitude = s.Latitude, Longitude = s.Longitude, LocationTag = s.LocationTag };
                    db.Scores.Add(tt);
                }
                tt.BestLapTime = s.BestLapTime; tt.FinishTime = s.FinishTime; tt.Points = s.Points;
                tt.CharacterIdx = s.CharacterIdx; tt.KartIdx = s.KartIdx; tt.UpdatedAt = s.UpdatedAt;
                tt.GhostCarDataMD5 = MoveGhost(s, keep: true) ? s.GhostCarDataMD5 : null;
                n++;
            }
            if (n == 0) return;
            db.SaveChanges();
            Console.WriteLine($"[mnrpc hotlap] copied {n} Hot Lap time(s) on today's track {track} to its Time Trial board");
        }

        /// <summary>The Coming Attractions track's best lap: its Time Trial board (703), where its Hot Lap times end up, or
        /// the daily board (700) for the 30 seconds before Tidy moves one. (seconds, player) or null.</summary>
        public static (float time, string who)? BoothBest(Database db, int track)
        {
            var s = db.Scores.Where(x => x.IsMNR && (x.SubGroupId == 703 || x.SubGroupId == 700) && x.SubKeyId == track && x.BestLapTime > 0)
                .OrderBy(x => x.BestLapTime).FirstOrDefault();
            if (s == null) return null;
            return (s.BestLapTime, db.Users.Where(u => u.UserId == s.PlayerId).Select(u => u.Username).FirstOrDefault() ?? "");
        }

        /// <summary>A lap time as the game shows it: 1:27.07.</summary>
        public static string LapTime(float t)
        {
            int cs = (int)Math.Round(t * 100);
            return $"{cs / 6000}:{cs % 6000 / 100:00}.{cs % 100:00}";
        }

        static string? boothSeen;   // the booth's track and best lap at the last check (null: not checked yet)

        /// <summary>Bombd reads the booth's line (with the best lap) only when told to: tell it when the best lap changes.</summary>
        static void CheckBooth()
        {
            var st = MnrPcHotLapPick.Read();
            if (st == null || st.Booth == 0) return;
            using var db = new Database();
            var b = BoothBest(db, st.Booth);
            string now = $"{st.Booth}:" + (b == null ? "" : $"{LapTime(b.Value.time)} {b.Value.who}");
            bool changed = boothSeen != null && now != boothSeen && boothSeen.StartsWith($"{st.Booth}:");   // (a new day's track is announced by the pick)
            boothSeen = now;
            if (!changed) return;
            GameServer.Implementation.Common.ServerCommunication.NotifyHotSeatPlaylistReset();
            Console.WriteLine($"[mnrpc booth] best lap now {(b == null ? "none" : $"{LapTime(b.Value.time)} by {b.Value.who}")}: told the game servers");
        }
    }

    /// <summary>The daily tracks of two Modspot booths. The Hot Lap booth: an official track (PLGarage picks only tracks
    /// with the track editor's "Auto Reset" setting; ours takes the official ones and doesn't repeat the last 60). The
    /// Coming Attractions booth (the game's DLC Demo booth, unused since the original servers): a track from the archive's
    /// "Top Tracks" pack and one uploaded to this server by turns, day by day (an upload from the last 30 days first; Top
    /// Tracks again while nobody has uploaded one; never one made in Road Trip on the PS Vita); Bombd
    /// reads it from mnrpc/booth. Picked shortly after PLGarage's own midnight pick, which this replaces. The first start
    /// picks at once. State: mnrpc.hotlap.json beside the app.</summary>
    public sealed class MnrPcHotLapPick(IUGCStorage storage) : Microsoft.Extensions.Hosting.BackgroundService
    {
        public sealed class State
        {
            public string Day { get; set; } = "";
            public List<int> Recent { get; set; } = new();
            public int Booth { get; set; }
            public string BoothKind { get; set; } = "";
            public List<int> RecentBooth { get; set; } = new();
        }
        static string StateFile => Path.Combine(AppContext.BaseDirectory, "mnrpc.hotlap.json");
        public static State? Read() { try { return File.Exists(StateFile) ? JsonSerializer.Deserialize<State>(File.ReadAllText(StateFile)) : null; } catch (Exception) { return null; } }

        protected override async Task ExecuteAsync(System.Threading.CancellationToken stop)
        {
            while (!stop.IsCancellationRequested)
            {
                try { Check(); }
                catch (Exception e) { Console.WriteLine($"[mnrpc hotlap] pick failed: {e.Message}"); }
                try { await Task.Delay(TimeSpan.FromMinutes(1), stop); } catch (TaskCanceledException) { }
            }
        }

        /// <summary>An uploaded track became the Community Hot Lap: a mail in the creator's in-game inbox, from the server's
        /// own account (ufg, user 1).</summary>
        static void TellCreator(Database db, int track)
        {
            try
            {
                var c = db.PlayerCreations.Where(p => p.PlayerCreationId == track)
                    .Select(p => new { p.PlayerId, p.Name, By = p.Author.Username }).FirstOrDefault();
                int from = db.Users.Where(u => u.Username == "ufg").Select(u => u.UserId).FirstOrDefault();
                if (c == null || from == 0 || c.PlayerId == from) return;
                string body = $"Your track {c.Name} is today's Community Hot Lap! Players are racing it at the Community Hot Laps booth in the Modspot.";
                db.MailMessages.Add(new MailMessageData
                {
                    Subject = "Community Hot Lap!", Body = body.Length > 250 ? body[..250] : body, RecipientList = c.By ?? "",
                    Type = MailMessageType.WEBSITE, RecipientId = c.PlayerId, SenderId = from,
                    CreatedAt = TimeUtils.Now, UpdatedAt = TimeUtils.Now
                });
                db.SaveChanges();
                Console.WriteLine($"[mnrpc hotlap] told {c.By} their track is the Community Hot Lap");
            }
            catch (Exception e) { Console.WriteLine($"[mnrpc hotlap] couldn't mail the creator: {e.Message}"); }
        }

        /// <summary>A track made in Road Trip on the PS Vita, imported by the launcher (VitaImport.cs): "VITA" at 0x28 of the
        /// track file's header, which follows data.bin's own 12 bytes.</summary>
        static bool FromVita(IUGCStorage storage, int id)
        {
            try
            {
                using var s = storage.LoadPlayerCreation(id, "data.bin"); if (s == null) return false;
                var head = new byte[12 + 0x2C]; int n = s.ReadAtLeast(head, head.Length, false);
                return n == head.Length && head.AsSpan(0, 3).SequenceEqual("CTH"u8) && head.AsSpan(12, 4).SequenceEqual("QCMP"u8) && head.AsSpan(12 + 0x28, 4).SequenceEqual("VITA"u8);
            }
            catch (Exception e) { Console.WriteLine($"[mnrpc hotlap] can't read track {id}: {e.Message}"); return false; }
        }

        void Check()
        {
            var st = File.Exists(StateFile) ? JsonSerializer.Deserialize<State>(File.ReadAllText(StateFile)) ?? new() : null;
            var now = DateTime.Now; string today = now.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);
            if (st != null && st.Day == today && st.Booth != 0) return;
            if (st != null && st.Day != today && now - now.Date < TimeSpan.FromMinutes(3)) return;   // after PLGarage's pick at midnight
            bool newDay = st == null || st.Day != today;
            st ??= new();
            using var db = new Database();
            var packs = MnrPcArchive.Packs();
            var archived = new HashSet<int>(packs.Values.SelectMany(v => v));
            var top = new HashSet<int>(packs.TryGetValue("Top Tracks", out var t) ? t : new());
            var ok = db.PlayerCreations.Where(c => c.IsMNR && c.Platform == Platform.PS3
                    && c.ModerationStatus != ModerationStatus.BANNED && c.ModerationStatus != ModerationStatus.ILLEGAL
                    && (c.Type == PlayerCreationType.TRACK || c.Type == PlayerCreationType.STORY))
                .Select(c => new { c.PlayerCreationId, c.Type, c.AutoReset, c.CreatedAt }).ToList();
            List<int> Fresh(IEnumerable<int> ids, List<int> recent) { var l = ids.ToList(); var f = l.Where(i => !recent.Contains(i)).ToList(); return f.Count > 0 ? f : l; }
            var official = ok.Where(c => c.Type == PlayerCreationType.STORY && c.AutoReset).Select(c => c.PlayerCreationId).ToList();
            var archive = ok.Where(c => c.Type == PlayerCreationType.TRACK && top.Contains(c.PlayerCreationId)).Select(c => c.PlayerCreationId).ToList();
            var community = ok.Where(c => c.Type == PlayerCreationType.TRACK && !archived.Contains(c.PlayerCreationId)).Select(c => c.PlayerCreationId)
                .Where(i => !FromVita(storage, i) && !MnrPcRoadTrip.Needs(i)).ToList();   // (tracks from the PS Vita are never a Hot Lap, and a booth's track is for everyone)

            if (newDay)
            {   // the Hot Lap booth: an official track
                var pool = Fresh(official, st.Recent);
                if (pool.Count > 0)
                {
                    int pick = pool[Random.Shared.Next(pool.Count)];
                    db.Scores.RemoveRange(db.Scores.Where(s => s.SubGroupId == 700 && s.IsMNR).ToList());   // the new day's board starts empty
                    db.SaveChanges();
                    var hot = GameServer.Implementation.Common.ContentUpdates.ReadHotlapData() ?? new GameServer.Models.Config.HotLapData { Queue = new() };
                    hot.TrackId = pick;
                    GameServer.Implementation.Common.ContentUpdates.WriteHotlapData(hot);
                    st.Recent.Add(pick); if (st.Recent.Count > 60) st.Recent.RemoveRange(0, st.Recent.Count - 60);
                    Console.WriteLine($"[mnrpc hotlap] today's Hot Lap track: {pick} (official)");
                }
                else Console.WriteLine("[mnrpc hotlap] no official track to pick");
            }
            {   // the Coming Attractions booth: the archive's Top Tracks and uploads by turns, whichever the last day didn't
                // have (so a day without uploads to pick from doesn't break the turns); uploads: the newest 30 days' first
                bool uploads = st.BoothKind != "uploaded here" && community.Count > 0;
                var uploaded = new HashSet<int>(community);
                var newest = ok.Where(c => uploaded.Contains(c.PlayerCreationId) && c.CreatedAt > now.AddDays(-30))
                    .Select(c => c.PlayerCreationId).Where(i => !st.RecentBooth.Contains(i)).ToList();
                var pool = uploads && newest.Count > 0 ? newest : Fresh(uploads ? community : archive, st.RecentBooth);
                if (pool.Count == 0) pool = Fresh(archive.Concat(community), st.RecentBooth);
                if (pool.Count > 0)
                {
                    st.Booth = pool[Random.Shared.Next(pool.Count)];
                    st.BoothKind = community.Contains(st.Booth) ? "uploaded here" : "archive Top Tracks";
                    st.RecentBooth.Add(st.Booth); if (st.RecentBooth.Count > 60) st.RecentBooth.RemoveRange(0, st.RecentBooth.Count - 60);
                    Console.WriteLine($"[mnrpc hotlap] today's Coming Attractions track: {st.Booth} ({st.BoothKind})");
                    if (st.BoothKind == "uploaded here") TellCreator(db, st.Booth);
                }
                else Console.WriteLine("[mnrpc hotlap] no track for the Coming Attractions booth");
            }
            st.Day = today;
            File.WriteAllText(StateFile, JsonSerializer.Serialize(st));
            try { GameServer.Implementation.Common.ServerCommunication.NotifyHotSeatPlaylistReset(); }   // Bombd re-reads both booths
            catch (Exception e) { Console.WriteLine($"[mnrpc hotlap] couldn't tell the game servers: {e.Message}"); }
        }
    }

    /// <summary>The community archive: creations as the PS3 game saved them after downloading them from the original
    /// servers (Data\Download\&lt;Type&gt;\&lt;id&gt;_&lt;NAME&gt;.CMD with its .SAV or .TRK and .PNG), put on this server
    /// under their original ids so players can find and download them in the game and in the launcher.
    ///
    /// Each creation is checked first: the .CMD's magic, its id and type, and both of the game's CRC-64 checks (0x50 over
    /// the .SAV/.TRK, 0x58 over the metadata), so nothing the game would reject goes on the server. Its creator gets an
    /// account named after them (no sign-in attached; it becomes theirs if they ever sign in with that name). Ids below
    /// 10000 are local creations and are skipped, as are ids already here.
    ///
    /// Nothing here talks to another server and nothing a client sends is stored: the import reads a folder on this
    /// machine and is answered only on the server itself. The catalogue is public and read-only.</summary>
    public static class MnrPcArchive
    {
        public const int FirstServerId = 10000;
        static readonly object Lock = new();

        // ---- the .CMD (CreationMetaDataV7, big-endian; offsets are from the start of the file) ----
        static uint U32(byte[] c, int o) => (uint)(c[o] << 24 | c[o + 1] << 16 | c[o + 2] << 8 | c[o + 3]);
        static int? Rel(byte[] c, int o) { var v = U32(c, o); return v == 0 ? null : o + (int)v; }
        static byte[] CString(byte[] c, int? at)
        {
            if (at == null || at.Value >= c.Length) return Array.Empty<byte>();
            int e = Array.IndexOf(c, (byte)0, at.Value);
            return c.AsSpan(at.Value, (e < 0 ? c.Length : e) - at.Value).ToArray();
        }
        static readonly Encoding StrictUtf8 = new UTF8Encoding(false, true);
        static string Str(byte[] c, int i)   // the game writes UTF-8; a few old files have single Latin-1 bytes
        {
            var b = CString(c, Rel(c, 0x98 + 4 * i));
            try { return StrictUtf8.GetString(b); } catch (DecoderFallbackException) { return Encoding.Latin1.GetString(b); }
        }

        static readonly ulong[] Table = MakeTable();
        static ulong[] MakeTable()
        {
            var t = new ulong[256];
            for (ulong i = 0; i < 256; i++) { ulong c = i; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? (c >> 1) ^ 0x95AC9329AC4BC9B5UL : c >> 1; t[i] = c; }
            return t;
        }
        static ulong Crc64(ReadOnlySpan<byte> d, ulong crc = ulong.MaxValue)
        {
            foreach (var b in d) crc = Table[(crc ^ b) & 0xFF] ^ (crc >> 8);
            return crc;
        }
        /// <summary>The game's metadata check at 0x58: CRC-64 chained over 0x50..0x8F (0x58..0x5F zeroed), the two
        /// lists and the seven strings.</summary>
        static ulong CmdCheck(byte[] c)
        {
            var blk = c.AsSpan(0x50, 0x40).ToArray(); Array.Clear(blk, 8, 8);
            var crc = Crc64(blk);
            foreach (var (ptr, cnt) in new[] { (0x90, 0x7C), (0x94, 0x80) })
            {
                var p = Rel(c, ptr); int n = (int)U32(c, cnt);
                if (p != null && n > 0) crc = Crc64(c.AsSpan(p.Value, 4 * n), crc);
            }
            for (int ptr = 0x98; ptr < 0xB4; ptr += 4) crc = Crc64(CString(c, Rel(c, ptr)), crc);
            return crc;
        }
        static bool Valid(byte[] cmd, byte[] data) =>
            cmd.Length >= 0xB8 && U32(cmd, 0) == 0xBFDB1ACDu
            && Crc64(data) == ((ulong)U32(cmd, 0x50) << 32 | U32(cmd, 0x54))
            && CmdCheck(cmd) == ((ulong)U32(cmd, 0x58) << 32 | U32(cmd, 0x5C));

        static readonly Dictionary<uint, (PlayerCreationType type, string ext)> Kinds = new()
        {
            [0] = (PlayerCreationType.KART, ".SAV"), [1] = (PlayerCreationType.TRACK, ".TRK"), [2] = (PlayerCreationType.CHARACTER, ".SAV"),
        };

        /// <summary>The server's data.bin: "CTH" 1, the body's and the .CMD's lengths (big-endian), the body, the .CMD.</summary>
        static byte[] DataBin(byte[] body, byte[] cmd)
        {
            var o = new byte[12 + body.Length + cmd.Length];
            o[0] = (byte)'C'; o[1] = (byte)'T'; o[2] = (byte)'H'; o[3] = 1;
            void Put(int at, int v) { o[at] = (byte)(v >> 24); o[at + 1] = (byte)(v >> 16); o[at + 2] = (byte)(v >> 8); o[at + 3] = (byte)v; }
            Put(4, body.Length); Put(8, cmd.Length);
            body.CopyTo(o, 12); cmd.CopyTo(o, 12 + body.Length);
            return o;
        }

        public sealed class Report
        {
            public int Imported { get; set; }
            public int Existing { get; set; }
            public int Local { get; set; }
            public int Invalid { get; set; }
            public int Missing { get; set; }
            public List<string> Problems { get; } = new();
        }

        /// <summary>Imports every creation under dir (any depth). pack names the collection they came from (kept in
        /// mnrpc.packs.json beside the app for the launcher's catalogue); owner, when given, is the account the creations
        /// are credited to instead of the creator named in each .CMD.</summary>
        public static Report Import(Database database, IUGCStorage storage, string dir, string pack, string owner)
        {
            var report = new Report();
            var ids = new List<int>();
            lock (Lock)
            {
                // (MariaDB compares names without regard to case: so does this, or "UFG" would become a second "ufg")
                var accounts = new Dictionary<string, User>(StringComparer.OrdinalIgnoreCase);
                foreach (var u0 in database.Users) accounts.TryAdd(u0.Username, u0);
                var existing = database.PlayerCreations.Select(c => c.PlayerCreationId).ToHashSet();
                // PLGarage numbers a new account "accounts other than ufg + 11" (Session.cs): keep to it, so the ids stay
                // contiguous and a player signing in later gets the next free one
                int nextUser = database.Users.Count(u => u.Username != "ufg") + 11;
                if (database.Users.Any(u => u.UserId >= nextUser)) throw new InvalidOperationException("account ids aren't contiguous; import into a fresh database");
                User Account(string name)
                {
                    name = (name ?? "").Trim();
                    if (name.Length == 0) name = "Community";
                    if (accounts.TryGetValue(name, out var u)) return u;   // "UFG" (the studio's own creations): the server's ufg account
                    u = new User { UserId = nextUser++, Username = name, Quota = 30, CreatedAt = TimeUtils.Now, UpdatedAt = TimeUtils.Now, PolicyAccepted = false };
                    database.Users.Add(u);
                    accounts[name] = u;
                    return u;
                }

                int pending = 0;
                foreach (var cmdPath in Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories)
                             .Where(p => p.EndsWith(".CMD", StringComparison.OrdinalIgnoreCase)).OrderBy(p => p, StringComparer.Ordinal))
                {
                    try
                    {
                        var cmd = File.ReadAllBytes(cmdPath);
                        if (cmd.Length < 0xB8 || U32(cmd, 0) != 0xBFDB1ACDu || !Kinds.TryGetValue(U32(cmd, 0x84), out var kind))
                        { report.Invalid++; Note(report, cmdPath, "not a creation's .CMD"); continue; }
                        int id = (int)U32(cmd, 0x60);
                        if (id < FirstServerId) { report.Local++; continue; }
                        if (existing.Contains(id)) { report.Existing++; ids.Add(id); continue; }
                        var stem = cmdPath[..^4];
                        var body = FindFile(stem, kind.ext);
                        if (body == null) { report.Missing++; Note(report, cmdPath, "no " + kind.ext); continue; }
                        var data = File.ReadAllBytes(body);
                        if (!Valid(cmd, data)) { report.Invalid++; Note(report, cmdPath, "checksums don't match"); continue; }
                        // the preview: the big picture, or the small one when the big one is empty (some are 0 bytes)
                        var picture = new[] { FindFile(stem, ".PNG"), FindFile(stem, "_SMALL.PNG") }.FirstOrDefault(p => p != null && new FileInfo(p).Length > 0);

                        // the files first: a creation is listed only once its data is stored
                        using (var bin = new MemoryStream(DataBin(data, cmd)))
                        {
                            if (picture != null) { using var png = File.OpenRead(picture); storage.SavePlayerCreation(id, bin, png); }
                            else storage.SavePlayerCreation(id, bin);
                        }

                        var creator = Account(string.IsNullOrEmpty(owner) ? Str(cmd, 2) : owner);
                        var original = string.IsNullOrEmpty(owner) ? Account(Str(cmd, 5).Length > 0 ? Str(cmd, 5) : Str(cmd, 2)) : creator;
                        int parent = (int)U32(cmd, 0x68);
                        var now = TimeUtils.Now;
                        database.PlayerCreations.Add(new PlayerCreationData
                        {
                            PlayerCreationId = id, Name = Str(cmd, 0), Description = Str(cmd, 1), Type = kind.type, Platform = Platform.PS3, IsMNR = true,
                            Tags = "", AutoTags = "", UserTags = "", DLCKeys = "", RequiresDLC = U32(cmd, 0x7C) > 0, IsRemixable = true,
                            NumLaps = kind.type == PlayerCreationType.TRACK ? 3 : 0, NumRacers = kind.type == PlayerCreationType.TRACK ? 12 : 0,
                            MaxHumans = kind.type == PlayerCreationType.TRACK ? 12 : 0, WeaponSet = "", AssociatedItemIds = "", AssociatedUsernames = "",
                            AssociatedCoordinates = "", CreatedAt = now, FirstPublished = now, LastPublished = now, UpdatedAt = now,
                            Version = Math.Max(1, (int)U32(cmd, 0x78)), TrackId = id, PlayerId = creator.UserId, OriginalPlayerId = original.UserId,
                            ParentCreationId = parent >= FirstServerId ? parent : 0, ParentPlayerId = creator.UserId, HasPreview = picture != null,
                        });
                        existing.Add(id); ids.Add(id); report.Imported++;
                        if (++pending >= 200) { database.SaveChanges(); pending = 0; }
                    }
                    catch (Exception e) { report.Invalid++; Note(report, cmdPath, e.Message); }
                }
                database.SaveChanges();
                // a parent that isn't here is no parent (the menus would point at nothing)
                var all = database.PlayerCreations.Select(c => c.PlayerCreationId).ToHashSet();
                foreach (var c in database.PlayerCreations.Where(c => c.ParentCreationId != 0).ToList())
                    if (!all.Contains(c.ParentCreationId)) c.ParentCreationId = 0;
                database.SaveChanges();
                if (!string.IsNullOrWhiteSpace(pack)) SavePack(pack.Trim(), ids);
            }
            Serilog.Log.Information($"[mnrpc] archive {dir}: {report.Imported} imported, {report.Existing} already here, {report.Local} local, {report.Invalid} invalid, {report.Missing} incomplete");
            return report;
        }

        static string FindFile(string stem, string ext)
        {
            var dir = Path.GetDirectoryName(stem)!; var name = Path.GetFileName(stem) + ext;
            return Directory.EnumerateFiles(dir).FirstOrDefault(f => string.Equals(Path.GetFileName(f), name, StringComparison.OrdinalIgnoreCase));
        }
        static void Note(Report r, string path, string what) { if (r.Problems.Count < 50) r.Problems.Add($"{Path.GetFileName(path)}: {what}"); }

        // ---- packs: which collection each creation came from (the launcher offers them as a whole) ----
        static string PacksFile => Path.Combine(AppContext.BaseDirectory, "mnrpc.packs.json");
        public static Dictionary<string, List<int>> Packs()
        {
            try { return File.Exists(PacksFile) ? JsonSerializer.Deserialize<Dictionary<string, List<int>>>(File.ReadAllText(PacksFile)) ?? new() : new(); }
            catch (Exception) { return new(); }
        }
        static void SavePack(string pack, List<int> ids)
        {
            var all = Packs();
            all[pack] = ids.Distinct().OrderBy(i => i).ToList();
            File.WriteAllText(PacksFile, JsonSerializer.Serialize(all));
        }
    }

    /// <summary>Track Shuffle pools and their order. The order is kept per user and pool in mnrpc.shuffle.json beside
    /// the app ("&lt;user&gt;|&lt;pool&gt;[|creator]" -&gt; the tracks still to come), so a track comes back only once every other
    /// track of the pool has been dealt; tracks gone from the pool since (deleted, banned, unhearted) are skipped.</summary>
    public static class MnrPcShuffle
    {
        public const int PoolAll = 1, PoolHeartedTracks = 2, PoolHeartedCreators = 3, PoolCreator = 4;
        static readonly object Lock = new();
        static string StateFile => Path.Combine(AppContext.BaseDirectory, "mnrpc.shuffle.json");

        // The favorites players set in the game stay in its save. For Hearted Tracks the game sends their ids under a random
        // number of its own (made anew each time it starts), and asks for tracks with that number. Kept in memory only.
        const int MaxLists = 2000, MaxFavorites = 256;
        static readonly Dictionary<int, (DateTime At, HashSet<int> Ids)> Lists = new();

        public static int SetFavorites(int list, string ids)
        {
            var set = (ids ?? "").Split(',', StringSplitOptions.RemoveEmptyEntries).Take(MaxFavorites)
                .Select(s => int.TryParse(s, out int i) ? i : 0).Where(i => i > 0).ToHashSet();
            lock (Lists)
            {
                foreach (var old in Lists.Where(l => l.Value.At < DateTime.UtcNow.AddDays(-1)).Select(l => l.Key).ToList()) Lists.Remove(old);
                if (Lists.Count >= MaxLists && !Lists.ContainsKey(list)) Lists.Remove(Lists.MinBy(l => l.Value.At).Key);
                Lists[list] = (DateTime.UtcNow, set);
            }
            return set.Count;
        }

        static List<int> Favorites(int list)
        {
            lock (Lists) return list != 0 && Lists.TryGetValue(list, out var l) ? l.Ids.ToList() : new List<int>();
        }

        public static List<int> PoolIds(Database db, string user, int pool, int track, out string key, bool noDlc = false, int list = 0)
        {
            key = $"{user.ToLowerInvariant()}|{pool}";
            var tracks = db.PlayerCreations.Where(c => c.IsMNR && c.Platform == Platform.PS3 && c.Type == PlayerCreationType.TRACK
                && c.ModerationStatus != ModerationStatus.BANNED && c.ModerationStatus != ModerationStatus.ILLEGAL);
            if (noDlc) tracks = tracks.Where(c => !c.RequiresDLC);
            int uid = db.Users.Where(u => u.Username == user).Select(u => u.UserId).FirstOrDefault();
            switch (pool)
            {
                case PoolAll: break;
                case PoolHeartedTracks:
                    var hearted = db.HeartedPlayerCreations.Where(h => h.UserId == uid).Select(h => h.HeartedPlayerCreationId);
                    var favorites = Favorites(list);
                    if (uid == 0 && favorites.Count == 0) return new List<int>();
                    tracks = tracks.Where(c => hearted.Contains(c.PlayerCreationId) || favorites.Contains(c.PlayerCreationId));
                    break;
                case PoolHeartedCreators:
                    var creators = db.HeartedProfiles.Where(h => h.UserId == uid && h.IsMNR).Select(h => h.HeartedUserId);
                    tracks = tracks.Where(c => creators.Contains(c.PlayerId));
                    break;
                case PoolCreator:
                    int by = db.PlayerCreations.Where(c => c.PlayerCreationId == track).Select(c => c.PlayerId).FirstOrDefault();
                    key += $"|{by}";
                    tracks = tracks.Where(c => c.PlayerId == by && by != 0);
                    break;
                default: return new List<int>();
            }
            if (uid == 0 && pool == PoolHeartedCreators) return new List<int>();
            return tracks.Select(c => c.PlayerCreationId).ToList().Where(i => !MnrPcRoadTrip.Needs(i)).ToList();   // (a shuffle deals to everyone in the room)
        }

        public static List<(int Id, string Name)> Next(Database db, string user, int pool, int track, int count, bool noDlc = false, int list = 0)
        {
            var ids = PoolIds(db, user, pool, track, out string key, noDlc, list);
            if (ids.Count == 0) return new();
            var inPool = new HashSet<int>(ids);
            var picked = new List<int>();
            lock (Lock)
            {
                Dictionary<string, List<int>> st;
                try { st = File.Exists(StateFile) ? JsonSerializer.Deserialize<Dictionary<string, List<int>>>(File.ReadAllText(StateFile)) ?? new() : new(); }
                catch (Exception) { st = new(); }
                var queue = st.GetValueOrDefault(key) ?? new List<int>();
                queue.RemoveAll(i => !inPool.Contains(i));
                while (picked.Count < Math.Min(count, ids.Count))
                {
                    if (queue.Count == 0)
                    {   // a new round: every track of the pool once, in a new order (not starting with the last one dealt)
                        queue = ids.OrderBy(_ => Random.Shared.Next()).ToList();
                        if (queue.Count > 1 && picked.Count > 0 && queue[0] == picked[^1]) (queue[0], queue[^1]) = (queue[^1], queue[0]);
                    }
                    int next = queue[0]; queue.RemoveAt(0);
                    if (!picked.Contains(next)) picked.Add(next);
                }
                st[key] = queue;
                File.WriteAllText(StateFile, JsonSerializer.Serialize(st));
            }
            var names = db.PlayerCreations.Where(c => picked.Contains(c.PlayerCreationId)).Select(c => new { c.PlayerCreationId, c.Name })
                .ToDictionary(c => c.PlayerCreationId, c => c.Name ?? "");
            return picked.Select(i => (i, names.GetValueOrDefault(i, ""))).ToList();
        }
    }

    public class MnrPcController(Database database, IUGCStorage storage) : Controller
    {
        /// <summary>What this server adds to stock PLGarage (the launcher reads it).</summary>
        [HttpGet]
        [Route("mnrpc/caps")]
        public IActionResult Caps() => Content("mnrpc catalog 1 extreme 1 roadtrip 2", "text/plain");

        static readonly System.Collections.Concurrent.ConcurrentDictionary<string, DateTime> Known = new(StringComparer.OrdinalIgnoreCase);

        /// <summary>A PC game at the ModSpot says what it knows: GET /mnrpc/hello?user=&lt;name&gt;&amp;can=extreme,roadtrip,roadtrip2 (online
        /// rooms in the fourth speed class; rooms with Road Trip's weapons, for players who have added their Road Trip files). Bombd asks for it (mnrpc/can) before it lets a player into such a room. Kept for a day, in memory.
        /// roadtrip counts together with roadtrip2 only: older games fly those weapons differently, the two would not see the same race.</summary>
        [HttpGet]
        [Route("mnrpc/hello")]
        public IActionResult Hello(string user, string can)
        {
            if (string.IsNullOrEmpty(user) || user.Length > 32) return BadRequest("no user");
            var now = DateTime.UtcNow;
            if (Known.Count > 5000) foreach (var old in Known.Where(k => k.Value < now)) Known.TryRemove(old.Key, out _);
            var says = (can ?? "").Split(','); bool outdated = says.Contains("roadtrip") && !says.Contains("roadtrip2"); if (outdated) says = says.Where(w => w != "roadtrip").ToArray();
            foreach (var what in new[] { "extreme", "roadtrip" })
                if (!says.Contains(what)) Known.TryRemove(what + " " + user, out _);
                else if (Known.Count <= 20000) Known[what + " " + user] = now.AddDays(1);
            return Content("extreme-rooms 1 roadtrip-rooms " + (outdated ? "0" : "1"), "text/plain");
        }

        [HttpGet]
        [Route("mnrpc/can")]
        public IActionResult Can(string user, string what) =>
            !FromHere(HttpContext) ? NotFound() : Content(Known.TryGetValue(what + " " + user, out var until) && until > DateTime.UtcNow ? "1" : "0", "text/plain");

        /// <summary>For Bombd: does this track need the players' own Road Trip files? GET /mnrpc/needs?track=&lt;id&gt; ("1" or "0", on the server itself only).</summary>
        [HttpGet]
        [Route("mnrpc/needs")]
        public IActionResult Needs(int track) => !FromHere(HttpContext) ? NotFound() : Content(MnrPcRoadTrip.Needs(track) ? "1" : "0", "text/plain");

        static bool FromHere(HttpContext ctx) => IPAddress.IsLoopback(ctx.Connection.RemoteIpAddress ?? IPAddress.None);

        /// <summary>Imports the community archive (or any folder of downloaded creations) from a folder on this
        /// machine: POST /mnrpc/archive/import?dir=/path&amp;pack=Name[&amp;owner=Username]. Answered on the server itself only.</summary>
        [HttpPost]
        [Route("mnrpc/archive/import")]
        public IActionResult ArchiveImport(string dir, string pack, string owner)
        {
            if (!FromHere(HttpContext)) return NotFound();
            if (string.IsNullOrEmpty(dir) || !Directory.Exists(dir)) return BadRequest("no such folder");
            return Json(MnrPcArchive.Import(database, storage, dir, pack, owner));
        }

        /// <summary>The catalogue for the launcher: GET /mnrpc/catalog?query=&amp;type=KART|TRACK|CHARACTER&amp;sort=newest|
        /// oldest|name|downloads&amp;pack=&amp;page=1&amp;per_page=24. Public and read-only: names, creators, descriptions and
        /// counts of the creations this server shares (pictures at /player_creations/&lt;id&gt;/preview_image.png).</summary>
        [HttpGet]
        [Route("mnrpc/catalog")]
        public IActionResult Catalog(string query, string type, string sort, string pack, int page = 1, int per_page = 24)
        {
            page = Math.Max(1, page); per_page = Math.Clamp(per_page, 1, 100);
            var q = database.PlayerCreations.Where(c => c.IsMNR && c.Platform == Platform.PS3
                && (c.Type == PlayerCreationType.KART || c.Type == PlayerCreationType.TRACK || c.Type == PlayerCreationType.CHARACTER)
                && c.ModerationStatus != ModerationStatus.BANNED && c.ModerationStatus != ModerationStatus.ILLEGAL);
            if (Enum.TryParse<PlayerCreationType>(type ?? "", true, out var t) && t is PlayerCreationType.KART or PlayerCreationType.TRACK or PlayerCreationType.CHARACTER)
                q = q.Where(c => c.Type == t);
            if (!string.IsNullOrWhiteSpace(pack))
            {
                var ids = MnrPcArchive.Packs().GetValueOrDefault(pack.Trim()) ?? new List<int>();
                q = q.Where(c => ids.Contains(c.PlayerCreationId));
            }
            if (!string.IsNullOrWhiteSpace(query))
            {
                var s = query.Trim();
                q = q.Where(c => c.Name.Contains(s) || c.Description.Contains(s) || c.Author.Username.Contains(s));
            }
            q = (sort ?? "").ToLowerInvariant() switch
            {
                "oldest" => q.OrderBy(c => c.PlayerCreationId),
                "name" => q.OrderBy(c => c.Name),
                "downloads" => q.OrderByDescending(c => c.Downloads.Count).ThenByDescending(c => c.PlayerCreationId),
                _ => q.OrderByDescending(c => c.CreatedAt).ThenByDescending(c => c.PlayerCreationId),
            };
            int total = q.Count();
            var rows = q.Skip((page - 1) * per_page).Take(per_page).Select(c => new
            {
                id = c.PlayerCreationId, name = c.Name, description = c.Description, type = c.Type.ToString(), creator = c.Author.Username,
                downloads = c.Downloads.Count, created = c.CreatedAt, has_preview = c.HasPreview, requires_dlc = c.RequiresDLC,
            }).ToList().Select(c => new { c.id, c.name, c.description, c.type, c.creator, c.downloads, c.created, c.has_preview, c.requires_dlc, needs_road_trip = MnrPcRoadTrip.Needs(c.id) });
            return Json(new { total, page, per_page, creations = rows });
        }

        /// <summary>The collections the archive came in, with how many creations each has: GET /mnrpc/packs.</summary>
        /// <summary>Today's Coming Attractions booth track (MnrPcHotLapPick), for Bombd and the website:
        /// {"id", "name", "creator", "kind", "line"} (line: what the PC game shows on the booth's screen); an empty object
        /// when there is none.</summary>
        [HttpGet]
        [Route("mnrpc/booth")]
        public IActionResult Booth()
        {
            var st = MnrPcHotLapPick.Read();
            var c = st == null || st.Booth == 0 ? null : database.PlayerCreations.Where(p => p.PlayerCreationId == st.Booth)
                .Select(p => new { p.PlayerCreationId, p.Name, By = p.Author.Username }).FirstOrDefault();
            if (c == null) return Json(new { });
            string by = c.By ?? "";
            // The line the game shows on the booth's screen (in place of the advert's text, which holds about 80 characters)
            // With a best lap: "Battlefield, by statickey_660. Best lap: 1:27.07 by QuackMeansQuack" (the screen's title
            // already says Community Hot Laps)
            string track = c.Name + (by.Length > 0 ? $", by {by}" : "");
            var best = MnrPcHotLapBoard.BoothBest(database, c.PlayerCreationId);
            string line;
            if (best != null)
            {
                string lap = $"Best lap: {MnrPcHotLapBoard.LapTime(best.Value.time)}" + (best.Value.who.Length > 0 ? $" by {best.Value.who}" : "");
                line = $"{track}. {lap}";
                if (line.Length > 80) line = $"{c.Name}. {lap}";
            }
            else
            {
                line = $"Community Hot Lap of the day: {track}.";
                if (line.Length > 80) line = $"Community Hot Lap: {track}";
            }
            if (line.Length > 80) line = line[..80];
            return Json(new { id = c.PlayerCreationId, name = c.Name, creator = by, kind = st!.BoothKind, line,
                              best = best == null ? null : MnrPcHotLapBoard.LapTime(best.Value.time), best_by = best?.who });
        }

        /// <summary>Track Shuffle, for Bombd (answered on the server itself only): GET /mnrpc/shuffle?user=&lt;name&gt;&amp;pool=
        /// 1..4&amp;track=&lt;id&gt;&amp;count=10. The next tracks of the user's pool, in a random order that doesn't repeat a
        /// track until the pool has run out (per user and pool, MnrPcShuffle). Pools: 1 every community track, 2 the
        /// tracks the user has hearted (and the favorites in <paramref name="list"/>), 3 tracks by the players the user has hearted, 4 tracks by the creator of
        /// <paramref name="track"/> (the track the host picked). An empty list when the pool has no tracks.</summary>
        [HttpGet]
        [Route("mnrpc/shuffle")]
        public IActionResult Shuffle(string user, int pool, int track = 0, int count = 10, int list = 0)
        {
            if (!FromHere(HttpContext)) return NotFound();
            count = Math.Clamp(count, 1, 10);
            return Json(MnrPcShuffle.Next(database, user ?? "", pool, track, count, list: list).Select(t => new { id = t.Id, name = t.Name }));
        }

        /// <summary>Track Shuffle offline, for the PC game: GET /mnrpc/shuffle/next?user=&lt;name&gt;&amp;pool=1..4&amp;track=&lt;id&gt;:
        /// the next track of the user's pool ({"id", "name"}; an empty object when the pool has none), from the same
        /// order as the online rooms. Tracks that need DLC are included: the game's own download refuses one the player
        /// doesn't own (DRM), and the game then asks for the next. ?dlc=0 leaves them out.</summary>
        [HttpGet]
        [Route("mnrpc/shuffle/next")]
        public IActionResult ShuffleNext(string user, int pool, int track = 0, int dlc = 1, int list = 0)
        {
            var t = MnrPcShuffle.Next(database, user ?? "", pool, track, 1, noDlc: dlc == 0, list: list);
            return t.Count == 0 ? Json(new { }) : Json(new { id = t[0].Id, name = t[0].Name });
        }

        /// <summary>Track Shuffle's Hearted Tracks: the favorites set in the game, sent by the PC game before a shuffled race:
        /// GET /mnrpc/shuffle/favorites?list=&lt;the game's random number&gt;&amp;ids=1,2,3 (at most 256).</summary>
        [HttpGet]
        [Route("mnrpc/shuffle/favorites")]
        public IActionResult ShuffleFavorites(int list, string ids)
        {
            if (list <= 0) return BadRequest("no list");
            return Json(new { favorites = MnrPcShuffle.SetFavorites(list, ids) });
        }

        [HttpGet]
        [Route("mnrpc/packs")]
        public IActionResult Packs() => Json(MnrPcArchive.Packs().Select(p => new { name = p.Key, count = p.Value.Count }).OrderBy(p => p.name));

        /// <summary>The creation keyword tags and the chat filter, which stock PLGarage doesn't answer (the game then logs
        /// "failed to download profanity filter" and its tag lists stay empty). Taken from the game's own copies on the
        /// disc (DATA\CREATIONKEYWORDTAGS.XML, DATA\PROFANITYFILTER.XML), kept in GameResources by patch_plgarage.py.</summary>
        [HttpGet]
        [Route("tags.xml")]
        public IActionResult Tags()
        {
            var tags = Resource("mnrpc.tags.xml");
            return tags == null ? NotFound() : Result(tags);
        }

        [HttpGet]
        [Route("profanity_filters.xml")]
        public IActionResult ProfanityFilters()
        {
            var disc = Resource("mnrpc.profanity.xml");
            if (disc == null) return NotFound();
            return Result(new XElement("profanity_filters", disc.Elements("text_filter").Select(f =>
                new XElement("profanity_filter", new XAttribute("pattern", (string)f.Attribute("pattern") ?? ""), new XAttribute("replace", (string)f.Attribute("replace") ?? "")))));
        }

        static XElement Resource(string name)
        {
            var path = Path.Combine(AppContext.BaseDirectory, "GameResources", name);
            try { return System.IO.File.Exists(path) ? XDocument.Load(path).Root : null; } catch (Exception) { return null; }
        }

        ContentResult Result(XElement response)
        {
            var x = new XElement("result",
                new XElement("status", new XElement("id", 0), new XElement("message", "Successful completion")),
                new XElement("response", response));
            return Content("<?xml version=\"1.0\" encoding=\"UTF-8\"?>" + x.ToString(SaveOptions.DisableFormatting), "application/xml;charset=utf-8");
        }

        /// <summary>A page for the server's owner (this PC and the home network only): players online, creations, accounts.</summary>
        [HttpGet]
        [Route("mnrpc/status")]
        public IActionResult Status()
        {
            var ip = HttpContext.Connection.RemoteIpAddress ?? IPAddress.None;
            if (ip.IsIPv4MappedToIPv6) ip = ip.MapToIPv4();
            var b = ip.GetAddressBytes();
            bool local = IPAddress.IsLoopback(ip) || (b.Length == 4 && (b[0] == 10 || (b[0] == 172 && b[1] >= 16 && b[1] < 32) || (b[0] == 192 && b[1] == 168)));
            if (!local) return NotFound();

            string H(object o) => WebUtility.HtmlEncode(o?.ToString() ?? "");
            var cutoff = TimeUtils.Now.AddMinutes(-5);
            var online = database.Sessions.Where(s => s.LastPing > cutoff).Select(s => s.User.Username).Distinct().ToList();
            var counts = database.PlayerCreations.GroupBy(c => c.Type).Select(g => new { g.Key, n = g.Count() }).ToList();
            var s = new StringBuilder();
            s.Append("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'><title>MNR server</title>");
            s.Append("<style>body{font:15px system-ui,sans-serif;margin:16px;max-width:760px;background:#fff;color:#111}@media(prefers-color-scheme:dark){body{background:#151515;color:#eee}}h2{margin-top:24px}li{margin:2px 0}</style>");
            s.Append($"<h1>MNR server</h1><p>{H(DateTime.Now.ToString("yyyy-MM-dd HH:mm", CultureInfo.InvariantCulture))}</p>");
            s.Append($"<h2>Online now ({online.Count})</h2><ul>{string.Concat(online.Select(n => $"<li>{H(n)}</li>"))}</ul>");
            s.Append($"<h2>Creations</h2><ul>{string.Concat(counts.Select(c => $"<li>{H(c.Key)}: {c.n}</li>"))}</ul>");
            s.Append($"<h2>Packs</h2><ul>{string.Concat(MnrPcArchive.Packs().Select(p => $"<li>{H(p.Key)}: {p.Value.Count}</li>"))}</ul>");
            s.Append($"<h2>Accounts</h2><p>{database.Users.Count()}</p>");
            return Content(s.ToString(), "text/html; charset=utf-8");
        }
    }
}
