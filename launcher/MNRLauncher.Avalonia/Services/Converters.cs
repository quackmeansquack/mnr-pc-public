using System.Globalization;
using Avalonia.Data.Converters;
using Avalonia.Media.Imaging;

namespace MNRLauncher;

/// <summary>Pictures from files. WPF's Image bound to a path string did this by itself; Avalonia's Image takes a Bitmap,
/// so a binding goes through <see cref="Converters.PathToBitmap"/> (or code calls <see cref="Images.Load"/>).</summary>
public static class Images
{
    /// <summary>A bitmap read from the file, or null when it is missing or not a picture. The file is read completely and
    /// closed at once (so it can be replaced or deleted while shown, as WPF's CacheOption.OnLoad did). decodeWidth > 0
    /// decodes at that width (thumbnails, smaller in memory).</summary>
    public static Bitmap? Load(string? path, int decodeWidth = 0)
    {
        try
        {
            if (string.IsNullOrEmpty(path) || !File.Exists(path)) return null;
            using var ms = new MemoryStream(File.ReadAllBytes(path));
            return decodeWidth > 0 ? Bitmap.DecodeToWidth(ms, decodeWidth) : new Bitmap(ms);
        }
        catch (Exception) { return null; }
    }

    /// <summary>A bitmap from picture bytes (a downloaded thumbnail), or null.</summary>
    public static Bitmap? FromBytes(byte[] data, int decodeWidth = 0)
    {
        try { using var ms = new MemoryStream(data); return decodeWidth > 0 ? Bitmap.DecodeToWidth(ms, decodeWidth) : new Bitmap(ms); }
        catch (Exception) { return null; }
    }
}

/// <summary>Value converters for the pages' bindings. In XAML:
/// <c>Source="{Binding Preview, Converter={x:Static local:Converters.PathToBitmap}}"</c> (xmlns:local="using:MNRLauncher"),
/// ConverterParameter = decode width in pixels (optional). Avalonia already has BoolConverters.Not, ObjectConverters.IsNotNull
/// and friends for the visibility-style bindings (WPF's BooleanToVisibilityConverter becomes a plain IsVisible binding).</summary>
public static class Converters
{
    /// <summary>A file path to a Bitmap (null: nothing shown). Parameter: decode width.</summary>
    public static readonly IValueConverter PathToBitmap = new FuncConverter<string?, Bitmap?>((p, w) => Images.Load(p, w));

    /// <summary>true when the string is non-empty (WPF: a Visibility converter for "show when there is text").</summary>
    public static readonly IValueConverter NotEmpty = new FuncConverter<string?, bool>((s, _) => !string.IsNullOrEmpty(s));

    /// <summary>true when the path names an existing file.</summary>
    public static readonly IValueConverter FileExists = new FuncConverter<string?, bool>((s, _) => !string.IsNullOrEmpty(s) && File.Exists(s));

    sealed class FuncConverter<TIn, TOut>(Func<TIn?, int, TOut> f) : IValueConverter
    {
        public object? Convert(object? value, Type targetType, object? parameter, CultureInfo culture)
        {
            int w = parameter switch { int i => i, string s when int.TryParse(s, out var n) => n, _ => 0 };
            return f(value is TIn t ? t : default, w);
        }
        public object? ConvertBack(object? value, Type targetType, object? parameter, CultureInfo culture) => throw new NotSupportedException();
    }
}
