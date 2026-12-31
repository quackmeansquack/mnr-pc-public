using System.Buffers.Binary;
using System.Globalization;
using System.Numerics;
using System.Text;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>The second half of <see cref="Add"/>: Road Trip's own race tracks, listed with the PS3 game's, and the landmarks only it
/// has, as props for the game and the track editor. Both games keep them in the same records, so they are added to copies of the PS3's packs.</summary>
public static partial class RoadTrip
{
    /// <summary>The numbers of Road Trip's 30 tracks: none of the PS3's own has one of them.</summary>
    public const uint FirstTrack = 0x200, LastTrack = 0x21D;
    /// <summary>Whether a track is one of Road Trip's own.</summary>
    public static bool IsTrack(uint id) => id is >= FirstTrack and <= LastTrack;
    /// <summary>The PS3's paid packs (its themes 5 to 7, its prop packs 20 to 35) by the names of their locks.</summary>
    static readonly Dictionary<int, string> PackLocks = new() { [5] = "5", [6] = "06_PACK", [7] = "7", [20] = "STUNT_PACK", [21] = "CARNIVAL_PACK", [22] = "CONSTRUCTION_PACK", [23] = "PREHISTORIC_PACK", [24] = "MOONCOLONY_PACK", [25] = "CHRISTMAS_PACK", [26] = "WATERWORLD_PACK", [27] = "JUNKYARD_PACK", [28] = "GLADIATOR_PACK", [29] = "HAUNTED_PACK", [32] = "WESTERN_PACK", [33] = "PIRATE_PACK", [34] = "ALIEN_PACK", [35] = "MEDIEVAL_PACK" };
    /// <summary>What each of Road Trip's tracks uses of them, the theme first. A player who doesn't have a pack finds the track locked, as the PS3's own paid tracks.</summary>
    static readonly int[][] TrackPacks = [[5, 23], [6, 25], [5], [7], [28], [], [5], [5, 23], [], [34], [5, 20], [23, 32, 35], [7, 22, 27], [33, 35], [24, 32, 34], [6, 25], [28], [32], [6, 20, 21, 25], [5, 20], [5, 7, 20], [20, 21, 29], [33, 35], [7, 5, 6, 21, 34], [23, 24, 32, 34], [6, 23, 34], [6, 26, 33], [7, 22, 27], [24, 34], [5, 22]];
    static string LockName(int pack) => "DRM_PKG_TS_THEME_" + PackLocks[pack];
    /// <summary>The locks of a Road Trip track, as the game's numbers.</summary>
    public static uint[] Locks(uint id) => IsTrack(id) ? [.. TrackPacks[id - FirstTrack].Select(p => NameId(LockName(p)))] : [];
    public static string TrackName(uint id) => $"Tour{(id - FirstTrack) / 5 + 1}Race{(id - FirstTrack) % 5 + 1}";

    /// <summary>The changed copies of the game's DATA files, and Road Trip's tracks among them.</summary>
    public static string DataDir => Path.Combine(Folder, "files", "DATA");
    public static string TracksDir => Path.Combine(DataDir, "ROM", "TRACK");
    /// <summary>A file Road Trip's landmarks and tracks changed or added, for the track editor; null when there is none.</summary>
    public static string? WorldFile(string rel) => Ready && PathCase.Resolve(Path.Combine([DataDir, .. rel.Split('/')])) is var f && File.Exists(f) ? f : null;

    // CRC-32, most significant bit first, not inverted: the games' number for a name. It can go on from the number of the name's beginning.
    static readonly uint[] CrcOf = Enumerable.Range(0, 256).Select(i => { uint c = (uint)i << 24; for (int k = 0; k < 8; k++) c = (c & 0x80000000) != 0 ? c << 1 ^ 0x04C11DB7 : c << 1; return c; }).ToArray();
    internal static uint NameId(string s, uint from = uint.MaxValue) { foreach (var ch in s) from = from << 8 ^ CrcOf[from >> 24 ^ (byte)ch]; return from; }

    sealed partial class Converter
    {
        const string World = "WORLD/TRACKSTUDIO/GLOBAL/";
        const uint Node = 0x5b9bf81e, SceneObject = 0x9b17fede, Shape = 0x6dfc7c08, Tags = 0xc41460b, Head_ = 0xcdbfa090, Pixels = 0x5e73cdd7, IsPicture = 0x8b43fabf;
        static readonly uint KModel = NameId("MODEL"), KCategory = NameId("CATEGORY"), KBrush = NameId("BRUSH");

