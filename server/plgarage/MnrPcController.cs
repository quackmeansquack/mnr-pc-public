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
using GameServer.Models.PlayerData;
using GameServer.Models.PlayerData.PlayerCreations;
using GameServer.Utils;
using Microsoft.AspNetCore.Http;
using Microsoft.AspNetCore.Mvc;

namespace GameServer.Controllers.MnrPc
{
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
        static string Str(byte[] c, int i) => Encoding.Latin1.GetString(CString(c, Rel(c, 0x98 + 4 * i)));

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

    public class MnrPcController(Database database, IUGCStorage storage) : Controller
    {
        /// <summary>What this server adds to stock PLGarage (the launcher reads it).</summary>
        [HttpGet]
        [Route("mnrpc/caps")]
        public IActionResult Caps() => Content("mnrpc catalog 1", "text/plain");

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
            }).ToList();
            return Json(new { total, page, per_page, creations = rows });
        }

        /// <summary>The collections the archive came in, with how many creations each has: GET /mnrpc/packs.</summary>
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
