using Avalonia.Input;

namespace MNRLauncher;

/// <summary>A pressed key (its physical position, Avalonia's PhysicalKey) as the Windows virtual-key code controls.cfg
/// stores. On Linux the game maps VK codes back to SDL scancodes at the same US-layout positions (input_sdl.c
/// vk_scancodes), so position in, position out; on Windows a VK code for a letter or OEM key is layout-dependent in
/// principle, but the game's Windows input reads VK codes, and US-layout positions give the codes the WPF launcher's
/// KeyInterop gave on a US layout. Replaces KeyInterop.VirtualKeyFromKey in ControlsPage.BindKey.</summary>
public static class KeyMap
{
    /// <summary>The VK code for the key, or 0 for a key the game can't use.</summary>
    public static int ToVirtualKey(PhysicalKey k)
    {
        if (k >= PhysicalKey.A && k <= PhysicalKey.Z) return 'A' + (k - PhysicalKey.A);
        if (k >= PhysicalKey.Digit0 && k <= PhysicalKey.Digit9) return '0' + (k - PhysicalKey.Digit0);
        if (k >= PhysicalKey.NumPad0 && k <= PhysicalKey.NumPad9) return 0x60 + (k - PhysicalKey.NumPad0);
        if (k >= PhysicalKey.F1 && k <= PhysicalKey.F24) return 0x70 + (k - PhysicalKey.F1);
        return k switch
        {
            PhysicalKey.ArrowLeft => 0x25, PhysicalKey.ArrowUp => 0x26, PhysicalKey.ArrowRight => 0x27, PhysicalKey.ArrowDown => 0x28,
            PhysicalKey.Enter or PhysicalKey.NumPadEnter => 0x0D, PhysicalKey.Backspace => 0x08, PhysicalKey.Space => 0x20,
            PhysicalKey.Tab => 0x09, PhysicalKey.Escape => 0x1B,
            PhysicalKey.ShiftLeft => 0xA0, PhysicalKey.ShiftRight => 0xA1, PhysicalKey.ControlLeft => 0xA2, PhysicalKey.ControlRight => 0xA3,
            PhysicalKey.AltLeft => 0xA4, PhysicalKey.AltRight => 0xA5, PhysicalKey.MetaLeft => 0x5B, PhysicalKey.MetaRight => 0x5C,
            PhysicalKey.ContextMenu => 0x5D, PhysicalKey.Pause => 0x13, PhysicalKey.CapsLock => 0x14, PhysicalKey.NumLock => 0x90,
            PhysicalKey.ScrollLock => 0x91, PhysicalKey.PrintScreen => 0x2C,
            PhysicalKey.PageUp => 0x21, PhysicalKey.PageDown => 0x22, PhysicalKey.End => 0x23, PhysicalKey.Home => 0x24,
            PhysicalKey.Insert => 0x2D, PhysicalKey.Delete => 0x2E,
            PhysicalKey.NumPadMultiply => 0x6A, PhysicalKey.NumPadAdd => 0x6B, PhysicalKey.NumPadComma => 0x6C,
            PhysicalKey.NumPadSubtract => 0x6D, PhysicalKey.NumPadDecimal => 0x6E, PhysicalKey.NumPadDivide => 0x6F,
            PhysicalKey.Semicolon => 0xBA, PhysicalKey.Equal => 0xBB, PhysicalKey.Comma => 0xBC, PhysicalKey.Minus => 0xBD,
            PhysicalKey.Period => 0xBE, PhysicalKey.Slash => 0xBF, PhysicalKey.Backquote => 0xC0, PhysicalKey.BracketLeft => 0xDB,
            PhysicalKey.Backslash => 0xDC, PhysicalKey.BracketRight => 0xDD, PhysicalKey.Quote => 0xDE, PhysicalKey.IntlBackslash => 0xE2,
            _ => 0,
        };
    }
}
