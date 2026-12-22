using System.Globalization;
using System.Text.RegularExpressions;
using MNRLauncher.Core.Platform;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

/// <summary>Which graphics preset a new player starts with: the graphics chip the game will run on is sorted into
/// built-in or dedicated, and that decides the preset. Only <see cref="LoadSettings"/> applies it, and only when there is
/// no settings file yet; a chip it doesn't know leaves the normal defaults.</summary>
public static class GraphicsAuto
{
    /// <summary>What a chip is. Integrated: built into the processor (Low); IntegratedFast: the newer, quicker ones (Medium);
    /// Dedicated: a graphics card of its own (High); Unknown: leave the settings alone.</summary>
    public enum Kind { Unknown, Integrated, IntegratedFast, Dedicated }

    /// <summary>The preset picked, the chip it was picked for, and another dedicated card the game may not be using (or "").</summary>
    public sealed record Choice(GraphicsPresets.Preset Preset, string Chip, Kind Kind, string OtherCard);

    /// <summary>The settings at the launcher's start: the saved ones, untouched, or for a first run (no settings file) the
    /// defaults with the preset for this PC's graphics chip, saved at once.</summary>
    public static Settings LoadSettings()
    {
        bool firstRun = !File.Exists(Paths.SettingsFile);   // (a damaged file is still a player's file: not a first run)
        var s = Settings.Load();
        if (!firstRun) return s;
        try
        {
            if (Choose(Plat.Current.GraphicsAdapters(), Plat.Current.Os) is not { } c) return s;
            GraphicsPresets.Apply(s, c.Preset);
            s.AutoPreset = c.Preset.Name;
            s.AutoPresetReason = Reason(c);
            s.Save();
        }
        catch (Exception) { }   // the defaults do
        return s;
    }

    /// <summary>The preset for these chips, or null when the one the game will use isn't known.</summary>
    public static Choice? Choose(IReadOnlyList<GraphicsAdapter> adapters, OsKind os)
    {
        var known = adapters.Select(a => (chip: a, kind: Classify(a))).ToList();
        if (known.Count == 0) return null;
        // Windows: the game takes the system's first adapter (rsx_d3d.c), which on a laptop with two chips is usually the
        // built-in one. Vulkan (rsx_vk_dev.c) takes the first dedicated card.
        int used = os == OsKind.Windows ? 0 : known.FindIndex(k => k.kind == Kind.Dedicated);
        if (used < 0) used = Math.Max(0, known.FindIndex(k => k.kind != Kind.Unknown));
        var (chip, kind) = known[used];
        var name = kind switch { Kind.Integrated => "Low", Kind.IntegratedFast => "Medium", Kind.Dedicated => "High", _ => null };
        if (name == null) return null;
        var other = kind == Kind.Dedicated ? "" : known.Where(k => k.kind == Kind.Dedicated).Select(k => DisplayName(k.chip)).FirstOrDefault() ?? "";
        return new Choice(Array.Find(GraphicsPresets.All, p => p.Name == name)!, DisplayName(chip), kind, other);
    }

    /// <summary>The sentence the Graphics page shows under "Picked for this PC".</summary>
    public static string Reason(Choice c) =>
        c.Kind == Kind.Dedicated ? $"This PC has a graphics card of its own ({c.Chip})."
        : $"This PC's graphics chip ({c.Chip}) is built into the processor."
          + (c.OtherCard.Length > 0 ? $" It also has a graphics card ({c.OtherCard}): if the game runs on that, try High." : "");

    /// <summary>The chip's name without the (R) and (TM) marks.</summary>
    public static string DisplayName(GraphicsAdapter a)
    {
        var n = Regex.Replace(Regex.Replace(a.Name, @"\((R|TM|C)\)|[®™]", " ", RegexOptions.IgnoreCase), @"\s+", " ").Trim();
        if (n.Length > 0) return n;
        return a.VendorId switch { Intel => "Intel graphics", Amd => "AMD graphics", Nvidia => "NVIDIA graphics", _ => "unnamed" };
    }

    public const int Intel = 0x8086, Amd = 0x1002, Nvidia = 0x10DE, Qualcomm = 0x5143, QualcommAcpi = 0x4D4F4351, Apple = 0x106B;

