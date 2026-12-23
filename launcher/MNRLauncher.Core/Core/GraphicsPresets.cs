namespace MNRLauncher.Core;

/// <summary>
/// Graphics presets for the Graphics tab: each sets the resolution, scene detail, the game's anti-aliasing, FXAA, texture filtering, sharper upscaling and the frame
/// rate cap at once. Nothing is stored: the tab shows the preset the current settings match, or Custom.
/// </summary>
public static class GraphicsPresets
{
    /// <summary>A preset's values.</summary>
    public sealed record Preset(string Name, string Description, int Resolution, int Detail, bool Fxaa, int Anisotropy, int FpsCap, bool GameAa = true, bool Upscale = false);

    /// <summary>The presets, lowest first.</summary>
    public static readonly Preset[] All =
    {
        new("Minimal", "For very slow laptops: as Very low, and props and ground are drawn at their simplest, and things that look small (distant trees) not at all.", 360, 3, false, 0, 30, false, true),
        new("Very low", "For laptops with built-in graphics: 360p, the game's three-player split-screen detail, no anti-aliasing, sharper upscaling, 30 fps.", 360, 2, false, 0, 30, false, true),
        new("Low", "540p, the game's two-player split-screen detail (no shadows or grass), sharper upscaling, 30 fps.", 540, 1, false, 0, 30, true, true),
        new("Medium", "720p as on the console, full detail, 4x texture filtering, 60 fps.", 720, 0, false, 4, 60),
        new("High", "1080p, full detail, FXAA, 16x texture filtering, 60 fps.", 1080, 0, true, 16, 60),
    };

    /// <summary>The preset the settings match, or null (Custom). Upscale isn't compared: settings saved with Low or Very low
    /// before it existed have it off, and still are that preset.</summary>
    public static Preset? Current(Settings s) => System.Array.Find(All, p =>
        p.Resolution == s.Resolution && p.Detail == s.Detail && p.Fxaa == s.Fxaa && p.Anisotropy == s.Anisotropy && p.FpsCap == s.FpsCap && p.GameAa == s.GameAa);

    /// <summary>Back to the defaults for everything a preset sets: 720p and 30 fps, as on the console.</summary>
    public static void Reset(Settings s)
    {
        var d = new Settings();
        Apply(s, new Preset("", "", d.Resolution, d.Detail, d.Fxaa, d.Anisotropy, d.FpsCap, d.GameAa, d.Upscale));
    }

    /// <summary>Sets the preset's values.</summary>
    public static void Apply(Settings s, Preset p)
    {
        s.Resolution = p.Resolution; s.Detail = p.Detail; s.Fxaa = p.Fxaa; s.Anisotropy = p.Anisotropy; s.FpsCap = p.FpsCap; s.GameAa = p.GameAa; s.Upscale = p.Upscale;
    }
}