        public void RunWorld()
        {
            var props = Props(); var (materials, shapes) = Models(props); WorldPictures(materials);
            var all = props.SelectMany(p => p.Models).ToHashSet(); WorldShapes(shapes);
            Save(World + "CHUNKS.BIN", Records(Ps3(World + "CHUNKS.BIN"), false).Select(r => Record(r.Type, r.Type == Tags ? AddTags(r.D, TagsOf("chunks.bin"), all) : r.D)));
            RaceTracks();
        }
        byte[] Wd(string file) => wad.Read("/world/trackstudio/global/" + file);
        byte[] TagsOf(string file) => Records(Wd(file), true).First(r => r.Type == Tags).D;

        // ---- the list of parts

        sealed record Part(string Name, List<(uint Key, uint Type, object Value)> Set)
        {
            public object? this[uint key] => Set.Where(x => x.Key == key).Select(x => x.Value).FirstOrDefault();
            public string Model => this[KModel] as string ?? "";
        }
        /// <summary>A prop of Road Trip's own: its part, and the numbers of the models in its scene.</summary>
        sealed record Prop(Part Part, HashSet<uint> Models);

        static (List<Part> parts, int end) Parts(byte[] d, bool le)
        {
            uint U(int at) => le ? Le(d, at) : Be(d, at); int o = 0x44; var l = new List<Part>();
            string S() { int e = Array.IndexOf(d, (byte)0, o); if (e < 0) throw new InvalidDataException("the list of parts is cut"); var s = Encoding.Latin1.GetString(d, o, e - o); o = e + 4 & ~3; return s; }
            for (uint n = U(0x40); n > 0; n--)
            {
                uint m = U(o); o += 4; if (m > 200) throw new InvalidDataException("the list of parts is damaged"); var p = new Part(S(), []);
                for (; m > 0; m--)
                {
                    uint key = U(o), type = U(o + 4); o += 8; if (type == 7) { p.Set.Add((key, type, S())); continue; }
                    int words = type switch { 0 or 1 or 2 => 1, 3 => 2, 4 => 3, 5 => 4, _ => throw new InvalidDataException("a part's setting of kind " + type) };
                    p.Set.Add((key, type, Enumerable.Range(0, words).Select(i => U(o + 4 * i)).ToArray())); o += 4 * words;
                }
                l.Add(p);
            }
            return (l, o);
        }
        static byte[] Write(Part p)
        {
            var b = new List<byte>(); void U(uint x) { b.AddRange([(byte)(x >> 24), (byte)(x >> 16), (byte)(x >> 8), (byte)x]); } void S(string s) { b.AddRange(Encoding.Latin1.GetBytes(s)); b.Add(0); while (b.Count % 4 != 0) b.Add(0); }
            U((uint)p.Set.Count); S(p.Name); foreach (var (k, t, v) in p.Set) { U(k); U(t); if (v is string s) S(s); else foreach (var x in (uint[])v) U(x); } return b.ToArray();
        }

