using System.Globalization;
using MNRLauncher.Core.Platform;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

/// <summary>One PS3 control bound to a controller's axis, button or hat direction.</summary>
public class Binding
{
    public int Player { get; set; } = 1;          // split screen: 1-4 (written "p2:cross" in controls.cfg for players 2-4)
    public string Control { get; set; } = "";
    public string Device { get; set; } = "";      // "046D:C262" (USB vendor:product); "054C:09CC/2": the second connected one of that model
    public string Kind { get; set; } = "axis";    // axis, button, pov; key (the keyboard: Index is the Windows virtual key code, on every OS)
    public bool IsKey => Kind == "key";
    public int Index { get; set; }
    public bool Invert { get; set; }
    public double Deadzone { get; set; }
    public double Low { get; set; }
    public double High { get; set; } = 65535;

    /// <summary>Describes this binding in human-readable form, resolving the device name from the connected devices list
    /// (Platform.Current.Joysticks.List()). <paramref name="axisName"/> names axis numbers as the page shows them ("X".."V"
    /// on Windows, "1", "2"... on Linux); the default is Platform.Current.Joysticks.AxisName.</summary>
    public string Describe(IEnumerable<JoystickInfo> devices, Func<int, string>? axisName = null)
    {
        if (IsKey) return ControlMap.KeyName(Index);
        axisName ??= Plat.Current.Joysticks.AxisName;
        var dev = ControlMap.DeviceFor(Device, devices);
        var (_, nth) = ControlMap.SplitDevice(Device);
        var name = dev == null ? Device + " (not connected)" : nth > 1 ? $"{dev.Name} #{nth}" : dev.Name;
        var src = Kind switch
        {
            "axis" => $"axis {axisName(Math.Max(Index, 0))}" + (Low > High ? " (reversed)" : "") + (Invert ? " inverted" : ""),
            "button" => $"button {Index + 1}",
            _ => "hat " + new[] { "up", "right", "down", "left" }[Math.Clamp(Index, 0, 3)],
        };
        return $"{src}  ·  {name}";
    }
}

/// <summary>The PS3 controls a device can drive, with their names in the launcher.</summary>
public record ControlDef(string Id, string Name, bool Axis, string Group);

/// <summary>Bindings for wheels, pedals and other controllers; saved to MNR/launcher/data/controls.cfg, which the game
/// reads through MNR_INPUT_CONFIG (format in re/recomp/input.c, read by input.c on Windows and input_sdl.c on Linux).
/// Keys are Windows virtual key codes on both systems; a wheel's axis numbers are the back-end's (winmm X..V on Windows,
/// SDL axis numbers on Linux), so a controls.cfg doesn't carry wheel axes from one OS to the other.</summary>
public static class ControlMap
{
    public static string File => Path.Combine(Paths.LauncherData, "controls.cfg");

    /// <summary>The complete list of PS3 controls the game uses, with launcher display names and grouping.</summary>
    public static readonly ControlDef[] Controls =
    {
        new("lx", "Steering (left stick left/right)", true, "Driving"),
        new("r2", "Accelerate (R2)", true, "Driving"),
        new("l2", "L2", true, "Driving"),
        new("r1", "R1", false, "Driving"),
        new("ly", "Left stick up/down", true, "Driving"),
        new("square", "Square", false, "Buttons"),
        new("cross", "Cross", false, "Buttons"),
        new("circle", "Circle", false, "Buttons"),
        new("triangle", "Triangle", false, "Buttons"),
        new("l1", "L1", false, "Buttons"),
        new("start", "Start", false, "Buttons"),
        new("select", "Select", false, "Buttons"),
        new("up", "D-pad up", false, "Buttons"),
        new("down", "D-pad down", false, "Buttons"),
        new("left", "D-pad left", false, "Buttons"),
        new("right", "D-pad right", false, "Buttons"),
        new("l3", "L3 (left stick click)", false, "Buttons"),
        new("r3", "R3 (right stick click: players and friends list)", false, "Buttons"),
        new("rx", "Right stick left/right", true, "Buttons"),
        new("ry", "Right stick up/down", true, "Buttons"),
    };

