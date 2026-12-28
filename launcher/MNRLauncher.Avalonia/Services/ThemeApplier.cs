using Avalonia;
using Avalonia.Media;
using Avalonia.Styling;
using MNRLauncher.Core;

namespace MNRLauncher;

/// <summary>Applies a Core theme (Themes.Theme) to the Avalonia app: the Fluent light/dark variant, the Fluent accent
/// colour and its shades, and the launcher's own brushes (App.axaml keys, used as DynamicResource so a new theme shows
/// at once). The Avalonia counterpart of the WPF Themes.Apply (ApplicationThemeManager + ApplicationAccentColorManager).</summary>
public static class ThemeApplier
{
    public static void Apply(string? name)
    {
        var t = Themes.Get(name);
        var app = Application.Current ?? throw new InvalidOperationException("No Avalonia application yet.");
        var r = app.Resources;
        app.RequestedThemeVariant = t.Light ? ThemeVariant.Light : ThemeVariant.Dark;

        Color C(string hex) => Color.Parse(hex);
        static Color Mix(Color a, Color b, double f) =>
            Color.FromArgb(255, (byte)(a.R + (b.R - a.R) * f), (byte)(a.G + (b.G - a.G) * f), (byte)(a.B + (b.B - a.B) * f));
        void Brush(string key, Color c) => r[key] = new SolidColorBrush(c);

        var (good, warn) = Themes.StatusColours(t);
        Brush("Bg", C(t.Bg)); r["BgColor"] = C(t.Bg);
        Brush("Panel", C(t.Panel)); Brush("PanelHi", C(t.PanelHi)); Brush("Line", C(t.Line));
        Brush("Text", C(t.Text)); Brush("SubText", C(t.SubText));
        Brush("Accent", C(t.Accent)); Brush("AccentHi", Mix(C(t.Accent), t.Light ? Colors.Black : Colors.White, 0.18));
        Brush("OnAccent", C(t.OnAccent)); Brush("Accent2", C(t.Accent2));
        Brush("Good", C(good)); Brush("Warn", C(warn)); Brush("Danger", C(Themes.DangerColour(t)));

        // Fluent's accent (buttons, toggles, sliders, focus): the theme's accent and its shades
        var accent = C(t.Accent);
        r["SystemAccentColor"] = accent;
        for (int i = 1; i <= 3; i++)
        {
            r[$"SystemAccentColorLight{i}"] = Mix(accent, Colors.White, 0.15 * i);
            r[$"SystemAccentColorDark{i}"] = Mix(accent, Colors.Black, 0.15 * i);
        }
    }
}
