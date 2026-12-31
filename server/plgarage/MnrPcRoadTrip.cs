using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;

namespace GameServer.Controllers.MnrPc
{
    /// <summary>What needs the player's own Road Trip files (the launcher adds them to the game): Road Trip's thirty race tracks,
    /// which are never on this server, and shared tracks with Road Trip's landmarks. A shared track is looked at when it is
    /// uploaded; the ids of those with landmarks are kept in mnrpc.roadtrip.json beside the app.</summary>
    public static class MnrPcRoadTrip
    {
        public const int First = 0x200, Last = 0x21D;
        public static bool IsTrack(int id) => id >= First && id <= Last;
        static string StateFile => Path.Combine(AppContext.BaseDirectory, "mnrpc.roadtrip.json");
        static readonly object Lock = new();
        static HashSet<int> shared;
        static HashSet<int> Shared
        {
            get
            {
                if (shared != null) return shared;
                try { if (File.Exists(StateFile)) shared = JsonSerializer.Deserialize<HashSet<int>>(File.ReadAllText(StateFile)); }
                catch (Exception e) { Console.WriteLine($"[mnrpc roadtrip] can't read the list: {e.Message}"); }
                return shared ??= new();
            }
        }

        public static bool Needs(int id) { if (IsTrack(id)) return true; lock (Lock) return Shared.Contains(id); }

        /// <summary>A track was uploaded, or uploaded again.</summary>
        public static void Uploaded(int id, Stream data)
        {
            try
            {
                using var m = new MemoryStream();
                using (data) data.CopyTo(m);
                bool has = HasLandmarks(m.GetBuffer().AsSpan(0, (int)m.Length));
                lock (Lock)
                {
                    if (!(has ? Shared.Add(id) : Shared.Remove(id))) return;
                    File.WriteAllText(StateFile, JsonSerializer.Serialize(Shared));
                }
                Console.WriteLine($"[mnrpc roadtrip] track {id} {(has ? "has Road Trip's landmarks" : "has no landmarks any more")}");
            }
            catch (Exception e) { Console.WriteLine($"[mnrpc roadtrip] can't look at track {id}: {e.Message}"); }
        }

        static readonly HashSet<uint> Landmarks = new[] { "ARC_Alamo", "ARC_BasilsCathedral", "ARC_BigBen", "ARC_Colosseum", "ARC_ElCastilloChichenItza", "ARC_HimejiCastle", "ARC_PyramidGiza",
            "ARC_SpaceNeedle", "ARC_SydneyOperaHouse", "ARC_TajMahal", "ARC_TowerPisa", "ARC_WhiteHouse", "PROP_EasterIslandMoai", "PROP_Sphinx", "PROP_StatueLiberty" }.Select(n => "Explorer_" + n)
            .Concat(new[] { "Pirate_ARC_Blacksmith_Pirate", "Medieval_ARC_Blacksmith_Medieval" }).Select(n => NameId((n + "_CHUNK").ToUpperInvariant())).ToHashSet();

        /// <summary>The game's number for a name: CRC-32 from the top bit down (04C11DB7, starts with all ones, not turned round at the end).</summary>
        static uint NameId(string s)
        {
            uint c = uint.MaxValue;
            foreach (byte b in Encoding.ASCII.GetBytes(s)) { c ^= (uint)b << 24; for (int i = 0; i < 8; i++) c = (c & 0x80000000) != 0 ? c << 1 ^ 0x04C11DB7 : c << 1; }
            return c;
        }

        /// <summary>A prop's record in a track has the kind of record at 24, and which part of the track studio it is at 132.</summary>
        public static bool HasLandmarks(ReadOnlySpan<byte> file)
        {
            int at = file.Length > 12 && file[..3].SequenceEqual("CTH"u8) ? 12 : 0;
            if (file.Length < at + 0x40 || !file.Slice(at, 4).SequenceEqual("QCMP"u8)) return false;
            var d = Unpack(file[at..]);
            for (int i = 0; i + 112 <= d.Length; i += 4)
                if (BinaryPrimitives.ReadUInt32BigEndian(d.AsSpan(i)) == 0x7d3e393b && Landmarks.Contains(BinaryPrimitives.ReadUInt32BigEndian(d.AsSpan(i + 108)))) return true;
            return false;
        }

        static byte[] Unpack(ReadOnlySpan<byte> b)
        {
            long size = BinaryPrimitives.ReadInt64BigEndian(b[0x18..]);
            int i = BinaryPrimitives.ReadInt32BigEndian(b[8..]), p = 0, h = 0;
            if (size < 0 || size > 64 << 20 || i < 0) throw new InvalidDataException("not a track's size");
            var o = new byte[size];
            Span<int> lengths = stackalloc int[32], backs = stackalloc int[32]; lengths.Clear(); backs.Clear();
            while (i < b.Length && p < o.Length)
            {
                int c = b[i++];
                if (c < 32) { int e = Math.Min(Math.Min(c + 1, o.Length - p), b.Length - i); b.Slice(i, e).CopyTo(o.AsSpan(p)); p += e; i += e; if (e < c + 1) break; continue; }
                int l = c >> 5, f;
                if (l == 1) { l = lengths[c & 31]; f = backs[c & 31]; }
                else { if (i + 2 > b.Length) break; f = (c & 31) << 8 | b[i++]; if (l == 7) l = b[i++]; l++; lengths[h] = l; backs[h] = f; h = h + 1 & 31; }
                if (f < 1 || f > p) break;
                for (int e = Math.Min(p + l, o.Length); p < e; p++) o[p] = o[p - f];
            }
            return o;
        }
    }
}