    /// <summary>The controls the keyboard page lists, with the keys they have until the player changes them (the game's
    /// built-in layout, host.c). The d-pad also steers and moves through menus.</summary>
    public static readonly (string Id, string Name, int[] Keys)[] KeyControls =
    {
        ("left", "Steer left (D-pad left)", new[] { 0x25 }),
        ("right", "Steer right (D-pad right)", new[] { 0x27 }),
        ("up", "D-pad up", new[] { 0x26 }),
        ("down", "D-pad down", new[] { 0x28 }),
        ("r2", "Accelerate (R2)", new[] { (int)'2' }),
        ("l2", "Brake / reverse (L2)", new[] { (int)'1' }),
        ("cross", "Cross", new[] { (int)'Z', 0x20 }),
        ("circle", "Circle", new[] { (int)'X' }),
        ("square", "Square", new[] { (int)'A' }),
        ("triangle", "Triangle", new[] { (int)'S' }),
        ("l1", "L1", new[] { (int)'Q' }),
        ("r1", "R1", new[] { (int)'W' }),
        ("start", "Start", new[] { 0x0D }),
        ("select", "Select", new[] { 0x08 }),
        ("l3", "L3 (left stick click)", System.Array.Empty<int>()),
        ("r3", "R3 (players and friends list)", System.Array.Empty<int>()),
        ("rx-", "Right stick left", System.Array.Empty<int>()),
        ("rx+", "Right stick right", System.Array.Empty<int>()),
        ("ry-", "Right stick up", System.Array.Empty<int>()),
        ("ry+", "Right stick down", System.Array.Empty<int>()),
        ("cam_toggle", "Free camera: on / off", new[] { 0x75 }),
        ("cam_fwd", "Free camera: forward", new[] { (int)'I' }),
        ("cam_back", "Free camera: back", new[] { (int)'K' }),
        ("cam_left", "Free camera: left", new[] { (int)'J' }),
        ("cam_right", "Free camera: right", new[] { (int)'L' }),
        ("cam_up", "Free camera: up", new[] { (int)'O' }),
        ("cam_down", "Free camera: down", new[] { (int)'U' }),
        ("cam_turn_left", "Free camera: turn left", new[] { (int)'F' }),
        ("cam_turn_right", "Free camera: turn right", new[] { (int)'H' }),
        ("cam_tilt_up", "Free camera: tilt up", new[] { (int)'R' }),
        ("cam_tilt_down", "Free camera: tilt down", new[] { (int)'V' }),
        ("cam_fast", "Free camera: faster (hold)", new[] { 0x10 }),
        ("photo_shot", "Save a full-resolution picture (PNG, photos folder)", new[] { 0x7B }),
    };

    /// <summary>The keyboard bindings a new setup starts with (player 1's; players 2-4 start with no keys).</summary>
    public static List<Binding> DefaultKeys() =>
        KeyControls.SelectMany(c => c.Keys.Select(k => new Binding { Control = c.Id, Device = "keyboard", Kind = "key", Index = k })).ToList();

    /// <summary>Split screen players.</summary>
    public const int Players = 4;

    /// <summary>The keyboard controls players 2-4 can have (the pad's; the free camera and photo keys are player 1's).</summary>
    public static IEnumerable<(string Id, string Name, int[] Keys)> KeyControlsFor(int player) =>
        player <= 1 ? KeyControls : KeyControls.Where(c => !c.Id.StartsWith("cam_") && !c.Id.StartsWith("photo_"));

    /// <summary>Where a player's pad comes from (option player&lt;n&gt;, read by re/recomp/input.c): "auto" (the next free Xbox
    /// controller), "xpad1".."xpad4" (that one), "own" (only the keys and controllers bound to that player), "off".</summary>
    public static readonly (string Id, string Name)[] Sources =
    {
        ("auto", "Automatic (next free Xbox controller)"),
        ("xpad1", "Xbox controller 1"), ("xpad2", "Xbox controller 2"), ("xpad3", "Xbox controller 3"), ("xpad4", "Xbox controller 4"),
        ("own", "Only the keys and controllers bound below"),
        ("off", "Nobody (off)"),
    };