        /// <summary>Adds the parts the PS3 doesn't have, with their scenes. Returns the ones whose models have to be added too.</summary>
        List<Prop> Props()
        {
            var file = Records(Ps3("GLOBAL-KART/PARTS.BIN"), false); if (file.Count < 2) throw new InvalidDataException("The game's GLOBAL-KART/PARTS.BIN isn't as expected.");
            var (mine, end) = Parts(file[0].D, false); var have = mine.Select(p => p.Name.ToUpperInvariant()).ToHashSet(); var brushes = mine.Select(p => p.Name).ToHashSet();
            var scene = Records(Wd("scenechunks.bin"), true); var objects = scene.Where(r => r.Type == SceneObject).ToLookup(r => r.Name.ToUpperInvariant()); var nodes = scene.Where(r => r.Type == Node).ToLookup(r => r.Id);
            var add = new List<Part>(); var props = new List<Prop>(); var made = new List<byte[]>(); var done = new HashSet<uint>();
            foreach (var p in Parts(Records(wad.Read("/global-kart/parts.bin"), true)[0].D, true).parts)
            {
                if (p.Model.Length == 0 || have.Contains(p.Name.ToUpperInvariant())) continue;
                if (objects[p.Model.ToUpperInvariant()].FirstOrDefault() is not { } o)
                {   // one of a pack's: a building of the PS3's that Road Trip only gave another name. The tracks use the new one.
                    var old = mine.Where(x => p.Name.StartsWith(x.Name + "_", StringComparison.OrdinalIgnoreCase) && x.Model.Length > 0 && p.Model.StartsWith(x.Model + "_", StringComparison.OrdinalIgnoreCase)).MaxBy(x => x.Name.Length);
                    if (old == null) { problems.Add(p.Name + ": no model"); continue; }
                    add.Add(new(p.Name, old.Set.Select(x => x.Key == KCategory ? (x.Key, x.Type, "TECategory_Hidden") : x).ToList())); continue;
                }
                try
                {
                    var refs = Enumerable.Range(0, checked((int)Le(o.D, 0x44))).Select(i => nodes[Le(o.D, 0x58 + 16 * i)].FirstOrDefault() ?? throw new InvalidDataException("a part of its scene is missing")).ToList();
                    var models = new HashSet<uint>(); var list = refs.Select(n => Record(Node, ConvertNode(n.D, models))).ToList();
                    var d = new byte[o.D.Length]; Head(o.D, d); Fours(o.D, d, 0x40, d.Length); o.D.AsSpan(0x48, 4).CopyTo(d.AsSpan(0x48)); d.AsSpan(0x49, 3).Fill(0xac);   // (a yes, and three bytes that were never set)
                    list.Add(Record(SceneObject, d)); made.AddRange(list);
                    var set = p.Set.Select(x => x.Key == KCategory ? (x.Key, x.Type, p.Model.StartsWith("ARC_", StringComparison.OrdinalIgnoreCase) ? "TECategory_Architecture" : "TECategory_Props")
                        : x.Key == KBrush && !brushes.Contains((string)x.Value) ? (x.Key, x.Type, Regex.Replace((string)x.Value, "^Brush_Pinned_(Rectangle\\d)$", "Brush_Pinned_Level_$1")) : x).ToList();
                    var part = new Part(p.Name, set); add.Add(part); props.Add(new(part, models));
                }
                catch (InvalidDataException ex) { problems.Add($"{p.Name}: {ex.Message}"); }
            }
            byte[] a = file[0].D, list0 = [.. a[..end], .. add.SelectMany(Write), .. a[end..]]; Be(list0, 0x40, Be(a, 0x40) + (uint)add.Count);
            Save("GLOBAL-KART/PARTS.BIN", file.Select((r, i) => Record(r.Type, i == 0 ? list0 : i == 1 ? AddSlots(r.D, add.Select(p => NameId(p.Name.ToUpperInvariant())).ToList()) : r.D)));
            Save(World + "SCENECHUNKS.BIN", [Ps3(World + "SCENECHUNKS.BIN"), .. made]);
            return props;
        }

        /// <summary>Which parts the game loads as props is a second list: without a place in it a prop never shows.</summary>
        static byte[] AddSlots(byte[] d, List<uint> ids)
        {
            var b = new List<byte>(d.AsSpan(0, 0x44).ToArray()); int o = 0x44; bool found = false;
            for (uint n = Be(d, 0x40); n > 0; n--)
            {
                int from = o; uint count = Be(d, o + 8); int e = Array.IndexOf(d, (byte)0, o + 12); var name = Encoding.Latin1.GetString(d, o + 12, e - o - 12); int to = checked((e + 4 & ~3) + 4 * (int)count); var part = d[from..to]; o = to;
                bool here = name == "Prop" && count > 0; if (here) { found = true; Be(part, 8, count + (uint)ids.Count); }
                b.AddRange(part); if (here) foreach (var id in ids) b.AddRange([(byte)(id >> 24), (byte)(id >> 16), (byte)(id >> 8), (byte)id]);
            }
            if (!found) throw new InvalidDataException("The game's GLOBAL-KART/PARTS.BIN has no list of props."); b.AddRange(d[o..]); return b.ToArray();
        }

        // ---- scenes and models

        /// <summary>A node of a prop's scene: a list of settings (kind, name, where its value is), then the values. A node that shows a model
        /// names two more far-away versions of it on the PS3.</summary>
        static byte[] ConvertNode(byte[] d, HashSet<uint> models)
        {
            const uint Text = 0x3143ee95, KShown = 0x763368a8, KFar1 = 0x72f2751f, KFar2 = 0x7fb153c6, KFar3 = 0x7b704e71;
            int n = checked((int)Le(d, 0x58)), at = checked((int)(0x54 + Le(d, 0x54))), size = checked((int)Le(d, 0x5c)); if (n > 64 || at < 0x64 + 12 * n || at + size > d.Length) throw new InvalidDataException("a scene is cut");
            var rows = Enumerable.Range(0, n).Select(i => (type: Le(d, 0x64 + 12 * i), key: Le(d, 0x68 + 12 * i), off: Le(d, 0x6c + 12 * i))).ToList();
            var o = new byte[d.Length]; Head(d, o); Fours(d, o, 0x40, o.Length); d.AsSpan(0x60, 4).CopyTo(o.AsSpan(0x60));
            foreach (var r in rows) if (r.type == Text) d.AsSpan(at + (int)r.off, size - (int)r.off).CopyTo(o.AsSpan(at + (int)r.off));
            int k = rows.FindIndex(r => r.key == KShown); if (k < 0) return o;
            uint shown = Le(d, at + (int)rows[k].off), far = Le(d, at + (int)rows.Find(r => r.key == KFar1).off); models.Add(shown); models.Add(far);
            if (rows.Any(r => r.key == KFar2)) return o; if (rows.FindIndex(r => r.key == KFar1) != 3 || rows[3].off != 12) throw new InvalidDataException("a scene of another kind");
            rows = [.. rows[..4], (rows[3].type, KFar2, 16), (rows[3].type, KFar3, 20), .. rows[4..].Select(r => (r.type, r.key, r.off + 8))];
            var values = Enumerable.Range(0, (d.Length - at) / 4).Select(i => Le(d, at + 4 * i)).ToList(); values.InsertRange(4, [NameId("_LOD2", shown), NameId("_LOD3", shown)]);
            int start = 0x64 + 12 * rows.Count; var b = new byte[start + 4 * values.Count]; o.AsSpan(0, 0x64).CopyTo(b); Be(b, 0x54, (uint)(start - 0x54)); Be(b, 0x58, (uint)rows.Count); Be(b, 0x5c, (uint)size + 8);
            for (int i = 0; i < rows.Count; i++) { Be(b, 0x64 + 12 * i, rows[i].type); Be(b, 0x68 + 12 * i, rows[i].key); Be(b, 0x6c + 12 * i, rows[i].off); } for (int i = 0; i < values.Count; i++) Be(b, start + 4 * i, values[i]);
            return b;
        }

