using System.Buffers.Binary;
using System.Globalization;
using System.Numerics;
using System.Text;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core;

/// <summary>The weapons of ModNation Racers: Road Trip (PS Vita), from the player's own, already decrypted game files.
///
/// <see cref="Add"/> reads the game's archive (wad_game_all.hdr and .dat), never changes it, and writes what the race mode needs
/// into a folder of its own (<see cref="Folder"/>): the weapons' numbers as text (the game reads them with rtmode.h and rtweap.h), and copies
/// of the PS3 game's effect, picture and model files with Road Trip's added at their end. The PS3 game's files stay as they are.
/// Nothing of it goes into a release, a bug report or a mod.
///
/// Which copy it is doesn't matter (no title id is asked for): the archive must have the files read here. They come from
/// outside, so every offset and size is checked before it is used, and a file that doesn't fit ends the import.</summary>
public static partial class RoadTrip
{
    /// <summary>Goes up when what is written changes: files made by an older launcher have to be added again.</summary>
    public const int Version = 3;

    public static string Folder => Path.Combine(Paths.Root, "roadtrip");
    static string VersionFile => Path.Combine(Folder, "version.txt");
    public static string WeaponsFile => Path.Combine(Folder, "weapons.lua");

    /// <summary>Whether the player's Road Trip files are here, in the form this launcher makes.</summary>
    public static bool Ready
    {
        get { try { return File.Exists(WeaponsFile) && File.ReadAllText(VersionFile).Trim() == Version.ToString(); } catch (IOException) { return false; } catch (UnauthorizedAccessException) { return false; } }
    }

    /// <summary>Whether an earlier launcher's are here: they have to be added again.</summary>
    public static bool Outdated => !Ready && File.Exists(WeaponsFile);

    /// <summary>Takes the converted files out again. The player's own Road Trip files are somewhere else and stay.</summary>
    public static void Remove() { if (Directory.Exists(Folder)) Directory.Delete(Folder, true); GameModels.Forget(); }

    /// <summary>Converts the weapons of the Road Trip game in a folder (or beside a file of it). Returns what couldn't be
    /// converted (nothing, for the game as it was sold).</summary>
    public static List<string> Add(string path)
    {
        var header = Find(path) ?? throw new InvalidDataException("There is no Road Trip game here. Pick the folder with its decrypted files: it has wad_game_all.hdr and wad_game_all.dat in it.");
        using var wad = new Wad(header);
        foreach (var f in (string[])["/source/lua/itemparameters.lbin", "/source/lua/itemsetup.lbin", "/source/lua/karttuning.lbin", "/global/effects.bin", "/global-kart/models.bin"])
            if (!wad.Has(f)) throw new InvalidDataException($"This Road Trip game has no {f[1..]}, so its weapons can't be read.");
        var temp = Folder + ".new"; if (Directory.Exists(temp)) Directory.Delete(temp, true);
        try
        {
            var problems = new List<string>();
            var lua = Weapons(wad); Directory.CreateDirectory(temp);
            File.WriteAllText(Path.Combine(temp, "weapons.lua"), lua, Encoding.Latin1);
            var c = new Converter(wad, temp, problems); c.Run(lua); c.RunWorld();
            File.WriteAllText(Path.Combine(temp, "version.txt"), Version.ToString());
            Remove(); Directory.Move(temp, Folder); GameModels.Forget();
            return problems;
        }
        catch (Exception ex) when (ex is ArgumentException or IndexOutOfRangeException or KeyNotFoundException or InvalidCastException or OverflowException or NullReferenceException or InvalidOperationException)
        { throw new InvalidDataException("The Road Trip files are damaged or not decrypted (" + ex.Message + ").", ex); }
        finally { if (Directory.Exists(temp)) Directory.Delete(temp, true); }
    }

    /// <summary>The archive's header in a folder, up to five folders down.</summary>
    static string? Find(string path)
    {
        if (File.Exists(path)) path = Path.GetDirectoryName(Path.GetFullPath(path))!;
        if (!Directory.Exists(path)) throw new FileNotFoundException("Not found: " + path);
        var look = new EnumerationOptions { RecurseSubdirectories = true, MaxRecursionDepth = 5, IgnoreInaccessible = true, MatchCasing = MatchCasing.CaseInsensitive, AttributesToSkip = FileAttributes.ReparsePoint };
        return Directory.EnumerateFiles(path, "wad_game_all.hdr", look).FirstOrDefault(h => Data(h) != null);
    }
    static string? Data(string header) => PathCase.Resolve(Path.ChangeExtension(header, ".dat")) is var d && File.Exists(d) ? d : null;

    // ---------------------------------------------------------------------------------------------------------- the archive

    /// <summary>Road Trip's archive: a tree of names in the .hdr, 32 bytes a node, the files in the .dat.</summary>
    public sealed class Wad : IDisposable
    {
        const int MaxFile = 64 << 20;
        readonly Dictionary<string, (long at, uint size)> files = new(StringComparer.Ordinal);
        readonly FileStream data;
        public int Count => files.Count;