    /// <summary>"054C:09CC/2" -> ("054C:09CC", 2); without "/n" the ordinal is 1.</summary>
    public static (string Key, int Nth) SplitDevice(string device)
    {
        int i = device.IndexOf('/');
        if (i < 0) return (device, 1);
        return (device[..i], int.TryParse(device[(i + 1)..], out var n) && n > 0 ? n : 1);
    }

    /// <summary>The connected device a binding's Device names: the nth one of that VID:PID, in the order the devices are
    /// listed (the game counts them the same way).</summary>
    public static JoystickInfo? DeviceFor(string device, IEnumerable<JoystickInfo> devices)
    {
        var (key, nth) = SplitDevice(device);
        return devices.Where(d => d.Key.Equals(key, StringComparison.OrdinalIgnoreCase)).OrderBy(d => d.Index).Skip(nth - 1).FirstOrDefault();
    }

    /// <summary>What a binding stores for a device: its VID:PID, with "/n" when another connected device has the same one.</summary>
    public static string DeviceKey(JoystickInfo d, IEnumerable<JoystickInfo> devices)
    {
        var same = devices.Where(x => x.Key.Equals(d.Key, StringComparison.OrdinalIgnoreCase)).OrderBy(x => x.Index).ToList();
        int nth = same.FindIndex(x => x.Index == d.Index) + 1;
        return nth > 1 ? $"{d.Key}/{nth}" : d.Key;
    }

    /// <summary>A key's name from its Windows virtual key code (VirtualKeys.Name).</summary>
    public static string KeyName(int vk) => VirtualKeys.Name(vk);

    /// <summary>True once the Controls page has saved anything: the game then reads the file.</summary>
    public static bool Saved => System.IO.File.Exists(File);

    /// <summary>
    /// Wheel configuration options passed to the game's input system: rotation degrees, steering lock/boost,
    /// force feedback on/off, centring spring, and damper. All values match re/recomp/input.c.
    /// </summary>
    public class WheelOptions
    {
        public double WheelDegrees { get; set; } = 900;   // the wheel's rotation, as set in its driver (G HUB: 900 for a G920)
        public double SteerLock { get; set; } = 270;      // rotation that gives full lock in the game
        public double SteerBoost { get; set; } = 15;      // % of steering as soon as the wheel leaves the centre
        public bool ForceFeedback { get; set; }
        public double Spring { get; set; } = 35;          // centring spring 0-100
        public double Damper { get; set; } = 20;          // damper 0-100
        /// <summary>Each player's pad source (Sources ids), players 1-4.</summary>
        public string[] PlayerSource { get; set; } = { "auto", "auto", "auto", "auto" };
    }

    /// <summary>
    /// Parses controls.cfg for wheel option values (wheel_degrees, steer_lock, steer_boost, ffb, ffb_spring, ffb_damper).
    /// Returns a new WheelOptions with defaults if the file doesn't exist.
    /// </summary>
    public static WheelOptions LoadOptions()
    {
        var o = new WheelOptions();
        if (!System.IO.File.Exists(File)) return o;
        foreach (var raw in System.IO.File.ReadAllLines(File))
        {
            var f = raw.Split('#')[0].Split('|').Select(x => x.Trim()).ToArray();
            if (f.Length >= 3 && f[0] == "option" && f[1].Length == 7 && f[1].StartsWith("player") && f[1][6] is >= '1' and <= '4')
            { if (Sources.Any(s => s.Id == f[2])) o.PlayerSource[f[1][6] - '1'] = f[2]; continue; }
            if (f.Length < 3 || f[0] != "option" || !double.TryParse(f[2], NumberStyles.Float, CultureInfo.InvariantCulture, out var v)) continue;
            switch (f[1])
            {
                case "wheel_degrees": o.WheelDegrees = v; break;
                case "steer_lock": o.SteerLock = v > 0 ? v : 270; break;   // 0 (the whole wheel) was far too slow on a 900° wheel
                case "steer_boost": o.SteerBoost = v; break;
                case "ffb": o.ForceFeedback = v > 0; break;
                case "ffb_spring": o.Spring = v; break;
                case "ffb_damper": o.Damper = v; break;
            }
        }
        return o;
    }