        const int Meshes = 0xd0, VitaMesh = 0xa0, Ps3Mesh = 0x90;
        /// <summary>A model: its box, then a record for every mesh (what it is made of, its points), 16 bytes shorter on the PS3.</summary>
        static byte[] ConvertMeshes(byte[] d, out List<uint> materials, out List<uint> buffers)
        {
            int n = checked((int)Le(d, 0x80)); if (n is < 1 or > 4 || d.Length != Meshes + VitaMesh * n || Le(d, 0xc0) != 0x10) throw new InvalidDataException("a model of another kind");
            var o = new byte[Meshes + Ps3Mesh * n]; Head(d, o); Fours(d, o, 0x40, Meshes); materials = []; buffers = [];
            for (int i = 0; i < n; i++)
            {
                int a = Meshes + VitaMesh * i, b = Meshes + Ps3Mesh * i; if (0xc0 + 4 * i + Le(d, 0xc0 + 4 * i) != a) throw new InvalidDataException("a model of another kind"); Be(o, 0xc0 + 4 * i, (uint)(b - 0xc0 - 4 * i));
                for (int k = 0; k < Ps3Mesh; k += 4) Be(o, b + k, Le(d, a + k)); Twos(d, o.AsSpan(b + 0x7c, 4), a + 0x7c);
                materials.Add(Le(d, a + 0xc)); foreach (var k in (int[])[0x2c, 0x3c, 0x4c, 0x5c]) buffers.Add(Le(d, a + k));
            }
            return o;
        }
        static void Twos(byte[] d, Span<byte> o, int a) { o[0] = d[a + 1]; o[1] = d[a]; o[2] = d[a + 3]; o[3] = d[a + 2]; }

        sealed record Row(uint Key, uint Size, uint A, uint At, uint B);
        static List<Row> Index(byte[] f, bool le) { uint U(int o) => le ? Le(f, o) : Be(f, o); int n = checked((int)U(0x54)); if (n > (f.Length - 0x58) / 20) throw new InvalidDataException("a pack's index is cut"); return Enumerable.Range(0, n).Select(i => 0x58 + 20 * i).Select(o => new Row(U(o), U(o + 4), U(o + 8), U(o + 12), U(o + 16))).ToList(); }
        static byte[] Index(byte[] old, IEnumerable<Row> rows)
        {
            var l = rows.OrderBy(r => r.Key).ToList(); var o = new byte[0x58 + 20 * l.Count]; old.AsSpan(0, 0x58).CopyTo(o); Be(o, 0x54, (uint)l.Count); Be(o, 4, (uint)o.Length - 16); Be(o, 8, (uint)o.Length - 16);
            for (int i = 0; i < l.Count; i++) { int at = 0x58 + 20 * i; foreach (var (x, k) in ((uint[])[l[i].Key, l[i].Size, l[i].A, l[i].At, l[i].B]).Select((x, k) => (x, k))) Be(o, at + 4 * k, x); }
            return o;
        }

