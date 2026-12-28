namespace MNRLauncher.Core;

/// <summary>The launcher's colour themes, taken from the game's own screens - data only. The app applies one
/// (MNRLauncher.Avalonia ThemeApplier: Fluent light/dark variant, accent colour, and the brushes Bg, Panel, PanelHi,
/// Line, Text, SubText, Accent, AccentHi, OnAccent, Accent2, Good, Warn that the pages use as DynamicResource).
/// Same themes and names as the WPF launcher's Themes.cs, whose Apply() was WPF-only.</summary>
public static class Themes
{
    public record Theme(string Name, string From, bool Light, string Bg, string Panel, string PanelHi, string Line,
                        string Text, string SubText, string Accent, string OnAccent, string Accent2);

    public static readonly Theme[] All =
    {
        new("Pit lane", "the game's orange dialog boxes over charcoal", false,
            "#FF1F1F21", "#FF19191B", "#FF2A2A2D", "#FF3A3A3E", "#FFF3F1EC", "#FFA9A6A0", "#FFF59A00", "#FF2B1800", "#FFFFC94A"),
        new("Checkered red", "the HUD's red position numbers and flag stripes", false,
            "#FF1B1A1E", "#FF151418", "#FF26252A", "#FF38363D", "#FFF5F4F7", "#FFA3A0AA", "#FFE0352B", "#FFFFFFFF", "#FFFFFFFF"),
        new("Boost", "the green flag, boost meter and pink item icon", false,
            "#FF181C18", "#FF131613", "#FF232823", "#FF343B34", "#FFEEF3EC", "#FF9CA79A", "#FF7CC243", "#FF142406", "#FFE8358F"),
        new("Kart park night", "the Kart Park after dark: amber lights on navy", false,
            "#FF141C30", "#FF101727", "#FF1D2840", "#FF2C3A57", "#FFEEF2FA", "#FF9AA6BF", "#FFFFB300", "#FF2A1C00", "#FF5BC0F0"),
        new("Studio light", "the Creation Station's warm paper and orange", true,
            "#FFF5F0E7", "#FFECE5D8", "#FFFFFFFF", "#FFDDD3C2", "#FF2B2118", "#FF7A6C5C", "#FFE87500", "#FFFFFFFF", "#FF2B2118"),
    };
    public const string Default = "Pit lane";

    public static Theme Get(string? name) => All.FirstOrDefault(t => t.Name == name) ?? All[0];

    /// <summary>The colour of buttons that delete something, and of what is broken.</summary>
    public static string DangerColour(Theme t) => t.Light ? "#FFB3261E" : "#FFFF7A6B";

    /// <summary>The "Good" and "Warn" status colours for a theme.</summary>
    public static (string good, string warn) StatusColours(Theme t) => t.Light ? ("#FF2E8B57", "#FFB7791F") : ("#FF4CC38A", "#FFF0B429");
}