        public Wad(string header)
        {
            if (new FileInfo(header).Length > 16 << 20) throw new InvalidDataException("wad_game_all.hdr is too large.");
            var b = File.ReadAllBytes(header); data = File.OpenRead(Data(header) ?? throw new InvalidDataException("wad_game_all.dat is missing."));
            try
            {
                if (b.Length < 40) throw new InvalidDataException("wad_game_all.hdr is damaged.");
                uint n = Le(b, 0), names = Le(b, 4); if (n > (b.Length - 8) / 32) throw new InvalidDataException("wad_game_all.hdr is damaged or not decrypted.");
                var seen = new HashSet<uint>(); var todo = new Stack<(uint node, string under)>(); todo.Push((0, ""));
                while (todo.TryPop(out var x))
                    for (uint i = x.node; i < n && seen.Add(i);)
                    {
                        int o = 8 + 32 * (int)i; long at = (long)names + Le(b, o); if (at >= b.Length) throw new InvalidDataException("wad_game_all.hdr is damaged or not decrypted.");
                        int end = Array.IndexOf(b, (byte)0, (int)at); var name = x.under + "/" + Encoding.Latin1.GetString(b, (int)at, (end < 0 ? b.Length : end) - (int)at);
                        uint child = Le(b, o + 16), next = Le(b, o + 20);
                        if (child != 0 && child != uint.MaxValue) todo.Push((child, name)); else files[name] = ((long)BinaryPrimitives.ReadUInt64LittleEndian(b.AsSpan(o + 8)), Le(b, o + 4));
                        if (next == 0) break; i = next;
                    }
            }
            catch { data.Dispose(); throw; }
        }
        public bool Has(string name) => files.ContainsKey(name);
        public byte[] Read(string name)
        {
            if (!files.TryGetValue(name, out var f)) throw new InvalidDataException($"This Road Trip game has no {name[1..]}.");
            if (f.size > MaxFile || f.at < 0 || f.at + f.size > data.Length) throw new InvalidDataException($"{name[1..]} is outside wad_game_all.dat: the file is incomplete.");
            var b = new byte[f.size]; data.Position = f.at; data.ReadExactly(b); return b;
        }
        public void Dispose() => data.Dispose();
    }