        /// <summary>Adds the props' models. Returns the materials (as the PS3 has them), and which models' shapes karts can touch.</summary>
        (List<byte[]> materials, HashSet<uint> shapes) Models(List<Prop> props)
        {
            const string File = World + "GLOBALMODELPACKSTREAMING"; var own = Ps3(File + ".BIN"); var index = Ps3(File + ".IDX"); var rows = Index(index, false); var keys = rows.Select(r => r.Key).ToHashSet();
            var v = Records(Wd("globalmodelpackstreaming.bin"), true); var models = v.Where(r => r.Type == Model).ToLookup(r => r.Id); var buffers = v.Where(r => r.Type == Buffer).ToLookup(r => r.Id); var mats = v.Where(r => r.Type == Material).ToLookup(r => r.Id);
            var mine = Records(own, false).Where(r => r.Type == Material).Select(r => r.Id).ToHashSet(); var materials = new List<byte[]>(); var groups = new List<(uint id, byte[] data)>(); var done = new HashSet<uint>();
            foreach (var p in props)
                foreach (var id in p.Models.ToList())
                {
                    if (models[id].FirstOrDefault() is not { } m) { p.Models.Remove(id); continue; }   // (a far version it doesn't have)
                    if (!done.Add(id) || keys.Contains(id)) continue;
                    try
                    {
                        var o = ConvertMeshes(m.D, out var use, out var parts); var list = new List<byte[]>();
                        foreach (var b in parts.Distinct()) list.Add(Record(Buffer, ConvertBuffer((buffers[b].FirstOrDefault() ?? throw new InvalidDataException("its points are missing")).D)));
                        foreach (var u in use.Distinct())
                        {
                            if (mine.Contains(u)) continue; if (mats[u].FirstOrDefault() is not { } x) { problems.Add($"{m.Name}: material {u:x} is missing"); continue; }
                            mine.Add(u); materials.Add(ConvertMaterial(x.D));
                        }
                        list.Add(Record(Model, o)); groups.Add((id, list.SelectMany(b => b).ToArray()));
                    }
                    catch (InvalidDataException ex) { problems.Add($"{m.Name}: {ex.Message}"); }
                }
            // the materials go into the part that is always loaded, at the start; each model is a part of its own
            var first = rows.Find(r => r.At == 0) ?? throw new InvalidDataException("The game's " + File + " isn't as expected."); var add = materials.Select(m => Record(Material, m)).SelectMany(b => b).ToArray(); int cut = (int)first.Size;
            if (add.Length % 16 != 0) throw new InvalidDataException("materials of an odd size");
            var list2 = rows.Select(r => r == first ? r with { Size = r.Size + (uint)add.Length } : r with { At = r.At + (uint)add.Length }).ToList(); var all = new List<byte[]> { own[..cut], add, own[cut..] }; uint at = (uint)(own.Length + add.Length);
            foreach (var (id, data) in groups) { list2.Add(new(id, (uint)data.Length, 0, at, 0)); all.Add(data); at += (uint)data.Length; }
            Save(File + ".BIN", all); Save(File + ".IDX", [Index(index, list2)]); return (materials, props.SelectMany(p => p.Models).ToHashSet());
        }

        // ---- pictures: here each has a description and its pixels as two parts of the pack

