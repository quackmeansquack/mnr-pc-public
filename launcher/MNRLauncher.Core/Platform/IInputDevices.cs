namespace MNRLauncher.Core.Platform;

/// <summary>A connected game controller, as the game's input back-end will see it.</summary>
/// <param name="Index">Position in the back-end's device list: winmm's joystick id (0-15) on Windows, the position in
/// SDL_GetJoysticks() on Linux. The game's "#n" device key means this index; <see cref="IJoysticks.Read"/> takes it.</param>
/// <param name="Vid">USB vendor id (0 when the back-end doesn't know it).</param>
/// <param name="Pid">USB product id.</param>
/// <param name="Name">The device's name ("Logitech G920 Driving Force Racing Wheel").</param>
/// <param name="Axes">Number of axes; on Windows at most 6 (X Y Z R U V), on Linux whatever SDL reports.</param>
/// <param name="Buttons">Number of buttons (the game reads at most 32).</param>
/// <param name="Hats">Number of hats (the game reads the first).</param>
public sealed record JoystickInfo(int Index, ushort Vid, ushort Pid, string Name, int Axes, int Buttons, int Hats)
{
    /// <summary>"046D:C262": the device field of a controls.cfg binding (re/recomp/input.c, input_sdl.c).</summary>
    public string Key => $"{Vid:X4}:{Pid:X4}";
    public string Label => $"{Name}  ({Key})";
}

/// <summary>A controller's state in the game's units (winmm's, which input_sdl.c also converts to): axes 0-65535 with
/// the centre at 32768, buttons as a bit mask (bit 0 = button 1), the first hat as winmm's POV (hundredths of a degree
/// clockwise from up; 0xFFFF centred). Reused between reads to avoid garbage while the Controls page polls at 30 Hz.</summary>
public sealed class JoystickState
{
    public const int MaxAxes = 16;
    public readonly uint[] Axes = new uint[MaxAxes];
    public int AxisCount;
    public uint Buttons;
    public uint Pov = 0xFFFF;

    public void CopyTo(JoystickState o)
    {
        Array.Copy(Axes, o.Axes, MaxAxes);
        o.AxisCount = AxisCount; o.Buttons = Buttons; o.Pov = Pov;
    }
}

/// <summary>Game controllers for the Controls page: list them, and read their live state while the player presses
/// what a control should be bound to. Not thread-safe: call from one thread (the UI thread's timer).
///
/// Windows: winmm (joyGetDevCaps / joyGetPosEx) with the registry's OEM names - exactly what input.c reads.
/// Linux: SDL3 through P/Invoke (libSDL3.so.0, which the game itself needs): SDL_GetJoysticks, SDL_OpenJoystick,
/// SDL_GetJoystickAxis/Button/Hat after SDL_UpdateJoysticks - exactly what input_sdl.c reads, so device order, names,
/// axis numbers and value scaling match the game's. Axis indices in controls.cfg are therefore back-end specific
/// (winmm X..V vs. SDL axis numbers): a controls.cfg doesn't move between Windows and Linux for wheel axes.</summary>
public interface IJoysticks : IDisposable
{
    /// <summary>False when the back-end can't be used (Linux without libSDL3.so.0): the page says so instead of
    /// "no controllers". <see cref="Problem"/> tells why.</summary>
    bool Available { get; }
    string? Problem { get; }

    /// <summary>The connected controllers, in the back-end's order (at most 16, like the game).</summary>
    IReadOnlyList<JoystickInfo> List();

    /// <summary>Reads controller <paramref name="index"/> (from <see cref="List"/>) into <paramref name="state"/>;
    /// false when it's gone.</summary>
    bool Read(int index, JoystickState state);

    /// <summary>The axis's name as the page shows it: "X", "Y", "Z", "R", "U", "V" on Windows; "1", "2", ... on Linux.</summary>
    string AxisName(int axis);

    /// <summary>Lets go of the devices (Linux: closes the SDL joysticks and quits SDL's joystick subsystem). Call when
    /// the Controls page is hidden: the next List() opens them again.</summary>
    void Release();
}

/// <summary>Microphones for the Audio settings: the names the game's voice back-end matches pc_settings.ini
/// [voice] mic against (a substring match; "" means the system default).
///
/// Windows: waveInGetDevCapsA names (at most 31 characters) - voice.c. Linux: SDL_GetAudioDeviceName of
/// SDL_GetAudioRecordingDevices(), in that order - voice_sdl.c (with PipeWire/PulseAudio the source's description,
/// "Blue Yeti Analog Stereo").</summary>
public interface IMicrophones
{
    /// <summary>The recording devices' names; empty when there are none or the back-end isn't available.</summary>
    IReadOnlyList<string> List();
}
