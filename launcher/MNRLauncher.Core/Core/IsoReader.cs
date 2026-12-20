// PORTED COPY (5.2c): case-sensitivity audit (PORTING_LAUNCHER.md 1.1). Differences from launcher/MNRLauncher/Core/IsoReader.cs are
// the lines marked "PORT:"; keep both in step until the cut-over.
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Threading;

namespace MNRLauncher.Core;

/// <summary>
/// Custom ISO 9660 / UDF parser for decrypted PS3 disc images.
///
/// Reads 2048-byte sectors starting from sector 16 (volume descriptors).
/// Prefers Joliet supplementary descriptors for full Unicode filenames; falls back to ISO 9660.
/// Supports multi-extent files (files >4 GB split across multiple directory records).
/// Images with no ISO 9660 volume at all (UDF only, as some tools make from a disc folder) are read through their UDF
/// file system: plain (type 1) partitions, 2048-byte blocks, UDF 1.02 to 2.01. UDF 2.50+ metadata partitions are not read.
///
/// Extract() validates the disc by checking EBOOT.BIN starts with "SCE" (rejects raw Redump dumps),
/// then copies PS3_GAME/, PS3_UPDATE/, and PS3_DISC.SFB to the destination folder.
/// </summary>
public sealed class IsoReader : IDisposable
{
    /// <summary>A file or directory entry from the ISO's directory records.</summary>
    /// <remarks>Lba -1: a sparse extent (reads as zeros). Inline: a small UDF file whose bytes live in its file entry.</remarks>
    public record Entry(string Path, bool IsDir, List<(long Lba, long Size)> Extents, byte[]? Inline = null)
    {
        /// <summary>Total size across all extents (multi-extent files). O(n) - computed each time.</summary>
        public long Size { get { if (Inline != null) return Inline.Length; long s = 0; foreach (var e in Extents) s += e.Size; return s; } }
    }

    readonly FileStream f;
    public List<Entry> Entries { get; } = new();