        void WorldPictures(List<byte[]> materials)
        {
            const string File = World + "GLOBALTEXTUREPACK.PERM"; var index = Ps3(File + ".IDX"); var pack = Ps3(File + ".BIN"); var rows = Index(index, false); var keys = rows.Select(r => r.Key).ToHashSet();
            var heads = rows.Where(r => Be(pack, (int)r.At) == Head_).ToList(); var have = heads.Select(r => Be(pack, (int)r.At + 0x1c)).ToHashSet(); var pixels = rows.Where(r => Be(pack, (int)r.At) == Pixels).ToLookup(r => Be(pack, (int)r.At + 0x8c));
            var want = new HashSet<uint>(); foreach (var m in materials) for (int o = 0x60; o + 32 <= m.Length; o += 32) if (Be(m, o + 28) == IsPicture) want.Add(Be(m, o + 24)); want.ExceptWith(have);
            var vi = Index(Wd("globaltexturepack.perm.idx"), true); var vb = Wd("globaltexturepack.perm.bin"); var vh = new Dictionary<uint, (uint key, byte[] d)>(); var vp = new List<(uint key, byte[] d)>();
            foreach (var r in vi)
            {
                if (r.At + (long)r.Size > vb.Length) throw new InvalidDataException("a pack of pictures is cut"); var d = Unpacked(vb.AsSpan((int)r.At, (int)r.Size)); if (d.Length < 0x80) continue;
                if (Le(d, 0) == Head_) { var id = Le(d, 0x1c); if (want.Contains(id)) vh.TryAdd(id, (r.Key, d)); } else if (Le(d, 0) == Pixels) vp.Add((r.Key, d));
            }
            var all = new List<byte[]> { pack }; uint at = (uint)pack.Length;
            foreach (var id in want)
            {
                if (!vh.TryGetValue(id, out var h)) continue;   // (one that every part of the game has)
                var name = NameAt(h.d, 0x2c); uint link = Le(h.d, 0x74); var p = vp.Find(x => { for (int o = 0x10; o < 0xc0 && o + 4 <= x.d.Length; o += 4) if (Le(x.d, o) == link) return true; return false; });
                int g = p.d == null ? -1 : p.d.AsSpan().IndexOf("GXT\0"u8); if (g < 0) { problems.Add(name + ": no picture"); continue; } var s = p.d!;
                int dxt = Le(s, g + 0x34) switch { 0x85000000 => 1, 0x87000000 => 3, _ => 0 }, w = Half(s, g + 0x38), t = Half(s, g + 0x3a), start = checked(g + (int)Le(s, g + 0x20)), n = dxt == 1 ? 8 : 16;
                var like = heads.Where(r => pack[r.At + 0x54] == dxt && pack[r.At + 0x55] == 0 && Halves(pack, (int)r.At + 0x5c) == (w, t)).MaxBy(r => pack[r.At + 0x60]);
                if (dxt == 0 || Le(s, g + 0x30) != 0 || like == null || keys.Contains(h.key) || keys.Contains(p.key)) { problems.Add($"{name}: format {Le(s, g + 0x34):x}, {w}x{t}"); continue; }
                var hd = pack.AsSpan((int)like.At, 0x100).ToArray(); var row = pixels[Be(hd, 0x74)].First(); var px = new byte[row.Size]; pack.AsSpan((int)row.At, 0x100).CopyTo(px); int from = start, to = 0x100, a = w, b = t;
                for (int i = 0; i < hd[0x60] && i < Half(s, g + 0x3c); i++) { int bw = Math.Max(1, a + 3 >> 2), bh = Math.Max(1, b + 3 >> 2); InRows(s.AsSpan(from, bw * bh * n), bw, bh, n).CopyTo(px, to); from += bw * bh * n; to += bw * bh * n; a >>= 1; b >>= 1; }
                Be(hd, 0x1c, id); hd.AsSpan(0x2c, 36).Clear(); Encoding.Latin1.GetBytes(name[..Math.Min(name.Length, 35)]).CopyTo(hd, 0x2c); Be(hd, 0x74, link); Be(px, 0x8c, link);
                foreach (var (key, data) in ((uint, byte[])[])[(p.key, px), (h.key, hd)]) { if (at % 128 != 0) { var pad = new byte[128 - at % 128]; all.Add(pad); at += (uint)pad.Length; } rows.Add(new(key, (uint)data.Length, 0, at, 0)); keys.Add(key); all.Add(data); at += (uint)data.Length; }
            }
            Save(File + ".BIN", all); Save(File + ".IDX", [Index(index, rows)]);
        }
        static byte[] Unpacked(ReadOnlySpan<byte> b)
        {
            if (b.Length < 0x40 || !b[..4].SequenceEqual("PMCQ"u8)) return b.ToArray(); long n = BinaryPrimitives.ReadInt64LittleEndian(b[0x18..]); if (n is < 0 or > 64 << 20) throw new InvalidDataException("a packed file is damaged");
            var o = new byte[n]; if (GameModels.Unpack(b, o) != n) throw new InvalidDataException("a packed file is damaged"); return o;
        }
        static string NameAt(byte[] d, int o) { int e = Array.IndexOf(d, (byte)0, o); return Encoding.Latin1.GetString(d, o, (e < 0 ? d.Length : e) - o); }
        static (int, int) Halves(byte[] d, int o) => (BinaryPrimitives.ReadUInt16BigEndian(d.AsSpan(o)), BinaryPrimitives.ReadUInt16BigEndian(d.AsSpan(o + 2)));

        // ---- what karts touch