    /// <summary>
    /// Parses controls.cfg for binding lines (control | device | kind | index | invert | deadzone | low | high).
    /// Skips "option" lines and comments. Returns the list of parsed bindings.
    /// </summary>
    public static List<Binding> Load()
    {
        var list = new List<Binding>();
        if (!System.IO.File.Exists(File)) return DefaultKeys();
        bool keys = false;   // a file from before the keyboard page has no keyboard layout: the built-in one
        foreach (var raw in System.IO.File.ReadAllLines(File))
        {
            var line = raw.Split('#')[0];
            var f = line.Split('|').Select(x => x.Trim()).ToArray();
            if (f.Length >= 3 && f[0] == "option" && f[1] == "keys") keys = f[2] != "0";
            if (f.Length < 4 || f[0] == "option") continue;
            double D(int i, double def) => f.Length > i && double.TryParse(f[i], NumberStyles.Float, CultureInfo.InvariantCulture, out var v) ? v : def;
            int player = 1; var control = f[0];
            if (control.Length > 3 && control[0] == 'p' && control[1] is >= '1' and <= '4' && control[2] == ':') { player = control[1] - '0'; control = control[3..]; }
            list.Add(new Binding
            {
                Player = player, Control = control, Device = f[1], Kind = f[2], Index = int.TryParse(f[3], out var ix) ? ix : 0,
                Invert = f.Length > 4 && f[4] == "1", Deadzone = D(5, 0), Low = D(6, 0), High = D(7, 65535),
            });
        }
        if (!keys) { list.RemoveAll(b => b.IsKey && b.Player == 1); list.AddRange(DefaultKeys()); }
        else foreach (var group in new[] { "cam_", "photo_" })   // saved before the free camera / photo keys existed: their defaults
            if (!list.Any(b => b.IsKey && b.Player == 1 && b.Control.StartsWith(group)))
                list.AddRange(DefaultKeys().Where(b => b.Control.StartsWith(group) && !list.Any(x => x.IsKey && x.Player == 1 && x.Index == b.Index)));
        return list;
    }

    /// <summary>Saves all bindings with the current wheel options.</summary>
    public static void Save(List<Binding> list) => Save(list, LoadOptions());

    /// <summary>
    /// Writes all bindings and wheel options to controls.cfg. Format matches re/recomp/input.c.
    /// </summary>
    public static void Save(List<Binding> list, WheelOptions o)
    {
        Directory.CreateDirectory(Paths.LauncherData);
        var lines = new List<string> { "# control | device | kind | index | invert | deadzone | low | high   (written by the launcher; see re/recomp/input.c)" };
        lines.AddRange(list.OrderBy(b => b.Player).Select(b => string.Join(" | ", b.Player > 1 ? $"p{b.Player}:{b.Control}" : b.Control, b.Device, b.Kind, b.Index, b.Invert ? 1 : 0,
            b.Deadzone.ToString("0.###", CultureInfo.InvariantCulture), b.Low.ToString("0", CultureInfo.InvariantCulture), b.High.ToString("0", CultureInfo.InvariantCulture))));
        string N(double v) => v.ToString("0.##", CultureInfo.InvariantCulture);
        lines.Add("option | keys | 1");   // the keyboard layout is this file's "keyboard | key" lines (Windows virtual key codes, on every OS)
        lines.Add($"option | wheel_degrees | {N(o.WheelDegrees)}");
        lines.Add($"option | steer_lock | {N(o.SteerLock)}");
        lines.Add($"option | steer_boost | {N(o.SteerBoost)}");
        lines.Add($"option | ffb | {(o.ForceFeedback ? 1 : 0)}");
        lines.Add($"option | ffb_spring | {N(o.Spring)}");
        lines.Add($"option | ffb_damper | {N(o.Damper)}");
        for (int p = 0; p < Players; p++)   // split screen: where each player's pad comes from
            lines.Add($"option | player{p + 1} | {(p < o.PlayerSource.Length && Sources.Any(s => s.Id == o.PlayerSource[p]) ? o.PlayerSource[p] : "auto")}");
        System.IO.File.WriteAllLines(File, lines);
    }
}
