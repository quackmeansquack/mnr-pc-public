using System.Runtime.InteropServices;
using System.Runtime.Versioning;

namespace MNRLauncher.Core.Platform.Linux;

/// <summary>Controllers and microphones through SDL3, the library the game itself uses on Linux (input_sdl.c,
/// voice_sdl.c), loaded at run time from libSDL3.so.0 - so the launcher lists exactly the devices, names, order and axis
/// numbers the game will see. The ~20 functions are bound by hand (function pointers from NativeLibrary.GetExport);
/// no SDL binding package, no SDL copy shipped with the launcher.
///
/// Joysticks: SDL_INIT_GAMEPAD (as the game) with SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS; every listed joystick is
/// opened so it can be read; SDL_UpdateJoysticks() before reading (no event loop - SDL has no window here). Values are
/// converted as input_sdl.c does: axis + 32768, buttons to a bit mask, the first hat to winmm's POV.
/// Microphones: SDL_INIT_AUDIO only while listing (then quit again, so the launcher holds no audio connection).
/// Haptics are never opened: the game owns force feedback.
///
/// The launcher may keep joysticks open while the game runs: Linux evdev allows several readers, and the game opens
/// its own. Release() closes them when the Controls page goes away.</summary>
[UnsupportedOSPlatform("windows")]
public sealed unsafe class Sdl3Devices : IJoysticks, IMicrophones
{
    const uint SDL_INIT_AUDIO = 0x10, SDL_INIT_GAMEPAD = 0x2000;

    readonly nint lib;
    readonly delegate* unmanaged<byte*, byte*, byte> SDL_SetHint;
    readonly delegate* unmanaged<uint, byte> SDL_InitSubSystem;
    readonly delegate* unmanaged<uint, void> SDL_QuitSubSystem;
    readonly delegate* unmanaged<byte*> SDL_GetError;
    readonly delegate* unmanaged<void*, void> SDL_free;
    readonly delegate* unmanaged<int*, uint*> SDL_GetJoysticks;
    readonly delegate* unmanaged<uint, byte*> SDL_GetJoystickNameForID;
    readonly delegate* unmanaged<uint, ushort> SDL_GetJoystickVendorForID, SDL_GetJoystickProductForID;
    readonly delegate* unmanaged<uint, nint> SDL_OpenJoystick;
    readonly delegate* unmanaged<nint, void> SDL_CloseJoystick;
    readonly delegate* unmanaged<nint, int> SDL_GetNumJoystickAxes, SDL_GetNumJoystickButtons, SDL_GetNumJoystickHats;
    readonly delegate* unmanaged<nint, int, short> SDL_GetJoystickAxis;
    readonly delegate* unmanaged<nint, int, byte> SDL_GetJoystickButton, SDL_GetJoystickHat;
    readonly delegate* unmanaged<void> SDL_UpdateJoysticks;
    readonly delegate* unmanaged<int*, uint*> SDL_GetAudioRecordingDevices;
    readonly delegate* unmanaged<uint, byte*> SDL_GetAudioDeviceName;

    bool joyInit;
    readonly List<(uint id, nint handle, JoystickInfo info)> open = new();

    public bool Available => lib != 0;
    public string? Problem { get; private set; }

    public Sdl3Devices()
    {
        var names = OperatingSystem.IsMacOS()   // (the build kit's, which the game uses too)
            ? new[] { Path.Combine(GameSetup.ToolsDir, "macos-kit", "lib", "libSDL3.0.dylib"), "libSDL3.0.dylib", "SDL3" }
            : new[] { Path.Combine(GameSetup.ToolsDir, "linux-kit", "lib", "libSDL3.so.0"), "libSDL3.so.0", "libSDL3.so", "SDL3" };
        foreach (var name in names)
            if (NativeLibrary.TryLoad(name, out lib)) break;
        if (lib == 0) { Problem = "SDL3 isn't there yet: Setup downloads it with the build tools."; return; }
        try
        {
            nint F(string n) => NativeLibrary.GetExport(lib, n);
            SDL_SetHint = (delegate* unmanaged<byte*, byte*, byte>)F("SDL_SetHint");
            SDL_InitSubSystem = (delegate* unmanaged<uint, byte>)F("SDL_InitSubSystem");
            SDL_QuitSubSystem = (delegate* unmanaged<uint, void>)F("SDL_QuitSubSystem");
            SDL_GetError = (delegate* unmanaged<byte*>)F("SDL_GetError");
            SDL_free = (delegate* unmanaged<void*, void>)F("SDL_free");
            SDL_GetJoysticks = (delegate* unmanaged<int*, uint*>)F("SDL_GetJoysticks");
            SDL_GetJoystickNameForID = (delegate* unmanaged<uint, byte*>)F("SDL_GetJoystickNameForID");
            SDL_GetJoystickVendorForID = (delegate* unmanaged<uint, ushort>)F("SDL_GetJoystickVendorForID");
            SDL_GetJoystickProductForID = (delegate* unmanaged<uint, ushort>)F("SDL_GetJoystickProductForID");
            SDL_OpenJoystick = (delegate* unmanaged<uint, nint>)F("SDL_OpenJoystick");
            SDL_CloseJoystick = (delegate* unmanaged<nint, void>)F("SDL_CloseJoystick");
            SDL_GetNumJoystickAxes = (delegate* unmanaged<nint, int>)F("SDL_GetNumJoystickAxes");
            SDL_GetNumJoystickButtons = (delegate* unmanaged<nint, int>)F("SDL_GetNumJoystickButtons");
            SDL_GetNumJoystickHats = (delegate* unmanaged<nint, int>)F("SDL_GetNumJoystickHats");
            SDL_GetJoystickAxis = (delegate* unmanaged<nint, int, short>)F("SDL_GetJoystickAxis");
            SDL_GetJoystickButton = (delegate* unmanaged<nint, int, byte>)F("SDL_GetJoystickButton");
            SDL_GetJoystickHat = (delegate* unmanaged<nint, int, byte>)F("SDL_GetJoystickHat");
            SDL_UpdateJoysticks = (delegate* unmanaged<void>)F("SDL_UpdateJoysticks");
            SDL_GetAudioRecordingDevices = (delegate* unmanaged<int*, uint*>)F("SDL_GetAudioRecordingDevices");
            SDL_GetAudioDeviceName = (delegate* unmanaged<uint, byte*>)F("SDL_GetAudioDeviceName");
        }
        catch (EntryPointNotFoundException e)
        {
            NativeLibrary.Free(lib); lib = 0;
            Problem = "The installed SDL3 is too old for the launcher: " + e.Message;
        }
    }