        /// <summary>A shape: a head, triangles, points, and a search tree that is the same bytes in both games. <paramref name="a"/> and
        /// <paramref name="b"/> are the same shape in both, for the places of the head the tools never set.</summary>
        static byte[] ConvertShape(byte[] d, byte[] a, byte[] b)
        {
            const int At = 0x174; int points = checked((int)Le(d, 0x48)), indices = checked((int)Le(d, 0x4c)), x = At + 2 * indices + 15 & ~15, tree = x + 12 * points + 15 & ~15; if (tree < 0 || tree + (long)Le(d, 0x11c) != d.Length) throw new InvalidDataException("a shape of another kind");
            var o = new byte[d.Length]; Head(d, o); Fours(d, o, 0x40, At); for (int i = 0x58; i < 0x118; i += 4) if (Be(d, i) != 0 && Be(d, i) == Be(a, i)) b.AsSpan(i, 4).CopyTo(o.AsSpan(i));
            Twos(d, o, At, At + 2 * indices); Fours(d, o, x, x + 12 * points); d.AsSpan(tree).CopyTo(o.AsSpan(tree)); return o;
        }
        void WorldShapes(HashSet<uint> models)
        {
            var own = Records(Ps3(World + "PHYSICS.BIN"), false); var v = Records(Wd("physics.bin"), true); var have = own.Where(r => r.Type == Shape).Select(r => r.Id).ToHashSet(); Rec Known(List<Rec> l) => l.Find(r => r.Type == Shape && r.Name.Equals("PROP_DumpTruck_Crane_CL", StringComparison.OrdinalIgnoreCase)) ?? throw new InvalidDataException("PHYSICS.BIN isn't as expected");
            byte[] a = Known(v).D, b = Known(own).D; var add = new List<byte[]>(); var tags = TagsOf("physics.bin"); var (rows, _, _) = TagRows(tags, true); var wanted = rows[0].Where(r => models.Contains(r[2])).Select(r => r[1]).ToHashSet();
            foreach (var r in v) if (r.Type == Shape && !have.Contains(r.Id) && (models.Contains(r.Id) || wanted.Contains(r.Id))) try { add.Add(Record(Shape, ConvertShape(r.D, a, b))); } catch (InvalidDataException ex) { problems.Add($"{r.Name}: {ex.Message}"); }
            int at = own.FindIndex(r => r.Type == Tags); if (add.Count == 0 || at < 0) throw new InvalidDataException("PHYSICS.BIN isn't as expected");
            Save(World + "PHYSICS.BIN", [.. own[..at].Select(r => Record(r.Type, r.D)), .. add, .. own[at..].Select(r => Record(r.Type, r.Type == Tags ? AddTags(r.D, tags, models) : r.D))]);
        }

        // ---- what belongs to which model: four lists of the same rows (by key, by kind, by model, by parent), then the settings

        const int TagHead = 0x64;
        static (uint[][][] lists, int count, int start) TagRows(byte[] d, bool le)
        {
            uint U(int at) => le ? Le(d, at) : Be(d, at); int m = checked((int)U(0x48)); if (m > (d.Length - TagHead) / 80) throw new InvalidDataException("a list of settings is cut");
            return (Enumerable.Range(0, 4).Select(t => Enumerable.Range(0, m).Select(i => Enumerable.Range(0, 5).Select(k => U(TagHead + 20 * (m * t + i) + 4 * k)).ToArray()).ToArray()).ToArray(), m, TagHead + 80 * m);
        }
        /// <summary>One entry's settings: words, but for the texts and small numbers in two of the kinds.</summary>
        static byte[] ConvertTag(uint kind, byte[] d)
        {
            var o = new byte[d.Length]; const uint Look = 0xceedec06, Owner = 0x4bb67bc3;
            if (kind == Look) { int f = d[3]; d.AsSpan(0, f).CopyTo(o); Fours(d, o, f, d.Length); Twos(d, o, f + 0x18, f + 0x20); o[f + 0x1d] &= 0xef; d.AsSpan(f + 0x20).CopyTo(o.AsSpan(f + 0x20)); }
            else if (kind == Owner) { int f = d[0] + 4 & ~3; d.AsSpan(0, f).CopyTo(o); Fours(d, o, f, f + 12); Twos(d, o, f + 12, f + 16); if (Le(d, f + 12) != 0) Twos(d, o, f + 8, f + 12); }   // (a number of 32 bits, or two of 16)
            else Fours(d, o, 0, d.Length);
            return o;
        }
        static Dictionary<uint, byte[]> TagData(byte[] d, uint[][] rows, int start, uint size)
        {
            var at = rows.Select(r => r[4]).Distinct().Order().ToList(); var next = at.Zip([.. at.Skip(1), size]).ToDictionary(x => x.First, x => x.Second); return rows.DistinctBy(r => r[0]).ToDictionary(r => r[0], r => d.AsSpan(start + (int)r[4], (int)(next[r[4]] - r[4])).ToArray());
        }
        static byte[] AddTags(byte[] d, byte[] vita, HashSet<uint> models)
        {
            var (a, n, start) = TagRows(d, false); var (b, _, from) = TagRows(vita, true); uint size = Be(d, 0x4c), off = size; var data = TagData(vita, b[0], from, Le(vita, 0x4c)); var have = a[0].Select(r => r[0]).ToHashSet(); var rows = new List<uint[]>(); var add = new List<byte[]>();
            foreach (var r in b[0].Where(r => models.Contains(r[2]) && !have.Contains(r[0]))) { var x = ConvertTag(r[3], data[r[0]]); rows.Add([r[0], r[1], r[2], r[3], off]); add.Add(x); off += (uint)x.Length; }
            int m = n + rows.Count, at = TagHead; var o = new byte[TagHead + 80 * m + (int)off]; d.AsSpan(0, TagHead).CopyTo(o); Be(o, 0x48, (uint)m); Be(o, 0x4c, off); while (Be(o, 0x40) < m) Be(o, 0x40, Be(o, 0x40) + 128); while (Be(o, 0x44) < off) Be(o, 0x44, Be(o, 0x44) + 1048);
            for (int t = 0; t < 4; t++) foreach (var r in a[t].Concat(rows.Select(r => { var x = (uint[])r.Clone(); x[0] = r[(int[])[0, 3, 2, 1] is var by ? by[t] : 0]; return x; }))) { for (int k = 0; k < 5; k++) Be(o, at + 4 * k, r[k]); at += 20; }
            d.AsSpan(start, (int)size).CopyTo(o.AsSpan(at)); at += (int)size; foreach (var x in add) { x.CopyTo(o, at); at += x.Length; } return o;
        }