    static uint Le(byte[] b, int o) => BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(o));
    static uint Be(byte[] b, int o) => BinaryPrimitives.ReadUInt32BigEndian(b.AsSpan(o));
    static void Be(byte[] b, int o, uint v) => BinaryPrimitives.WriteUInt32BigEndian(b.AsSpan(o), v);

    // ---------------------------------------------------------------------------------------------- the weapons' numbers

    /// <summary>A table of the game's scripts: numbered entries in order, then the named ones as they were set.</summary>
    sealed class Table
    {
        public readonly SortedDictionary<int, object?> Numbered = new(); public readonly List<string> Order = new(); public readonly Dictionary<string, object?> Named = new();
        public object? this[object? k]
        {
            get => k is double d && d == (int)d ? Numbered.GetValueOrDefault((int)d) : k is int i ? Numbered.GetValueOrDefault(i) : k is string s ? Named.GetValueOrDefault(s) : null;
            set { if (k is double d && d == (int)d) Numbered[(int)d] = value; else if (k is int i) Numbered[i] = value; else if (k is string s) { if (!Named.ContainsKey(s)) Order.Add(s); Named[s] = value; } }
        }
        public bool Has(object? k) => k is double d && d == (int)d ? Numbered.ContainsKey((int)d) : k is string s && Named.ContainsKey(s);
        public Table Copy(int depth = 0)
        {
            if (depth > 40) throw new InvalidDataException("tables too deep");
            var t = new Table(); foreach (var (k, v) in Numbered) t.Numbered[k] = v is Table a ? a.Copy(depth + 1) : v; foreach (var k in Order) t[k] = Named[k] is Table a ? a.Copy(depth + 1) : Named[k]; return t;
        }
        public Table T(object k) => this[k] as Table ?? throw new InvalidDataException("the weapon tables have no " + k);
        public string S(object k) => this[k] as string ?? throw new InvalidDataException("the weapon tables have no " + k);
        public double N(object k) => this[k] is double d ? d : throw new InvalidDataException("the weapon tables have no " + k);
    }
    /// <summary>Something only the running game knows (a function, a result of one): left out.</summary>
    static readonly object Unknown = new();

    /// <summary>What a compiled script of the game (Lua 5.1) puts into its global tables. Only straight assignments are followed.</summary>
    static void RunScript(byte[] b, Table globals)
    {
        if (b.Length < 12 || Le(b, 0) != 0x61754c1b) throw new InvalidDataException("a script isn't one: the files are not decrypted.");
        bool le = b[6] == 1; int ns = b[10], o = 12; if (ns != 4 && ns != 8) throw new InvalidDataException("a script of another kind");
        uint U() { var v = le ? Le(b, o) : Be(b, o); o += 4; return v; }
        int Count() { var v = U(); if (v > b.Length) throw new InvalidDataException("a script is damaged"); return (int)v; }
        string? Str() { int n = Count(); var s = n > 0 ? Encoding.Latin1.GetString(b, o, n - 1) : null; o += n; return s; }
        double Num() { double v = ns == 8 ? (le ? BinaryPrimitives.ReadDoubleLittleEndian(b.AsSpan(o)) : BinaryPrimitives.ReadDoubleBigEndian(b.AsSpan(o))) : (le ? BinaryPrimitives.ReadSingleLittleEndian(b.AsSpan(o)) : BinaryPrimitives.ReadSingleBigEndian(b.AsSpan(o))); o += ns; return v; }
        (uint[] code, object?[] k) Function(int depth)
        {
            if (depth > 40) throw new InvalidDataException("a script is damaged");
            Str(); o += 12; var code = new uint[Count()]; for (int i = 0; i < code.Length; i++) code[i] = U();
            var k = new object?[Count()]; for (int i = 0; i < k.Length; i++) k[i] = b[o++] switch { 0 => null, 1 => b[o++] != 0, 3 => Num(), _ => Str() };
            for (int n = Count(); n > 0; n--) Function(depth + 1);
            int lines = Count(); o += 4 * lines; for (int n = Count(); n > 0; n--) { Str(); o += 8; } for (int n = Count(); n > 0; n--) Str();
            return (code, k);
        }
        var (words, consts) = Function(0); var reg = new object?[600]; Array.Fill(reg, Unknown);
        object? Rk(int x) => (x & 256) != 0 ? consts[x & 255] : reg[x];
        foreach (var w in words)
        {
            int op = (int)(w & 63), a = (int)(w >> 6 & 255), c = (int)(w >> 14 & 511), bb = (int)(w >> 23), bx = (int)(w >> 14);
            switch (op)
            {
                case 0: reg[a] = reg[bb]; break;
                case 1: reg[a] = consts[bx]; break;
                case 2: reg[a] = bb != 0; break;
                case 3: for (int q = a; q <= bb; q++) reg[q] = null; break;
                case 5: reg[a] = globals[consts[bx]] ?? Unknown; break;
                case 6: reg[a] = reg[bb] is Table t && t.Has(Rk(c)) ? t[Rk(c)] : Unknown; break;
                case 7: globals[consts[bx]] = reg[a]; break;
                case 9: if (reg[a] is Table u) u[Rk(bb)] = Rk(c); break;
                case 10: reg[a] = new Table(); break;
                case 18: reg[a] = reg[bb] is double d ? -d : Unknown; break;
                case 28: reg[a] = reg[a + 1] is Table from ? from.Copy() : Unknown; break;   // (the only call that matters: deepcopy)
                case 34: if (reg[a] is Table l) for (int q = 1; q <= (bb == 0 ? 50 : bb); q++) if (reg[a + q] != Unknown || bb != 0) l[(c - 1) * 50 + q] = reg[a + q]; break;
                case 36: reg[a] = Unknown; break;
            }
        }
    }

    /// <summary>One of Road Trip's weapons: the PS3 weapon whose code flies it, the effects it carries, leaves where it hits
    /// and puts on a kart it hits, what it does to that kart (the nearest of the PS3's), and its model. Own: rtweap.h moves it and
    /// makes its effects, the PS3 weapon only lends its parts.</summary>
    sealed record Weapon(string Name, string Base, string Fly, string Hit, string Kart, string Stun, string Model = "", bool Own = false);
    static readonly Weapon[] All =
    [
        new("NatureSeedPod", "Straight_MkII", "Dirt_Weapon_Effect", "Dirt_Hit_Effect", "Dirt_Hit_Effect", "NOTRACTIONSLIDE"),
        new("NatureBeeSwarm", "Seekr", "Dustdevil_Spout2_Effect", "Dustdevil_Hit_Effect", "Dustdevil_Attack_Effect", "STUNNEDSLIDE"),
        new("NatureBoulderLauncher", "Straight_MkII", "", "", "", "CRUSHED", "", true),
        new("Fireball", "Straight_MkII", "Fireball_Large_Effect", "Fireball_Explosion0_Effect", "Fireball_KartFire_Effect", "ONFIRE"),
        new("Fireballs", "Straight_MkII", "Fireball_Small_Effect", "Fireball_Explosion0_Effect", "Fireball_KartFire_Effect", "ONFIRE"),
        new("FirePhoenix", "Straight_MkII", "", "", "", "ONFIRE", "Phoenix01", true),
        new("IceBolt", "Straight_MkII", "", "", "", "NOTRACTIONSLIDE", "", true),
        new("IceVortex", "Straight_MkII", "", "", "", "SONIC_LEVEL2", "Vortex6", true),
        new("IceSnowball", "Straight_MkII", "", "", "", "KNOCKEDINAIR", "Snowball", true),
        new("Mine1", "GunSecondary", "MineLevelOneRing_Effect", "Mine1_Explosion_Effect", "Fireball_KartFire_Effect", "EXPLOSION", "SecondaryMissile"),
        new("Mine2", "GunSecondary", "Mine2_Gas_Effect", "MineTwo_Explosion_Effect", "MineTwo_Attack_Effect", "STALLED", "SecondaryMissile"),
        new("Mine3", "GunSecondary", "MineLevelThreeRing_Effect", "MineThree_Explosion_Effect", "MineThree_Explosion_Effect", "GUN_LEVEL2", "SecondaryMissile"),
        // what two of them leave or throw: in no class
        new("NatureBoulder", "Straight_MkII", "", "", "", "CRUSHED", "WP_Boulder", true),
        new("ToxicTrap", "FuelTrap", "", "ToxicTrap_Attack_Effect", "", "GUN_LEVEL2"),
        // "Rt_X": a weapon both games have, as Road Trip has it. It takes the PS3's place in a race with these weapons only
        new("Rt_Straight_MkII", "Straight_MkII", "", "", "", ""),
        new("Rt_Seekr", "Seekr", "", "", "", ""),
        new("Rt_HydraBase", "HydraBase", "", "", "", ""),
        new("Rt_HydraDrone", "HydraDrone", "", "", "", ""),
        new("Rt_SonicQuake", "Straight_MkII", "", "", "", "SONIC_LEVEL3", "", true),
    ];
    /// <summary>The kinds of hit in Road Trip's table, from its tenth on: seed pod, bees, boulder, fireball, the phoenix's fire, ice bolt,
    /// its puddle, vortex, snowball, and the three mines. After those the 16 both games have, in the PS3's order.</summary>
    static readonly int[] Hits = [.. Enumerable.Range(10, 12), .. Enumerable.Range(2, 8), .. Enumerable.Range(22, 8)];
    /// <summary>What Road Trip calls it.</summary>
    static string Theirs(string name) => name.StartsWith("Rt_", StringComparison.Ordinal) ? name[3..] : name;
    static readonly string[] Classes = ["Nature", "Fire", "Ice", "Mine"], OldClasses = ["Gun", "Bolt", "Sonic", "SuperCrg"];

    /// <summary>The weapons as the text rtmode.h gives the game's Lua.</summary>
    static string Weapons(Wad wad)
    {
        var v = new Table(); RunScript(wad.Read("/source/lua/itemparameters.lbin"), v); RunScript(wad.Read("/source/lua/itemsetup.lbin"), v);
        var items = v.T("OurItems"); var numbers = Numbers(wad, v, items);
        foreach (var w in All)
        {
            if (w.Stun == "") continue;   // (as it is)
            var t = items.T(Theirs(w.Name));
            foreach (var (k, x) in ((string, string)[])[("EffectName", w.Fly), ("TrailEffectName", ""), ("PlayerEffectName", w.Hit), ("AIEffectName", w.Hit), ("PlayerHitEffectName", w.Kart), ("AIHitEffectName", w.Kart),
                ("PlayerProjectedEffectName", ""), ("AIProjectedEffectName", ""), ("StunType", "eSTUNSTATE_" + w.Stun), ("renderModelName", w.Model)]) t[k] = x;
            if (w.Own) { var zero = new Table(); foreach (var k in (string[])["x", "y", "z"]) zero[k] = 0.0; var start = new Table(); start["Offset"] = zero; v.T(Theirs(w.Name))["iAct_Launch"] = start; }
        }
        foreach (var k in Classes) for (int i = 1; i <= 3; i++) items.T(v.T("ItemTable").T(k).S(i))["HUDTag"] = k + i;   // its picture
        items.T("SonicQuake")["HUDTag"] = "Sonic3";
        // shots of one press, seconds between them (the settings count in frames of 1/30 s; 0: all at once), degrees between them
        string Shots(string n)
        {
            var o = items.T(n); double count = o["AmmoCount"] is double c ? c : 1;
            return count < 2 ? "1,0,0" : o["AmmoType"] as string == "Continuous" ? $"{Js(count)},{Js(Math.Round((o["AmmoRepeatFireDelay"] is double f ? f : 1) / 30, 4))},0" : $"{Js(count)},0,{Js(o["AmmoAngleOfSeparation"] is double a ? a : 0)}";
        }
        // how often each comes, by place: Road Trip's eight places over the PS3's twelve
        string Often(string k)
        {
            var f = v.T("iPodFrequencies").T(k);
            return string.Join(",", Enumerable.Range(0, 12).Select(i => { double t = i * 7 / 11.0; int a = (int)t, b = Math.Min(7, a + 1); return Js(double.Parse((f.N(a + 1) * (1 - (t - a)) + f.N(b + 1) * (t - a)).ToString("F2", CultureInfo.InvariantCulture), CultureInfo.InvariantCulture)); }));
        }
        var s = new StringBuilder("local RT = {\n");
        foreach (var w in All) { s.Append(w.Name).Append("={base=\"").Append(w.Base).Append("\",x=\"").Append(w.Stun == "" ? "1,0,0" : Shots(Theirs(w.Name))).Append("\",p="); Text(s, v.T(Theirs(w.Name)), 0); s.Append(",s="); Text(s, items.T(Theirs(w.Name)), 0); s.Append("},\n"); }
        s.Append("}\nlocal freq = {").AppendJoin(",", OldClasses.Concat(Classes).Select(k => $"{k}={{{Often(k)}}}")).Append("}\n");
        s.Append("local items = {").AppendJoin(",", Classes.Select(k => k + "={" + string.Join(",", Enumerable.Range(1, 3).Select(i => "\"" + v.T("ItemTable").T(k).S(i) + "\"")) + ",\"GunSecondary\"}")).Append("}\n");
        s.Append("local names, order = {}, {").AppendJoin(",", Classes.Select(k => "\"" + k + "\"")).Append("}\n");
        s.Append(numbers);
        return s.Append("""
            local function over(a, b) for k, v in pairs(b) do if type(v) == "table" and type(a[k]) == "table" then over(a[k], v) else a[k] = v end end return a end
            local s1, s2, sb
            function RT_swap(n) local r = RT[n] sb = r.base s1, s2 = _G[sb], OurItems[sb] local p, o = over(deepcopy(s1), r.p), over(deepcopy(s2), r.s) _G[sb], OurItems[sb] = p, o RT[n].made = o end
            function RT_back() _G[sb], OurItems[sb] = s1, s2 end
            function RT_lists()
              local often = {} for _, k in ipairs(PodList) do often[#often + 1] = table.concat(freq[k], ' ') end
              for _, k in ipairs(order) do iPodFrequencies[k] = freq[k] end
              for n, r in pairs(RT) do if string.sub(n, 1, 3) ~= "Rt_" then OurItems[n] = r.made end end
              for _, k in ipairs(order) do ItemTable[k] = items[k] PodList[#PodList + 1] = k for i = 1, 3 do ItemList[#ItemList + 1] = items[k][i] end end
              ItemList[#ItemList + 1] = "NatureBoulder" ItemList[#ItemList + 1] = "ToxicTrap"
              return table.concat(often, ' ')
            end
            for n, r in pairs(RT) do names[#names + 1] = n .. "=" .. r.base .. "," .. r.x .. ";" end
            return table.concat(names)

            """.Replace("\r\n", "\n")).ToString();
    }

    /// <summary>What rtweap.h reads: a comment in the Lua text, with lines "Weapon.Setting=value" and "Hit3.Setting=value".</summary>
    static string Numbers(Wad wad, Table v, Table items)
    {
        var s = new StringBuilder("--[[RTW\n");
        void Line(string k, object? x)
        {
            if (x is Table t) { foreach (var n in t.Order) if (n.Length == 1) Line(k + "." + n, t.Named[n]); }
            else if (x is double or bool || x is string q && !q.Contains("]]")) { s.Append(k).Append('='); Text(s, x is bool b ? b ? 1.0 : 0.0 : x, 0); s.Append('\n'); }
        }
        foreach (var n in All.Where(w => w.Stun != "").Select(w => Theirs(w.Name)).Append("FirePhoenixFireball"))
        {
            var t = v.T(n);   // its own settings, how it moves, then what all weapons have; the first of a name counts
            foreach (var part in t.Order.Where(k => k.StartsWith("IThink", StringComparison.Ordinal)).Append("IMoverMissileParams")) if (t[part] is Table p) foreach (var k in p.Order) if (k is not ("TweakInfo" or "DebugDraw")) Line(n + "." + k, p.Named[k]);
            var o = items.T(n); foreach (var k in o.Order) Line(n + "." + k, o.Named[k]);
        }
        var g = new Table(); RunScript(wad.Read("/source/lua/karttuning.lbin"), g); var hits = g.T("StunStateParams");
        foreach (var k in hits.Order) if (hits.Named[k] is Table t) for (int h = 0; h < Hits.Length; h++) if (t[Hits[h]] is double d) Line($"Hit{h}.{k}", d);
        return s.Append("]]\n").ToString();
    }

    /// <summary>A value as Lua text. Names the PS3's code reads under another name get that one; effects that Road Trip names but doesn't have are left empty.</summary>
    static void Text(StringBuilder s, object? x, int depth)
    {
        if (depth > 40) throw new InvalidDataException("tables too deep");
        switch (x)
        {
            case bool b: s.Append(b ? "true" : "false"); break;
            case double d: s.Append(Js(double.Parse(d.ToString("E8", CultureInfo.InvariantCulture), CultureInfo.InvariantCulture))); break;
            case string t: s.Append('"').Append(Regex.IsMatch(t, "^(Vortex_Start_Effect|NickPutYourLaunchFlashHere_Effect|XXXDustdevil_Spout2_Effect)$") ? "" : t.Replace("\\", "\\\\").Replace("\"", "\\\"").Replace("\n", "\\n").Replace("\r", "\\r")).Append('"'); break;
            case Table t:
                s.Append('{'); bool first = true;
                void Entry(string k, object? v) { if (v == Unknown) return; if (!first) s.Append(','); first = false; s.Append(k).Append('='); Text(s, v, depth + 1); }
                foreach (var (k, v) in t.Numbered) Entry($"[{k}]", v);
                foreach (var k in t.Order)
                {
                    if (k is "TweakInfo" or "DebugDraw") continue;
                    if (!Regex.IsMatch(k, "^[A-Za-z_][A-Za-z0-9_]*$")) throw new InvalidDataException("a name in the weapon tables isn't one");
                    Entry(k is "IThinkSecondaryMineParams" or "IThinkSecondaryNatureParams" ? "IThinkSecondaryParams" : k, t.Named[k]);
                }
                s.Append('}'); break;
            default: s.Append("nil"); break;
        }
    }

    /// <summary>A number in its shortest form, without an exponent where it can be.</summary>
    static string Js(double v)
    {
        if (v == 0 || !double.IsFinite(v)) return "0";
        if (v == Math.Floor(v) && Math.Abs(v) < 1e21) return new BigInteger(v).ToString(CultureInfo.InvariantCulture);
        var r = v.ToString("R", CultureInfo.InvariantCulture); return r.Contains('E') && Math.Abs(v) >= 1e-6 ? decimal.Parse(r, NumberStyles.Float, CultureInfo.InvariantCulture).ToString(CultureInfo.InvariantCulture) : r;
    }

    // ------------------------------------------------------------------------------------------ effects, pictures, models

    /// <summary>A record of the games' .BIN files: 16 bytes of type and size, then 28 bytes with its number, its name, and its content.</summary>
    sealed record Rec(uint Type, byte[] D, int At, uint Id)
    {
        public string Name => NameOf(D);
    }
    static string NameOf(byte[] d) { int e = Array.IndexOf(d, (byte)0, 28); return Encoding.Latin1.GetString(d, 28, (e < 0 ? d.Length : e) - 28); }

    static List<Rec> Records(byte[] b, bool le)
    {
        var l = new List<Rec>(); int o = 0; uint U(int at) => le ? Le(b, at) : Be(b, at);
        while (o + 16 <= b.Length)
        {
            uint t = U(o), n = U(o + 4); if (t == 0 && n == 0) { o += 16; continue; }
            if (n > b.Length - o - 16) throw new InvalidDataException("a file ends too soon");
            l.Add(new(t, b.AsSpan(o + 16, (int)n).ToArray(), o, n >= 16 ? U(o + 28) : 0)); o += 16 + (int)n;
        }
        return l;
    }
    static byte[] Record(uint type, byte[] d) { var b = new byte[16 + d.Length]; Be(b, 0, type); Be(b, 4, (uint)d.Length); Be(b, 8, (uint)d.Length); d.CopyTo(b, 16); return b; }

    /// <summary>Adds Road Trip's effects, pictures and models to copies of the PS3 game's files. The two games keep them in the same
    /// records; Road Trip's have the other byte order, and a few settings mean something else (each noted where it is changed).</summary>
    sealed partial class Converter(Wad wad, string folder, List<string> problems)
    {
        const uint Effect = 0x12289adb, Particles = 0xd05b6976, Screen = 0x43d5301f, Decal = 0xdcaec503, Picture = 0xcdbfa090, Model = 0x6df963b3, Buffer = 0x7a971479, Material = 0xf5f8516f;
        const uint Glow = 0x69dae2d1, Smoke = 0xa3833fde;   // kinds of picture (word 84)
        const float MostGlow = 30;   // glowing puffs a second: Road Trip's up to 2000 add up to a white screen here

        /// <summary>A file of the PS3 game: the update's, else the disc's.</summary>
        static byte[] Ps3(string file)
        {
            foreach (var root in (string[])[Paths.InstalledUsrdir, Path.Combine(Paths.GameData, "USRDIR")]) { var p = PathCase.Resolve(Path.Combine([root, "DATA", .. file.Split('/')])); if (File.Exists(p)) return File.ReadAllBytes(p); }
            throw new InvalidDataException($"The game's {file} is missing: install the game first.");
        }
        void Save(string file, IEnumerable<byte[]> parts) { var p = Path.Combine([folder, "files", "DATA", .. file.Split('/')]); Directory.CreateDirectory(Path.GetDirectoryName(p)!); using var f = File.Create(p); foreach (var b in parts) f.Write(b); }

        public void Run(string lua)
        {
            var used = Effects(lua);
            Pictures("FX/FX_TEXTUREPACK", (r, _) => used.Contains(r.Id)); Pictures("GLOBAL-KART/FE/RACE/TEXTUREPACK", (_, n) => n.StartsWith("POWERUP_", StringComparison.OrdinalIgnoreCase));
            var tex = Models(); Pictures("GLOBAL-KART/TEXTUREPACK", (r, _) => tex.Contains(r.Id) || used.Contains(r.Id));   // (a flame and a dust ring of the effects are there)
        }

        /// <summary>Adds the effects the weapons name, with their parts. Returns the numbers in them (among them the pictures').</summary>
        HashSet<uint> Effects(string lua)
        {
            var own = Ps3("GLOBAL/EFFECTS.BIN"); var a = Records(own, false); var b = Records(wad.Read("/global/effects.bin"), true);
            // which words are bytes, not numbers: as the effects of both games say
            var bytes = new Dictionary<uint, bool[]>();
            foreach (var t in b.Select(r => r.Type).Distinct())
            {
                var mine = new Dictionary<uint, byte[]>(); foreach (var r in a) if (r.Type == t) mine[r.Id] = r.D;
                var pairs = b.Where(r => r.Type == t && mine.TryGetValue(r.Id, out var d) && d.Length == r.D.Length).Select(r => (x: mine[r.Id], y: r.D)).ToList();
                var k = new bool[(pairs.Count == 0 ? 0 : pairs.Max(p => p.x.Length)) / 4];
                for (int i = 0; i < k.Length; i++)
                {
                    int swapped = 0, plain = 0, o = 4 * i;
                    foreach (var (x, y) in pairs) if (o + 4 <= x.Length) { uint w = Be(x, o); if (w == 0 && Le(y, o) == 0) continue; if (w == Le(y, o)) swapped++; if (w == Be(y, o)) plain++; }
                    k[i] = plain > swapped;
                }
                bytes[t] = k;
            }
            byte[] Swap(Rec r)
            {
                var k = bytes[r.Type]; var o = new byte[r.D.Length];
                for (int i = 0; i + 4 <= o.Length; i += 4)
                    if (r.Type == Effect && i == 64) o[64] = r.D[64];
                    else if (Le(r.D, i) == 0xcdcdcdcd) { }   // never set
                    else if (i is >= 28 and < 64 || i / 4 < k.Length && k[i / 4]) r.D.AsSpan(i, 4).CopyTo(o.AsSpan(i));
                    else Be(o, i, Le(r.D, i));
                return o;
            }
            var have = a.Select(r => (r.Type, r.Id)).ToHashSet(); var haveNames = a.Where(r => r.Type == Effect).Select(r => r.Name).ToHashSet();
            var byName = new Dictionary<string, Rec>(); var byId = new Dictionary<uint, Rec>(); foreach (var r in b) if (r.Type == Effect) byName[r.Name.ToLowerInvariant()] = r; else byId[r.Id] = r;
            var add = new List<Rec>(); var added = new HashSet<(uint, uint)>(); void Take(Rec r) { if (added.Add((r.Type, r.Id))) add.Add(r); }
            foreach (var n in Regex.Matches(lua, "\"([A-Za-z0-9_]*_Effect[A-Za-z0-9]*)\"").Select(m => m.Groups[1].Value).Concat(["CashIn_Level1_Effect", "CashIn_Level2_Effect", "CashIn_Level3_Effect"]).Distinct())
            {
                if (!byName.TryGetValue(n.ToLowerInvariant(), out var r) || haveNames.Contains(r.Name)) continue;
                Take(r); for (int o = 64; o + 4 <= r.D.Length; o += 4) if (byId.TryGetValue(Le(r.D, o), out var q) && !have.Contains((q.Type, q.Id))) Take(q);
            }
            // a screen effect whose colour setting the PS3 doesn't have turns the picture black: one it has, at no strength
            var looks = a.Where(r => r.Type == Screen).Select(r => Be(r.D, 64)).ToHashSet();
            // a particle's shader the PS3 doesn't have: the one the PS3 uses where Road Trip has that one, in the effects of both games
            var shaders = a.Where(r => r.Type == Particles).Select(r => Be(r.D, 84)).ToHashSet(); var mineShader = new Dictionary<uint, uint>(); foreach (var r in a) if (r.Type == Particles) mineShader[r.Id] = Be(r.D, 84);
            var instead = b.Where(r => r.Type == Particles && mineShader.ContainsKey(r.Id) && !shaders.Contains(Le(r.D, 84))).GroupBy(r => Le(r.D, 84)).ToDictionary(g => g.Key, g => g.GroupBy(r => mineShader[r.Id]).MaxBy(x => x.Count())!.Key);
            var kinds = new Dictionary<uint, uint>(); foreach (var f in (string[])["/global-kart/texturepack.perm.bin", "/fx/fx_texturepack.perm.bin"]) foreach (var r in Records(wad.Read(f), true)) if (r.Type == Picture) kinds[r.Id] = Le(r.D, 84);
            var paints = a.Where(r => r.Type == Decal).Select(r => Be(r.D, 192)).ToHashSet(); var paint = a.Where(r => r.Type == Decal).SelectMany(r => Enumerable.Range(28, 6).Select(i => Be(r.D, 4 * i))).ToHashSet();
            byte[] Finish(Rec r)
            {
                var d = Swap(r);
                if (r.Type == Screen && !looks.Contains(Be(d, 64))) { Be(d, 64, 0x744ed972); Be(d, 68, 0); }
                if (r.Type == Decal)
                {
                    // a shader no decal of the PS3 has ends the game when it is drawn: the PS3's for wet patches, it reads the same settings
                    if (!paints.Contains(Be(d, 192))) Be(d, 192, 0x241e0504);
                    for (int o = 112; o < 136; o += 4) if (!kinds.ContainsKey(Be(d, o)) && !paint.Contains(Be(d, o))) Be(d, o, 0xbae5c714);   // a picture neither has: none
                }
                if (r.Type != Particles) return d;
                if (!shaders.Contains(Be(d, 84))) { if (instead.TryGetValue(Be(d, 84), out var s)) Be(d, 84, s); else problems.Add($"{r.Name}: shader {Be(d, 84):x}"); }
                kinds.TryGetValue(Be(d, 68), out var kind);
                if (Be(d, 92) == 1 && kind != Smoke) Be(d, 92, 0);   // 1 in nearly all of Road Trip's; the PS3 has it for smoke only, and 0 for what glows
                if (Be(d, 92) == 0 && kind == Glow && BinaryPrimitives.ReadSingleBigEndian(d.AsSpan(104)) > MostGlow) BinaryPrimitives.WriteSingleBigEndian(d.AsSpan(104), MostGlow);
                Be(d, 100, BitOperations.RotateLeft(Be(d, 100), 16));   // two halves
                return d;
            }
            Save("GLOBAL/EFFECTS.BIN", [own, .. add.Select(r => Record(r.Type, Finish(r)))]);
            var used = new HashSet<uint>(); foreach (var r in add) if (r.Type != Effect) for (int o = 64; o + 4 <= r.D.Length; o += 4) used.Add(Le(r.D, o));
            return used;
        }

        static uint Compact(uint x) { x &= 0x55555555; x = (x | x >> 1) & 0x33333333; x = (x | x >> 2) & 0x0f0f0f0f; x = (x | x >> 4) & 0x00ff00ff; return (x | x >> 8) & 0xffff; }
        /// <summary>The Vita keeps a picture's blocks in Z order, the PS3 in rows.</summary>
        static byte[] InRows(ReadOnlySpan<byte> src, int w, int h, int n)
        {
            var o = new byte[w * h * n]; int min = Math.Min(w, h), k = BitOperations.Log2((uint)min);
            for (int i = 0; i < w * h; i++)
            {
                int a = (int)Compact((uint)i) & min - 1, b = (int)Compact((uint)i >> 1) & min - 1, up = i >> 2 * k << 2 * k, x, y;
                if (h < w) { int j = up | b << k | a; x = j / h; y = j % h; } else { int j = up | a << k | b; x = j % w; y = j / w; }
                src.Slice(i * n, n).CopyTo(o.AsSpan((y * w + x) * n));
            }
            return o;
        }

        /// <summary>Adds pictures to a pack (two files: the descriptions, and the pictures in one block).</summary>
        void Pictures(string file, Func<Rec, string, bool> pick)
        {
            var low = "/" + file.ToLowerInvariant(); var vp = Records(wad.Read(low + ".perm.bin"), true); var vt = wad.Read(low + ".temp.bin");
            byte[] pp = Ps3(file + ".PERM.BIN"), pt = Ps3(file + ".TEMP.BIN"); var mine = Records(pp, false).Where(r => r.Type == Picture).ToList(); var have = mine.Select(r => r.Id).ToHashSet();
            if (mine.Count == 0 || Records(pt, false).Count != 1) throw new InvalidDataException($"The game's {file} isn't as expected.");
            var parts = new List<byte[]> { pt }; var heads = new List<byte[]> { pp }; int at = pt.Length;
            foreach (var r in vp)
            {
                if (r.Type != Picture || have.Contains(r.Id) || !pick(r, r.Name)) continue;
                long off = Le(r.D, 104); int v = 0x40 + off < vt.Length ? vt.AsSpan((int)(0x40 + off)).IndexOf("GXT\0"u8) : -1; if (v is < 0 or > 0x50) { problems.Add(r.Name + ": no picture"); continue; }
                v += (int)(0x40 + off); int start = checked(v + (int)Le(vt, v + 0x20)); uint type = Le(vt, v + 0x30), form = Le(vt, v + 0x34); int w = Half(vt, v + 0x38), h = Half(vt, v + 0x3a), levels = Half(vt, v + 0x3c);
                int dxt = form switch { 0x85000000 => 1, 0x86000000 => 2, 0x87000000 => 3, _ => 0 };
                if (type != 0 || dxt == 0 || !BitOperations.IsPow2(w) || !BitOperations.IsPow2(h) || w > 4096 || h > 4096) { problems.Add($"{r.Name}: type {type:x}, format {form:x}, {w}x{h}"); continue; }
                var like = mine.Find(x => x.D[68] == dxt && x.D[80] > 1 == levels > 1) ?? mine.Find(x => x.D[68] == dxt) ?? mine[0];
                int n = dxt == 1 ? 8 : 16, mips = like.D[80] > 1 ? Math.Min(levels, Math.Max(1, BitOperations.Log2((uint)Math.Min(w, h)) - 1)) : 1; var px = new List<byte>(); int q = start, a = w, b = h;
                for (int i = 0; i < mips; i++) { int bw = Math.Max(1, a + 3 >> 2), bh = Math.Max(1, b + 3 >> 2); px.AddRange(InRows(vt.AsSpan(q, bw * bh * n), bw, bh, n)); q += bw * bh * n; a = Math.Max(1, a >> 1); b = Math.Max(1, b >> 1); }
                while (px.Count % 16 != 0) px.Add(0);
                if (at % 128 != 0) { int pad = 128 - at % 128; parts.Add(new byte[pad]); at += pad; }
                var d = (byte[])like.D.Clone(); Be(d, 12, r.Id); r.D.AsSpan(28, 36).CopyTo(d.AsSpan(28)); d[68] = (byte)dxt; Be(d, 72, Le(r.D, 72)); BinaryPrimitives.WriteUInt16BigEndian(d.AsSpan(76), (ushort)w); BinaryPrimitives.WriteUInt16BigEndian(d.AsSpan(78), (ushort)h);
                d[80] = (byte)mips; Be(d, 84, Le(r.D, 84)); Be(d, 104, (uint)(at - 0x50)); Be(d, 108, (uint)px.Count); heads.Add(Record(Picture, d)); parts.Add(px.ToArray()); at += px.Count;
            }
            parts[0] = (byte[])pt.Clone(); foreach (var o in (int[])[4, 8]) Be(parts[0], o, Be(pt, o) + (uint)(at - pt.Length));   // the block's size
            Save(file + ".PERM.BIN", heads); Save(file + ".TEMP.BIN", parts);
        }
        static int Half(byte[] b, int o) => BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(o));

        // ---- models of one mesh
        static void Fours(byte[] d, byte[] o, int a, int b) { for (int i = a; i + 4 <= b; i += 4) Be(o, i, Le(d, i)); }
        static void Twos(byte[] d, byte[] o, int a, int b) { for (int i = a; i + 2 <= b; i += 2) { o[i] = d[i + 1]; o[i + 1] = d[i]; } }
        static void Head(byte[] d, byte[] o) { Fours(d, o, 0, 28); d.AsSpan(28, 36).CopyTo(o.AsSpan(28)); }

        static byte[] ConvertBuffer(byte[] d)
        {
            int len = checked((int)Le(d, 0x44)); uint kind = Le(d, 0x4c); const int at = 0xc0; if (len > d.Length - at) throw new InvalidDataException("a model's buffer is cut"); int end = at + len;
            var o = new byte[at + len + 15 & ~15]; Head(d, o); d.AsSpan(0x40, 4).CopyTo(o.AsSpan(0x40)); Fours(d, o, 0x44, at);
            switch (kind)
            {
                case 2 or 6: Twos(d, o, at, end); break;   // indices; places
                case 12: for (int i = at; i + 12 <= end; i += 12) { Twos(d, o, i, i + 8); d.AsSpan(i + 8, 4).CopyTo(o.AsSpan(i + 8)); } break;   // texture places and a colour
                case 8:   // directions: three signed bytes, packed as 11, 11 and 10 bits on the PS3
                    for (int i = at; i + 4 <= end; i += 4)
                    {
                        uint Q(int p, int n, uint mask) => (uint)Math.Clamp((int)Math.Floor((sbyte)d[i + p] / 127.0 * n + 0.5), -n, n) & mask;
                        Be(o, i, Q(2, 511, 0x3ff) << 22 | Q(1, 1023, 0x7ff) << 11 | Q(0, 1023, 0x7ff));
                    }
                    break;
                default: throw new InvalidDataException("a buffer of kind " + kind);
            }
            return o;
        }
        static byte[] ConvertModel(byte[] d)
        {
            if (d.Length != 368) throw new InvalidDataException("more than one mesh"); int k = 0x100; while (k < 0x160 && Le(d, k) != 0xffff) k += 4; if (k >= 0x160) throw new InvalidDataException("no end mark");
            var o = new byte[352]; Head(d, o); Fours(d, o, 0x40, k); Be(o, k, 0xffff0000); return o;
        }
        static byte[] ConvertMaterial(byte[] d)
        {
            var o = new byte[d.Length]; Head(d, o); Fours(d, o, 0x40, d.Length); int n = checked((int)Be(o, 0x50)); if (n > (d.Length - 0x60) / 32) throw new InvalidDataException("a material is cut");
            var rows = Enumerable.Range(0, n).Select(i => o.AsSpan(0x60 + 32 * i, 32).ToArray()).ToList(); int at = rows.FindIndex(r => Be(r, 0) == 0xeb98748f);
            if (at > 1) { var r = rows[at]; rows.RemoveAt(at); rows.Insert(1, r); }   // (the PS3 has this setting second)
            for (int i = 0; i < n; i++) rows[i].CopyTo(o, 0x60 + 32 * i); return o;
        }

        /// <summary>Adds the weapons' models, with their materials. Returns the pictures those use.</summary>
        HashSet<uint> Models()
        {
            var own = Ps3("GLOBAL-KART/MODELS.BIN"); var mine = Records(own, false); var v = Records(wad.Read("/global-kart/models.bin"), true);
            var materials = new List<byte[]>(); var known = new HashSet<uint>(); var list = new List<byte[]>(); var wanted = All.Select(w => w.Model.ToUpperInvariant()).Where(m => m is not ("" or "SECONDARYMISSILE")).ToHashSet();
            foreach (var r in v.Where(r => r.Type == Model && wanted.Contains(r.Name)))
                try
                {
                    int o = checked((int)(0xc0 + Le(r.D, 0xc0) + 0xc)); uint which = Le(r.D, o); var m = v.Find(x => x.Type == Material && x.Id == which) ?? throw new InvalidDataException("no material");
                    var model = ConvertModel(r.D); var buffers = ((int[])[0x20, 0x30, 0x40, 0x50]).Select(k => v.Find(x => x.Type == Buffer && x.Id == Le(r.D, o + k))).OfType<Rec>().Select(x => Record(Buffer, ConvertBuffer(x.D))).ToList();
                    if (known.Add(which)) materials.Add(ConvertMaterial(m.D));
                    list.AddRange(buffers); list.Add(Record(Model, model));
                }
                catch (InvalidDataException ex) { problems.Add($"{r.Name}: {ex.Message}"); }
            var tex = new HashSet<uint>(); foreach (var m in materials) for (int o = 0x60; o + 32 <= m.Length; o += 32) if (Be(m, o + 28) == 0x8b43fabf) tex.Add(Be(m, o + 24));
            int from = mine.First(r => r.Type != Material).At;   // materials come first
            Save("GLOBAL-KART/MODELS.BIN", [own[..from], .. materials.Select(m => Record(Material, m)), own[from..], .. list]);
            return tex;
        }
    }
}