    // AMD processors' own graphics by PCI device id: their names ("AMD Radeon(TM) Graphics") often don't say which one it is.
    static readonly HashSet<int> AmdFast = [0x163F, 0x1435, 0x1681, 0x15BF, 0x1900, 0x1901, 0x150E, 0x1586, 0x1114];   // Steam Deck (2), 680M, 780M (3), 890M, 8060S, 860M
    static readonly HashSet<int> AmdSlow = [0x15DD, 0x15D8, 0x1636, 0x1638, 0x164C, 0x15E7, 0x15C8, 0x164E, 0x1506, 0x13C0, 0x9874, 0x98E4];   // Vega (6), 740M, Ryzen 7000 desktop, 610M, Ryzen 9000 desktop, Carrizo, Stoney

    /// <summary>Sorts a chip by its maker, PCI device id, name and own memory.</summary>
    public static Kind Classify(GraphicsAdapter a)
    {
        var n = DisplayName(a);
        bool Has(string pattern) => Regex.IsMatch(n, pattern, RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        int vendor = a.VendorId != 0 ? a.VendorId
            : Has("NVIDIA|GeForce|Quadro") ? Nvidia : Has(@"\bAMD\b|\bATI\b|Radeon") ? Amd : Has(@"\bIntel\b") ? Intel : Has("Adreno") ? Qualcomm : Has(@"^Apple\b") ? Apple : 0;
        switch (vendor)
        {
            case Nvidia: return Kind.Dedicated;
            case Apple: return Kind.IntegratedFast;
            case Qualcomm or QualcommAcpi: return Kind.Integrated;
            case Intel:
                if (Has(@"\bU?HD Graphics|\bIris\b")) return Kind.Integrated;
                // "Arc" is on both: Arc Graphics, 130T, 140V, B390 are in the processor; A370M, A770, B580, Pro B50 are cards.
                // The system's own answer (its place on the PCI bus, or its own memory) goes before the name.
                bool? card = a.OnBoard ? false : a.DedicatedMemory is >= 0 and < (1L << 30) ? false : a.DedicatedMemory >= (5L << 29) ? true : null;
                card ??= Has(@"\bArc (Pro )?(A\d{2,3}M?|B[4-9]\d{1,2}M?)\b");
                return card.Value ? Kind.Dedicated : Has(@"\bArc\b") ? Kind.IntegratedFast : Kind.Integrated;
            case Amd:
                if (AmdFast.Contains(a.DeviceId)) return Kind.IntegratedFast;
                if (AmdSlow.Contains(a.DeviceId)) return Kind.Integrated;
                if (Has(@"Custom GPU")) return Kind.IntegratedFast;   // the Steam Deck on Windows
                if (Has(@"\bRadeon 610M\b")) return Kind.Integrated;
                if (Has(@"\bRadeon ([678]\d0M|80[4-6]0S)\b")) return Kind.IntegratedFast;
                if (Has(@"\bRadeon (RX )?Vega ([3-9]|1[01])\b|\bRadeon (R[2-9] )?Graphics\b|\bRadeon HD \d{4}[DG]\b") || a.OnBoard) return Kind.Integrated;
                return Has(@"\bRX\b|\bRadeon (Pro|VII|HD|R[5-9]|5\d\d|6\d\d)\b|\bFire(Pro|GL)\b") ? Kind.Dedicated : Kind.Unknown;
            default: return a.OnBoard ? Kind.Integrated : Kind.Unknown;   // (virtual machines, remote desktops, basic display drivers)
        }
    }

    // ------------------------------------------------------------------------------------------------ reading what systems say
    /// <summary>The chips under a Linux /sys/class/drm (cardN entries). The names come from the system's PCI id list, when it has one.</summary>
    public static List<GraphicsAdapter> FromSysfs(string drm, params string[] pciIds)
    {
        var list = new List<GraphicsAdapter>();
        if (!Directory.Exists(drm)) return list;
        foreach (var card in Directory.GetFileSystemEntries(drm, "card*").Where(c => Regex.IsMatch(Path.GetFileName(c), @"^card\d+$")).OrderBy(c => c.Length).ThenBy(c => c, StringComparer.Ordinal))
        {
            var dev = Path.Combine(card, "device");
            string Read(string file) { try { return File.ReadAllText(Path.Combine(dev, file)).Trim(); } catch (Exception) { return ""; } }
            var uevent = Read("uevent").Split('\n').Select(l => l.Split('=', 2)).Where(p => p.Length == 2).GroupBy(p => p[0]).ToDictionary(g => g.Key, g => g.First()[1].Trim());
            int vendor = Hex(Read("vendor")), device = Hex(Read("device"));
            if (vendor == 0)
            {   // not on a PCI bus: the graphics of an ARM processor, known by its driver
                var name = uevent.GetValueOrDefault("DRIVER") switch
                {
                    "msm" or "msm_dpu" or "adreno" or "msm-mdss" => "Qualcomm Adreno", "panfrost" or "panthor" or "lima" => "ARM Mali", "v3d" or "vc4-drm" or "vc4" => "Broadcom VideoCore",
                    "asahi" => "Apple graphics", _ => "",
                };
                if (name.Length > 0 && !list.Any(x => x.Name == name)) list.Add(new GraphicsAdapter(name, 0, 0, -1, true));
                continue;
            }
            long memory = long.TryParse(Read("mem_info_vram_total"), NumberStyles.None, CultureInfo.InvariantCulture, out var m) ? m : -1;
            // Intel's built-in graphics are always PCI device 00:02.0
            bool onBoard = vendor == Intel && uevent.GetValueOrDefault("PCI_SLOT_NAME", "").EndsWith(":00:02.0", StringComparison.Ordinal);
            if (vendor == Amd && !onBoard)
                try
                {   // amdgpu's gpu_metrics table: major version 1 is a card's, 2 and up a processor's
                    using var f = File.OpenRead(Path.Combine(dev, "gpu_metrics"));
                    var head = new byte[4];
                    onBoard = f.ReadAtLeast(head, 4, false) == 4 && head[2] >= 2;
                }
                catch (Exception) { }
            list.Add(new GraphicsAdapter(PciName(pciIds, vendor, device), vendor, device, memory, onBoard));
        }
        return list;
    }

    static int Hex(string s) => int.TryParse(s.StartsWith("0x", StringComparison.OrdinalIgnoreCase) ? s[2..] : s, NumberStyles.AllowHexSpecifier, CultureInfo.InvariantCulture, out var v) ? v : 0;

    /// <summary>A chip's name in the first pci.ids file there is: "Intel Arc Graphics" out of "Meteor Lake-P [Intel Arc Graphics]"; "" when not found.</summary>
    static string PciName(string[] files, int vendor, int device)
    {
        var maker = vendor switch { Intel => "Intel", Amd => "AMD", Nvidia => "NVIDIA", _ => "" };
        try
        {
            var file = files.FirstOrDefault(File.Exists);
            if (file == null || maker.Length == 0) return "";
            string v = vendor.ToString("x4"), d = "\t" + device.ToString("x4"); bool inside = false;
            foreach (var line in File.ReadLines(file))
            {
                if (line.Length == 0 || line[0] == '#') continue;
                if (line[0] != '\t') { if (inside) break; inside = line.StartsWith(v, StringComparison.OrdinalIgnoreCase); continue; }
                if (!inside || !line.StartsWith(d, StringComparison.OrdinalIgnoreCase)) continue;
                var name = line[d.Length..].Trim();
                int open = name.LastIndexOf('['), close = name.LastIndexOf(']');
                if (open >= 0 && close > open) name = name[(open + 1)..close];
                return name.StartsWith(maker, StringComparison.OrdinalIgnoreCase) ? name : maker + " " + name;
            }
        }
        catch (Exception) { }
        return "";
    }

    /// <summary>The chips in macOS's "system_profiler SPDisplaysDataType" (Intel Macs, which may have two).</summary>
    public static List<GraphicsAdapter> FromSystemProfiler(string text) =>
        text.Split('\n').Select(l => l.Trim()).Where(l => l.StartsWith("Chipset Model:", StringComparison.Ordinal))
            .Select(l => new GraphicsAdapter(l["Chipset Model:".Length..].Trim())).ToList();
}