    static string? Str(byte* p) => p == null ? null : Marshal.PtrToStringUTF8((nint)p);
    string Error() => Str(SDL_GetError()) ?? "";

    bool InitJoysticks()
    {
        if (joyInit) return true;
        if (!Available) return false;
        fixed (byte* k = "SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS\0"u8, v = "1\0"u8) SDL_SetHint(k, v);   // as input_sdl.c
        if (SDL_InitSubSystem(SDL_INIT_GAMEPAD) == 0) { Problem = "SDL couldn't start its controller support: " + Error(); return false; }
        return joyInit = true;
    }

    // ------------------------------------------------------------------------------------------------ IJoysticks
    public IReadOnlyList<JoystickInfo> List()
    {
        if (!InitJoysticks()) return Array.Empty<JoystickInfo>();
        SDL_UpdateJoysticks();
        int n = 0;
        uint* ids = SDL_GetJoysticks(&n);
        var keep = new List<(uint, nint, JoystickInfo)>();
        try
        {
            for (int i = 0; i < n && i < 16; i++)   // the game looks at the first 16 (joys[16])
            {
                uint id = ids[i];
                int had = open.FindIndex(o => o.id == id);
                nint h = had >= 0 ? open[had].handle : SDL_OpenJoystick(id);
                if (had >= 0) open.RemoveAt(had);
                var info = new JoystickInfo(i, SDL_GetJoystickVendorForID(id), SDL_GetJoystickProductForID(id),
                    Str(SDL_GetJoystickNameForID(id)) ?? $"Controller {i + 1}",
                    h != 0 ? SDL_GetNumJoystickAxes(h) : 0, h != 0 ? SDL_GetNumJoystickButtons(h) : 0, h != 0 ? SDL_GetNumJoystickHats(h) : 0);
                keep.Add((id, h, info));
            }
        }
        finally { if (ids != null) SDL_free(ids); }
        foreach (var o in open) if (o.handle != 0) SDL_CloseJoystick(o.handle);   // unplugged since the last list
        open.Clear(); open.AddRange(keep);
        return open.Select(o => o.info).ToList();
    }

    public bool Read(int index, JoystickState st)
    {
        if (!joyInit || index < 0 || index >= open.Count || open[index].handle == 0) return false;
        SDL_UpdateJoysticks();
        var (_, j, info) = open[index];
        int axes = Math.Min(SDL_GetNumJoystickAxes(j), JoystickState.MaxAxes);
        if (axes < 0) return false;   // (-1: the device is gone)
        st.AxisCount = axes;
        for (int a = 0; a < JoystickState.MaxAxes; a++) st.Axes[a] = a < axes ? (uint)(SDL_GetJoystickAxis(j, a) + 32768) : 32768;   // input_sdl.c axis_winmm
        uint buttons = 0;
        for (int b = 0, nb = Math.Min(SDL_GetNumJoystickButtons(j), 32); b < nb; b++) if (SDL_GetJoystickButton(j, b) != 0) buttons |= 1u << b;
        st.Buttons = buttons;
        st.Pov = info.Hats > 0 ? HatPov(SDL_GetJoystickHat(j, 0)) : 0xFFFF;
        return true;
    }

    /// <summary>input_sdl.c hat_pov: SDL hat bits (1 up, 2 right, 4 down, 8 left) to winmm's POV.</summary>
    static uint HatPov(byte hat) => (hat & 15) switch
    {
        1 => 0, 3 => 4500, 2 => 9000, 6 => 13500, 4 => 18000, 12 => 22500, 8 => 27000, 9 => 31500, _ => 0xFFFF,
    };

    public string AxisName(int axis) => (axis + 1).ToString();

    public void Release()
    {
        foreach (var o in open) if (o.handle != 0) SDL_CloseJoystick(o.handle);
        open.Clear();
        if (joyInit) { SDL_QuitSubSystem(SDL_INIT_GAMEPAD); joyInit = false; }
    }

    // ------------------------------------------------------------------------------------------------ IMicrophones
    IReadOnlyList<string> IMicrophones.List()
    {
        var list = new List<string>();
        if (!Available || SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) return list;
        try
        {
            int n = 0;
            uint* ids = SDL_GetAudioRecordingDevices(&n);
            try { for (int i = 0; i < n; i++) if (Str(SDL_GetAudioDeviceName(ids[i])) is string s) list.Add(s); }
            finally { if (ids != null) SDL_free(ids); }
        }
        finally { SDL_QuitSubSystem(SDL_INIT_AUDIO); }
        return list;
    }

    public void Dispose()
    {
        Release();
        // (the library stays loaded: SDL may still have threads of its own; it goes with the process)
    }
}
