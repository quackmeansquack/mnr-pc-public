namespace MNRLauncher.Core;

/// <summary>Keys by their Windows virtual-key code, the keyboard language of controls.cfg on every OS: the game's
/// Windows input (host.c GetAsyncKeyState) uses VK codes directly and its Linux input (input_sdl.c vk_scancodes) maps
/// each VK code to the SDL scancode at that physical key's US-layout position. The app turns a pressed key into a VK
/// code from its physical position (Avalonia's PhysicalKey; PORTING_LAUNCHER.md "Keyboard"), so a binding means the
/// same key on both systems. This replaces WPF's KeyInterop in ControlMap.KeyName.</summary>
public static class VirtualKeys
{
    /// <summary>The keys the game window itself uses (F8 next microphone, F9, F11 fullscreen, - and = volume, numpad
    /// - and +): the Controls page refuses them.</summary>
    public static readonly int[] Reserved = { 0x77, 0x78, 0x7A, 0xBD, 0xBB, 0x6D, 0x6B };

    /// <summary>A key's name as the Controls page shows it ("Left arrow", "Numpad 4", "F5", "key 0xE2" for an unknown one).</summary>
    public static string Name(int vk)
    {
        if (vk >= '0' && vk <= '9' || vk >= 'A' && vk <= 'Z') return ((char)vk).ToString();
        if (vk >= 0x60 && vk <= 0x69) return "Numpad " + (vk - 0x60);
        if (vk >= 0x70 && vk <= 0x87) return "F" + (vk - 0x6F);
        return vk switch
        {
            0x25 => "Left arrow", 0x26 => "Up arrow", 0x27 => "Right arrow", 0x28 => "Down arrow",
            0x0D => "Enter", 0x08 => "Backspace", 0x20 => "Space", 0x09 => "Tab", 0x1B => "Esc",
            0x10 => "Shift", 0x11 => "Ctrl", 0x12 => "Alt",
            0xA0 => "Left Shift", 0xA1 => "Right Shift", 0xA2 => "Left Ctrl", 0xA3 => "Right Ctrl", 0xA4 => "Left Alt", 0xA5 => "Right Alt",
            0x5B => "Left Windows", 0x5C => "Right Windows", 0x5D => "Menu",
            0x13 => "Pause", 0x14 => "Caps Lock", 0x90 => "Num Lock", 0x91 => "Scroll Lock", 0x2C => "Print Screen",
            0x21 => "Page Up", 0x22 => "Page Down", 0x23 => "End", 0x24 => "Home", 0x2D => "Insert", 0x2E => "Delete",
            0x6A => "Numpad *", 0x6B => "Numpad +", 0x6C => "Numpad ,", 0x6D => "Numpad -", 0x6E => "Numpad .", 0x6F => "Numpad /",
            0xBA => ";", 0xBB => "=", 0xBC => ",", 0xBD => "-", 0xBE => ".", 0xBF => "/", 0xC0 => "`",
            0xDB => "[", 0xDC => "\\", 0xDD => "]", 0xDE => "'", 0xE2 => "\\ (next to Left Shift)",
            _ => $"key 0x{vk:X2}",
        };
    }
}
