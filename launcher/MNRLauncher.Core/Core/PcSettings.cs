using MNRLauncher.Core.Platform;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

/// <summary>The game's own PC settings, MNR/pc_settings.ini (host.c mnr_settings_path): [voice] push_to_talk, ptt_key,
/// mic (part of the device name), mic_boost (percent); [audio] volume (percent). The game also changes them itself
/// (F8 picks the next microphone, - and = the volume), so they are read fresh each time. Read and written with
/// <see cref="IniFile"/>, which follows the game's own reader (re/recomp/pcsettings.c) and the platform's encoding
/// (ANSI code page on Windows, UTF-8 on Linux).</summary>
public static class PcSettings
{
    public static string File => Path.Combine(Paths.Root, "pc_settings.ini");

    static IniFile Ini => new(File, Plat.Current.IniEncoding);

    /// <summary>Reads a string value from pc_settings.ini; <paramref name="def"/> when the key is missing.</summary>
    public static string Get(string section, string key, string def) => Ini.Get(section, key, def);
    /// <summary>Reads an integer value from pc_settings.ini the way the game does (strtol), <paramref name="def"/> when missing.</summary>
    public static int GetInt(string section, string key, int def) => Ini.GetInt(section, key, def);
    /// <summary>Writes a value to pc_settings.ini (touching only that key's line); null deletes the key.</summary>
    public static void Set(string section, string key, string? value) => Ini.Set(section, key, value);

    /// <summary>Microphones as the game lists them: waveIn names (up to 31 characters) on Windows, SDL3 recording
    /// device names on Linux (Platform.Current.Microphones).</summary>
    public static List<string> Microphones()
    {
        try { return Plat.Current.Microphones.List().ToList(); }
        catch (Exception) { return new List<string>(); }
    }

    /// <summary>
    /// Checks whether the voice chat codec (libcelpenc.prx / libcelpdec.prx) is ready in MNR/firmware,
    /// or if a PS3UPDAT.PUP file is available to extract it. Returns (state, detail) for UI display.
    /// </summary>
    public static (string state, string detail) VoiceCodec()
    {
        var fw = Path.Combine(Paths.Root, "firmware");
        if (PathCase.FileExists(Path.Combine(fw, "libcelpenc.prx")) && PathCase.FileExists(Path.Combine(fw, "libcelpdec.prx")))
            return ("ready", "The voice codec is ready.");
        foreach (var pup in UpdateFileCandidates())
            if (PathCase.FileExists(pup)) return ("found", $"Found {PathCase.Resolve(pup)}: the codec is taken from it the next time the game starts.");
        return ("missing", "Voice chat needs the PS3 system update file (PS3UPDAT.PUP, from playstation.com). Put it in the MNR folder or pick it here.");
    }
    /// <summary>
    /// Ordered list of locations to search for a PS3UPDAT.PUP file: extracted disc, MNR root, MNR/firmware, Downloads.
    /// </summary>
    public static IEnumerable<string> UpdateFileCandidates()
    {
        yield return Path.Combine(Paths.Root, "extracted", "PS3_UPDATE", "PS3UPDAT.PUP");   // the disc's own
        yield return Path.Combine(Paths.Root, "PS3UPDAT.PUP");
        yield return Path.Combine(Paths.Root, "firmware", "PS3UPDAT.PUP");
        yield return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Downloads", "PS3UPDAT.PUP");
    }
}
