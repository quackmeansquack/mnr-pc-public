using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using Microsoft.Win32;

namespace MNRLauncher.Core.Platform.Windows;

/// <summary>Controllers through the Windows joystick API (winmm) and microphones through waveIn - what the game reads on
/// Windows (re/recomp/input.c, voice.c). Ported from the WPF launcher's Joystick.cs and PcSettings.Microphones.</summary>
[SupportedOSPlatform("windows")]
public sealed class WinmmDevices : IJoysticks, IMicrophones
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct JOYCAPSW
    {
        public ushort wMid, wPid;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string szPname;
        public uint wXmin, wXmax, wYmin, wYmax, wZmin, wZmax, wNumButtons, wPeriodMin, wPeriodMax, wRmin, wRmax, wUmin, wUmax, wVmin, wVmax, wCaps, wMaxAxes, wNumAxes, wMaxButtons;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string szRegKey;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string szOEMVxD;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct JOYINFOEX { public uint dwSize, dwFlags, dwXpos, dwYpos, dwZpos, dwRpos, dwUpos, dwVpos, dwButtons, dwButtonNumber, dwPOV, dwReserved1, dwReserved2; }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Ansi)]
    struct WaveInCaps { public ushort Mid, Pid; public uint DriverVersion; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Name; public uint Formats; public ushort Channels, Reserved; }

    // (DllImport rather than LibraryImport: these structs hold by-value strings, which only the runtime marshaller handles)
    [DllImport("winmm.dll")] static extern uint joyGetPosEx(uint id, ref JOYINFOEX info);
    [DllImport("winmm.dll", CharSet = CharSet.Unicode)] static extern uint joyGetDevCapsW(nuint id, out JOYCAPSW caps, uint size);
    [DllImport("winmm.dll")] static extern uint waveInGetNumDevs();
    [DllImport("winmm.dll", CharSet = CharSet.Ansi)] static extern uint waveInGetDevCapsA(nuint id, ref WaveInCaps caps, uint size);
    const uint JOY_RETURNALL = 0xFF;

    static readonly string[] AxisNames = { "X", "Y", "Z", "R", "U", "V" };
    List<JoystickInfo> last = new();

    public bool Available => true;
    public string? Problem => null;

    public IReadOnlyList<JoystickInfo> List()
    {
        var list = new List<JoystickInfo>();
        for (uint id = 0; id < 16; id++)
        {
            var st = new JOYINFOEX { dwSize = (uint)Marshal.SizeOf<JOYINFOEX>(), dwFlags = JOY_RETURNALL };
            if (joyGetPosEx(id, ref st) != 0) continue;
            if (joyGetDevCapsW(id, out var caps, (uint)Marshal.SizeOf<JOYCAPSW>()) != 0) continue;
            list.Add(new JoystickInfo((int)id, caps.wMid, caps.wPid, OemName(caps.wMid, caps.wPid) ?? caps.szPname,
                (int)Math.Min(caps.wNumAxes, 6), (int)caps.wNumButtons, (caps.wCaps & 0x10 /* JOYCAPS_HASPOV */) != 0 ? 1 : 0));
        }
        return last = list;
    }

    /// <summary>The device's real name ("Logitech G HUB G920 Driving Force Racing Wheel USB"): winmm itself reports a driver name.</summary>
    static string? OemName(ushort vid, ushort pid)
    {
        var key = $@"System\CurrentControlSet\Control\MediaProperties\PrivateProperties\Joystick\OEM\VID_{vid:X4}&PID_{pid:X4}";
        foreach (var root in new[] { Registry.CurrentUser, Registry.LocalMachine })
            try { if (root.OpenSubKey(key)?.GetValue("OEMName") is string s && s.Length > 0) return s; } catch (Exception) { }
        return null;
    }

    /// <summary>index is winmm's joystick id (JoystickInfo.Index).</summary>
    public bool Read(int index, JoystickState state)
    {
        var st = new JOYINFOEX { dwSize = (uint)Marshal.SizeOf<JOYINFOEX>(), dwFlags = JOY_RETURNALL };
        if (index < 0 || joyGetPosEx((uint)index, ref st) != 0) return false;
        state.AxisCount = 6;
        state.Axes[0] = st.dwXpos; state.Axes[1] = st.dwYpos; state.Axes[2] = st.dwZpos;
        state.Axes[3] = st.dwRpos; state.Axes[4] = st.dwUpos; state.Axes[5] = st.dwVpos;
        for (int a = 6; a < JoystickState.MaxAxes; a++) state.Axes[a] = 32768;
        state.Buttons = st.dwButtons;
        state.Pov = st.dwPOV;
        return true;
    }

    public string AxisName(int axis) => axis >= 0 && axis < AxisNames.Length ? AxisNames[axis] : (axis + 1).ToString();
    public void Release() { }
    public void Dispose() { }

    IReadOnlyList<string> IMicrophones.List()
    {
        var list = new List<string>();
        try
        {
            for (uint i = 0, n = waveInGetNumDevs(); i < n; i++)
            {
                var c = new WaveInCaps();
                if (waveInGetDevCapsA(i, ref c, (uint)Marshal.SizeOf<WaveInCaps>()) == 0) list.Add(c.Name);
            }
        }
        catch (Exception) { }
        return list;
    }
}