    /// <summary>Scans sectors 16-63 for ISO 9660 and Joliet volume descriptors, then walks the directory tree.</summary>
    public IsoReader(string path)
    {
        // 1 MB buffer for sector reads
        f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 20);
        byte[]? pvd = null, joliet = null;
        // ISO 9660 volume descriptors start at sector 16: type 1 = primary, type 2 = supplementary (Joliet)
        for (int s = 16; s < 64; s++)
        {
            var d = Sector(s);
            // Volume descriptor type must be "CD001" at offset 1
            if (d[1] != 'C' || d[2] != 'D' || d[3] != '0' || d[4] != '0' || d[5] != '1') break;
            // Type 1: Primary Volume Descriptor (ISO 9660 root path)
            if (d[0] == 1 && pvd == null) pvd = d;
            // Type 2: Supplementary Volume Descriptor (Joliet) - check magic \x25\x2F@/C/E
            else if (d[0] == 2 && d[88] == 0x25 && d[89] == 0x2F && (d[90] == 0x40 || d[90] == 0x43 || d[90] == 0x45)) joliet = d;
            // Type 255 = boot sector: end of descriptors
            else if (d[0] == 255) break;
        }
        if (joliet == null && pvd == null)
        {
            if (!IsUdf()) throw new InvalidDataException("This isn't a disc image (no ISO 9660 or UDF volume).");
            ReadUdf();
            return;
        }
        // Joliet preferred for full filenames; ISO 9660 is 8.3 format
        var vd = joliet ?? pvd!;
        // Start directory tree walk from root extent (stored in volume descriptor)
        Walk(BitConverter.ToUInt32(vd, 156 + 2), BitConverter.ToUInt32(vd, 156 + 10), "", joliet != null, 0);
    }

    // Read a single 2048-byte sector at the given logical block address
    byte[] Sector(long lba) { var b = new byte[2048]; f.Position = lba * 2048; f.ReadExactly(b); return b; }

    // Recursively walk a directory's data, parsing ISO 9660 directory records
    void Walk(long lba, long size, string dir, bool joliet, int depth)
    {
        if (depth > 32) return;
        var data = new byte[size]; f.Position = lba * 2048; f.ReadExactly(data);
        Entry? last = null;
        for (int p = 0; p < data.Length;)
        {
            int len = data[p];
            // Zero-length record = padding to next sector boundary
            if (len == 0) { p = (p / 2048 + 1) * 2048; continue; }
            long ext = BitConverter.ToUInt32(data, p + 2), sz = BitConverter.ToUInt32(data, p + 10);
            int flags = data[p + 25], nlen = data[p + 32];
            string name;
            // . and .. directory entries have name length 1 with content 0 or 1
            if (nlen == 1 && (data[p + 33] == 0 || data[p + 33] == 1)) name = "";
            else name = joliet ? Encoding.BigEndianUnicode.GetString(data, p + 33, nlen & ~1) : Encoding.ASCII.GetString(data, p + 33, nlen);
            // Strip ISO 9660 version suffixes (e.g., ";1")
            int semi = name.IndexOf(';'); if (semi >= 0) name = name[..semi];
            // ISO 9660 trailing dot convention
            if (!joliet && name.EndsWith('.')) name = name[..^1];
            p += len;
            if (name.Length == 0) continue;
            var path = dir.Length == 0 ? name : dir + "/" + name;
            bool isDir = (flags & 2) != 0;
            // Multi-extent file: same path, not a directory = additional extent of a large file
            if (last != null && last.Path == path && !isDir) { last.Extents.Add((ext, sz)); continue; }
            var e = new Entry(path, isDir, new List<(long, long)> { (ext, sz) });
            Entries.Add(e); last = e;
            if (isDir) Walk(ext, sz, path, joliet, depth + 1);
        }
    }

    /// <summary>Reads all extents of a file entry into a single byte array.</summary>
    public byte[] Read(Entry e)
    {
        if (e.Inline != null) return (byte[])e.Inline.Clone();
        var b = new byte[e.Size]; long o = 0;
        foreach (var (lba, sz) in e.Extents) { if (lba >= 0) { f.Position = lba * 2048; f.ReadExactly(b, (int)o, (int)sz); } o += sz; }
        return b;
    }

    /// <summary>
    /// Extracts PS3_GAME/, PS3_UPDATE/, and PS3_DISC.SFB from the disc image to the destination folder.
    /// Validates the disc by checking EBOOT.BIN starts with "SCE" (rejects raw/encrypted Redump dumps).
    /// Reports progress via (bytesDone, totalBytes) callback.
    /// </summary>
    public void Extract(string dest, Action<long, long>? progress, CancellationToken ct)
    {
        // Find EBOOT.BIN to validate disc type
        var eboot = Entries.Find(e => e.Path.Equals("PS3_GAME/USRDIR/EBOOT.BIN", StringComparison.OrdinalIgnoreCase))
                    ?? throw new InvalidDataException("No PS3_GAME/USRDIR/EBOOT.BIN on this disc image: is it a PS3 game?");
        f.Position = eboot.Extents[0].Lba * 2048; var head = new byte[4]; f.ReadExactly(head);
        if (head[0] != 'S' || head[1] != 'C' || head[2] != 'E')
            throw new InvalidDataException("This disc image is still encrypted (a raw Redump dump). Decrypt it first (for example with PS3Dec and the disc's key), or use a decrypted ISO or a game folder.");
        long total = 0, done = 0;
        var files = Entries.FindAll(e => !e.IsDir && Wanted(e.Path));
        foreach (var e in files) total += e.Size;
        var buf = new byte[1 << 20];
        foreach (var e in files)
        {
            ct.ThrowIfCancellationRequested();
            var target = System.IO.Path.GetFullPath(System.IO.Path.Combine(dest, e.Path.Replace('/', System.IO.Path.DirectorySeparatorChar)));
            // Path traversal check: prevent .. from escaping dest
            if (!PathCase.IsInside(target, dest)) continue;   // PORT: the file system's own comparison (Linux is case-sensitive)
            Directory.CreateDirectory(System.IO.Path.GetDirectoryName(target)!);
            using var o = new FileStream(target, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 20);
            if (e.Inline != null) { o.Write(e.Inline); done += e.Inline.Length; progress?.Invoke(done, total); continue; }
            foreach (var (lba, sz) in e.Extents)
            {
                if (lba >= 0) f.Position = lba * 2048;
                for (long left = sz; left > 0;)
                {
                    int n = (int)Math.Min(buf.Length, left);
                    if (lba < 0) Array.Clear(buf, 0, n);
                    else
                        try { f.ReadExactly(buf, 0, n); }
                        catch (EndOfStreamException ex)
                        { throw new IOException($"The disc image ends before {e.Path} does: the image file is incomplete. Download or rip it again.", ex); }
                        catch (IOException ex)
                        { throw new IOException($"Couldn't read {e.Path} from the disc image ({ex.Message}). The image file is damaged there: download or rip it again.", ex); }
                    o.Write(buf, 0, n);
                    left -= n; done += n; progress?.Invoke(done, total);
                }
            }
        }
    }

    // ---- UDF (ECMA-167 / OSTA UDF): images with no ISO 9660 volume
    int udfPart;   // the partition's first sector
    bool IsUdf()
    {
        for (int s = 16; s < 64; s++)
        {
            var d = Sector(s);
            if (d[1] == 'N' && d[2] == 'S' && d[3] == 'R' && d[4] == '0' && (d[5] == '2' || d[5] == '3')) return true;
            if (d[1] == 0 && d[2] == 0 && d[3] == 0) break;
        }
        return false;
    }
    static ushort Tag(byte[] d, int o = 0) => BitConverter.ToUInt16(d, o);
    void ReadUdf()
    {
        // the Anchor Volume Descriptor Pointer at sector 256 -> the main volume descriptor sequence
        var avdp = Sector(256);
        if (Tag(avdp) != 2) throw new InvalidDataException("This UDF disc image has no anchor at sector 256.");
        long vdsLen = BitConverter.ToUInt32(avdp, 16), vdsLoc = BitConverter.ToUInt32(avdp, 20);
        long partStart = -1; byte[]? lvd = null;
        for (long s = vdsLoc; s < vdsLoc + Math.Max(1, vdsLen / 2048); s++)
        {
            var d = Sector(s); var t = Tag(d);
            if (t == 5 && partStart < 0) partStart = BitConverter.ToUInt32(d, 188);   // partition descriptor
            else if (t == 6 && lvd == null) lvd = d;                                   // logical volume descriptor
            else if (t == 8 || t == 0) break;                                            // terminator
        }
        if (partStart < 0 || lvd == null) throw new InvalidDataException("This UDF disc image has no partition or logical volume.");
        if (BitConverter.ToUInt32(lvd, 212) != 2048) throw new InvalidDataException("This UDF disc image doesn't use 2048-byte blocks.");
        if (lvd[440] != 1) throw new InvalidDataException("This UDF disc image uses a newer UDF layout (2.50 or later) the launcher can't read. Use a standard ISO of the disc, or the game folder.");
        udfPart = (int)partStart;
        // the file set descriptor (long_ad at LVD offset 248) -> the root directory's ICB (long_ad at offset 400)
        var fsd = Block(BitConverter.ToUInt32(lvd, 252));
        if (Tag(fsd) != 256) throw new InvalidDataException("This UDF disc image has no file set descriptor.");
        UdfDir(BitConverter.ToUInt32(fsd, 404), "", 0);
    }
    byte[] Block(long lbn) => Sector(udfPart + lbn);
    // A file entry (tag 261) or extended file entry (tag 266): type, length, and where its bytes are
    (int Type, List<(long, long)> Extents, byte[]? Inline) FileEntry(long lbn)
    {
        var d = Block(lbn); var t = Tag(d);
        if (t != 261 && t != 266) throw new InvalidDataException($"Damaged UDF disc image (no file entry at block {lbn}).");
        int type = d[27], adType = BitConverter.ToUInt16(d, 34) & 7;
        long len = (long)BitConverter.ToUInt64(d, 56);
        int lea = (int)BitConverter.ToUInt32(d, t == 261 ? 168 : 208), lad = (int)BitConverter.ToUInt32(d, t == 261 ? 172 : 212);
        int at = (t == 261 ? 176 : 216) + lea;
        if (at + lad > d.Length) throw new InvalidDataException($"Damaged UDF disc image (file entry at block {lbn}).");
        if (adType == 3) { var inl = new byte[Math.Min(len, lad)]; Array.Copy(d, at, inl, 0, inl.Length); return (type, new(), inl); }
        var ext = new List<(long, long)>(); long left = len;
        for (int guard = 0; guard < 4096 && left > 0; guard++)
        {
            int step = adType == 0 ? 8 : adType == 1 ? 16 : throw new InvalidDataException("Unsupported UDF allocation descriptors (extended).");
            long next = -1;
            for (int p = at; p + step <= at + lad && left > 0; p += step)
            {
                uint raw = BitConverter.ToUInt32(d, p); long elen = raw & 0x3FFFFFFF; int kind = (int)(raw >> 30);
                long pos = BitConverter.ToUInt32(d, p + 4);
                if (elen == 0) { left = 0; break; }
                if (kind == 3) { next = pos; break; }   // the descriptors continue in an allocation extent descriptor
                long take = Math.Min(elen, left);
                ext.Add((kind == 0 ? udfPart + pos : -1, take)); left -= take;
            }
            if (next < 0) break;
            d = Block(next);
            if (Tag(d) != 258) throw new InvalidDataException($"Damaged UDF disc image (allocation extent at block {next}).");
            at = 24; lad = (int)BitConverter.ToUInt32(d, 20);
        }
        return (type, ext, null);
    }
    // A directory's file identifier descriptors (tag 257): one entry per child, recursing into directories
    void UdfDir(long icb, string dir, int depth)
    {
        if (depth > 32) return;
        var (_, ext, inl) = FileEntry(icb);
        var data = Read(new Entry(dir, true, ext, inl));
        for (int p = 0; p + 38 <= data.Length;)
        {
            if (Tag(data, p) != 257) break;
            int chars = data[p + 18], lfi = data[p + 19], liu = BitConverter.ToUInt16(data, p + 36);
            long child = BitConverter.ToUInt32(data, p + 24);
            int name0 = p + 38 + liu;
            string name = "";
            if (lfi > 1 && name0 + lfi <= data.Length)
                name = data[name0] == 16 ? Encoding.BigEndianUnicode.GetString(data, name0 + 1, (lfi - 1) & ~1)
                                         : Encoding.Latin1.GetString(data, name0 + 1, lfi - 1);
            p += (38 + liu + lfi + 3) & ~3;
            if ((chars & 8) != 0 || (chars & 4) != 0 || name.Length == 0) continue;   // parent, deleted
            var path = dir.Length == 0 ? name : dir + "/" + name;
            if ((chars & 2) != 0) { Entries.Add(new Entry(path, true, new())); UdfDir(child, path, depth + 1); }
            else { var (_, fe, fin) = FileEntry(child); Entries.Add(new Entry(path, false, fe, fin)); }
        }
    }

    /// <summary>True for the disc paths the launcher extracts (PS3_GAME, PS3_UPDATE and PS3_DISC.SFB).</summary>
    public static bool Wanted(string path) =>
        path.StartsWith("PS3_GAME/", StringComparison.OrdinalIgnoreCase) || path.StartsWith("PS3_UPDATE/", StringComparison.OrdinalIgnoreCase)
        || path.Equals("PS3_DISC.SFB", StringComparison.OrdinalIgnoreCase);

    /// <summary>Closes the disc image.</summary>
    public void Dispose() => f.Dispose();
}