        // ---- the tracks

        /// <summary>Road Trip's races are track files of the PS3's kind: they go beside the PS3's own, with their names, into its list.</summary>
        void RaceTracks()
        {
            var list = new StringBuilder(); var texts = Texts("english"); var names = new List<(uint id, string name)>();
            for (uint id = FirstTrack; id <= LastTrack; id++)
            {
                string name = TrackName(id), low = $"/rom/track/{id:x8}_{name.ToLowerInvariant()}"; byte[] trk = wad.Has(low + ".trk") ? wad.Read(low + ".trk") : [];
                if (trk.Length < 0x40 || !trk.AsSpan(0, 4).SequenceEqual("QCMP"u8) || !wad.Has(low + ".cmd")) { problems.Add(name + ": no track"); continue; }
                foreach (var (from, to) in ((string, string)[])[(".trk", ".TRK"), (".cmd", ".CMD"), (".png", ".PNG"), ("_small.png", "_SMALL.PNG")]) if (wad.Has(low + from)) Save($"ROM/TRACK/{id:X8}_{name.ToUpperInvariant()}{to}", [from == ".trk" ? trk : from == ".cmd" ? CreationDownload.WithLocks(wad.Read(low + from), Locks(id)) : wad.Read(low + from)]);
                var packs = TrackPacks[id - FirstTrack]; names.Add((id, name));
                list.Append($"\t\t<Item name=\"{name}\" id=\"{id:x8}\" visible=\"1\" pbvisible=\"0\"{(packs.Length > 0 ? $" DRMKey=\"{LockName(packs[0])}\"" : "")}/>\r\n");
            }
            if (names.Count == 0) throw new InvalidDataException("This Road Trip game has no race tracks.");
            Save("FE_KART/CONFIG/DEVELOPERTRACKS.XML", [Into(Ps3("FE_KART/CONFIG/DEVELOPERTRACKS.XML"), "</Category>", list.ToString())]);
            foreach (var language in (string[])["ENGLISH", "FRENCH", "SPANISH"])
            {
                byte[] own; try { own = Ps3($"LOCALIZATION/{language}.XML"); } catch (InvalidDataException) { continue; }
                var mine = language == "ENGLISH" ? texts : Texts(language.ToLowerInvariant()); var add = new StringBuilder();
                foreach (var (k, english) in texts.OrderBy(x => x.Key, StringComparer.Ordinal)) if (Regex.IsMatch(k, "^(Tour[1-6]Race[1-5]|Explorer_(ARC|PROP)_[A-Za-z0-9]+_Chunk)$", RegexOptions.IgnoreCase)) add.Append($"\t<entry key=\"{k}\" value=\"{(mine.TryGetValue(k, out var x) ? x : english)}\" />\r\n");
                Save($"LOCALIZATION/{language}.XML", [Into(own, "</localization>", add.ToString())]);
            }
        }
        /// <summary>Road Trip's texts of a language, as they are written in the file.</summary>
        Dictionary<string, string> Texts(string language)
        {
            var d = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase); var file = $"/localization/{language}.xml"; if (!wad.Has(file)) return d;
            foreach (Match m in Regex.Matches(Encoding.UTF8.GetString(wad.Read(file)), "<entry\\s+key=\"([A-Za-z0-9_]+)\"\\s+value=\"([^\"<>]*)\"")) d.TryAdd(m.Groups[1].Value, m.Groups[2].Value); return d;
        }
        static byte[] Into(byte[] file, string before, string add)
        {
            int at = file.AsSpan().LastIndexOf(Encoding.ASCII.GetBytes(before)); if (at < 0) throw new InvalidDataException($"The game's list has no {before}."); while (at > 0 && file[at - 1] is (byte)'\t' or (byte)' ') at--;
            return [.. file[..at], .. Encoding.UTF8.GetBytes(add), .. file[at..]];
        }
    }
}
