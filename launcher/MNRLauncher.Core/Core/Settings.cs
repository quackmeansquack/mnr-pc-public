using System.Text.Json;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

/// <summary>
/// Launcher configuration stored as JSON in MNR\launcher\data\settings.json.
///
/// This class is the single source of truth for all user-facing settings. It handles:
/// - Persistence (Load/Save) with automatic migration for old formats.
/// - Encryption of the RPCN password at rest through Platform.Current.Secrets (DPAPI on Windows, a 0600 key file on Linux).
/// - Versioned migrations (SettingsVersion) for backward compatibility.
/// </summary>
public class Settings
{
    // ==================== Game Settings ====================
    /// <summary>Frame rate cap. Default 30 matches the PS3 console; 60 is experimental and may cause stutter; 0 = unlocked (experimental).</summary>
    public int FpsCap { get; set; } = 30;
    /// <summary>How many races the game keeps as replays (0: it records none); saved ones don't count.</summary>
    public int Replays { get; set; } = 10;
    /// <summary>The speed on the screen while racing: "" (off), "kmh" or "mph".</summary>
    public string Speedometer { get; set; } = "";

    /// <summary>Show FPS overlay in the top-left corner of the game window.</summary>
    public bool ShowFps { get; set; } = true;

    /// <summary>Mute all game audio (voices, music, SFX).</summary>
    public bool Mute { get; set; }

    /// <summary>Use game controllers (XInput/winmm on Windows, SDL3 on Linux). False disables them entirely (MNR_NO_XINPUT).</summary>
    public bool UseController { get; set; } = true;

    /// <summary>Show the log console window alongside the game (useful for debugging). Windows only: on Linux
    /// (Platform.Current.HasGameConsoleWindow false) the log always goes to logs/last_run.txt.</summary>
    public bool KeepConsole { get; set; } = true;

    /// <summary>Enable detailed logging (game messages + save data logs) written to logs/last_run.txt.</summary>
    public bool DetailedLog { get; set; }

    /// <summary>Unlock every career track. Used for online races where tracks must be unlocked.</summary>
    public bool UnlockAllTracks { get; set; }

    /// <summary>The new ModSpot with the island behind the bridge (ModSpotHub.cs); off: the game's own while Play online is off. Online it is always the new one.</summary>
    public bool NewModSpot { get; set; } = true;

    /// <summary>The player's own ModSpot to play offline in, by its id (ModSpotDesigns.cs); empty: the one everyone is in. Online it changes nothing.</summary>
    public string OwnModSpot { get; set; } = "";

    /// <summary>Open any downloaded creation in the studios regardless of creator restrictions.</summary>
    public bool AllowRemix { get; set; } = true;

    /// <summary>Advanced: raw NAME=value pairs, one per line. Passed as environment variables to the game.</summary>
    public string ExtraEnvironment { get; set; } = "";

    /// <summary>UI theme for the launcher itself (see Core\Themes.cs for available themes).</summary>
    public string Theme { get; set; } = Themes.Default;

    // ==================== Graphics Settings (mapped to rsx_d3d.c on the PS3) ====================
    /// <summary>Render resolution height. Options: 360, 540 (slow PCs), 720 (default), 1080, 1440, 2160. Scales the PS3's internal resolution.</summary>
    public int Resolution { get; set; } = 720;

    /// <summary>Scene detail (MNR_LOW_DETAIL): 0 = the game's own, 1 = its two-player split-screen detail, 2 = its three-player detail.</summary>
    public int Detail { get; set; }

    /// <summary>The game's own 2x anti-aliasing (MNR_GAME_AA=0 when off): off halves the main scene's pixels, for slow graphics chips.</summary>
    public bool GameAa { get; set; } = true;

    /// <summary>Anisotropic filtering quality. 0 = off, 2-16 = higher quality (performance cost increases with value).</summary>
    public int Anisotropy { get; set; }

    /// <summary>Fast approximate anti-aliasing. Smooths jagged edges at minimal performance cost.</summary>
    public bool Fxaa { get; set; }

    /// <summary>The scene's resolution goes down while the graphics chip can't keep up, and back up (MNR_DYNRES, Windows only: Direct3D).</summary>
    public bool DynamicResolution { get; set; }

    /// <summary>Degrees added to the game cameras' field of view (MNR_FOV): 0 = the game's own (race camera 95-105).</summary>
    public int FieldOfView { get; set; }

    /// <summary>The screen's shape for wide monitors (MNR_ASPECT, e.g. "64:27"): "" = 16:9 as on the console. The 3D scene
    /// fills the width; menus and the HUD stay 16:9 in the middle.</summary>
    public string ScreenShape { get; set; } = "";

    /// <summary>Sharper upscaling (MNR_UPSCALE) when the game draws at a lower resolution than its window.</summary>
    public bool Upscale { get; set; }

    /// <summary>How much the upscaling sharpens, 0-100 (MNR_UPSCALE_SHARP).</summary>
    public int UpscaleSharpness { get; set; } = 50;

    /// <summary>The preset picked for this PC's graphics chip at the first start (GraphicsAuto), or "": the player's own.</summary>
    public string AutoPreset { get; set; } = "";

    /// <summary>Why AutoPreset was picked, as the Graphics page says it.</summary>
    public string AutoPresetReason { get; set; } = "";

    // ==================== Controller vibration ====================
    /// <summary>The game's own controller vibration (MNR_RUMBLE=0 when off).</summary>
    public bool Rumble { get; set; } = true;

    /// <summary>Vibration strength in percent, 0-200 (MNR_RUMBLE_GAIN).</summary>
    public int RumbleStrength { get; set; } = 100;

    /// <summary>The Play page's battery / power-saving note was dismissed: it doesn't come back.</summary>
    public bool PowerNoteDismissed { get; set; }

    // ==================== Online / Creation Sync ====================
    /// <summary>Server hostname for creation upload/download (CreationSync protocol).</summary>
    public string CreationsServer { get; set; } = "";

    /// <summary>Filename of the crash log the user has already acknowledged on the Play page.</summary>
    public string CrashSeen { get; set; } = "";

    /// <summary>Latest GitHub release tag fetched at startup, shown as "What's new" on the Play page.</summary>
    public string LatestRelease { get; set; } = "";

    /// <summary>Release notes text for the LatestRelease tag.</summary>
    public string LatestNotes { get; set; } = "";

    // ==================== Save Profiles ====================
    /// <summary>Active save profile name. Empty string = game's normal saves. Non-empty = isolated profile folder.</summary>
    public string ActiveProfile { get; set; } = "";

    // ==================== Mod Management ====================
    /// <summary>List of enabled mod folder names in load order. Earlier entries take priority when two mods replace the same file.</summary>
    public List<string> EnabledMods { get; set; } = new();

    // ==================== Network / Online Settings ====================

    /// <summary>DNS hostname that the game resolves for PSN services.</summary>
    public string ServerHost { get; set; } = "modnation.ps3.playstationcloud.com";

    /// <summary>IP/hostname the ServerHost resolves to. Default points to QuackCraft's own server.</summary>
    public string ServerAddress { get; set; } = "mnr.quackcraft.net";

    /// <summary>Settings file format version. Used for automatic migration (see Load()).</summary>
    public int SettingsVersion { get; set; }

    /// <summary>Flag: whether the game's composite cache was cleared once (set by MainWindow on first run).</summary>
    public int CompositeCacheReset { get; set; }

    /// <summary>Port of the creation server (default 10050 when 0). Used to build creation download/upload URLs.</summary>
    public int ServerPort { get; set; }

    /// <summary>Player's display name (shown in online lobbies).</summary>
    public string PlayerName { get; set; } = "";

    /// <summary>Enable online mode: signs into RPCN and routes game traffic through the configured servers.</summary>
    public bool OnlineEnabled { get; set; }

    /// <summary>Show what you're doing in the game on your Discord profile (Discord Rich Presence, DiscordPresence.cs).</summary>
    public bool DiscordStatus { get; set; } = true;

    /// <summary>Who can join you from your Discord status: "closed" (nobody: no Join button), "friends" (your friends in
    /// the game) or "open" (anyone). Friends can always join from the game's own friends list (JoinTarget, Discord.cs).</summary>
    public string DiscordJoin { get; set; } = "friends";

    /// <summary>UDP port for peer-to-peer race traffic. Default 3658 matches the PS3 console. Different ports needed for multiple PCs on one network.</summary>
    public int RacePort { get; set; } = 3658;

    /// <summary>RPCN ticket service host (RPCS3's RPCN implementation). Format: host:port.</summary>
    public string RpcnHost { get; set; } = "np.rpcs3.net:31313";

    /// <summary>RPCN username for online play.</summary>
    public string RpcnUser { get; set; } = "";

    /// <summary>RPCN password encrypted at rest (ISecretStore: DPAPI on Windows, AES-GCM with a key file on Linux). Stored in settings.json.</summary>
    public string RpcnPasswordProtected { get; set; } = "";

    /// <summary>Email verification token required by RPCN if the account hasn't been verified yet.</summary>
    public string RpcnToken { get; set; } = "";

    // ==================== Saved Accounts ====================
    /// <summary>List of saved RPCN accounts. The active account's credentials are copied into the Rpcn* fields above.</summary>
    public List<Account> Accounts { get; set; } = new();

    /// <summary>Identifier of the currently active saved account.</summary>
    public string ActiveAccount { get; set; } = "";

    /// <summary>
    /// Unencrypted RPCN password. Backed by the secret store via Protect/Unprotect.
    /// Excluded from JSON serialization (JsonIgnore) since RpcnPasswordProtected holds the encrypted value.
    /// </summary>
    [System.Text.Json.Serialization.JsonIgnore]
    public string RpcnPassword
    {
        get => Unprotect(RpcnPasswordProtected);
        set => RpcnPasswordProtected = Protect(value);
    }

    /// <summary>
    /// Encrypts a string with the platform's secret store (Platform.Current.Secrets): DPAPI (CurrentUser) on Windows,
    /// AES-256-GCM with a per-user key file on Linux. The result opens only for the same user on the same machine.
    /// Returns "" for null/empty input.
    /// </summary>
    public static string Protect(string value) => string.IsNullOrEmpty(value) ? "" : Plat.Current.Secrets.Protect(value);

    /// <summary>
    /// Decrypts a value made by <see cref="Protect"/>. Returns "" for null/empty input or when it can't be opened
    /// (the file was moved to another machine, user or OS: the player signs in again).
    /// </summary>
    public static string Unprotect(string value)
    {
        if (string.IsNullOrEmpty(value)) return "";
        try { return Plat.Current.Secrets.Unprotect(value); }
        catch (Exception) { return ""; }
    }

    /// <summary>
    /// Loads settings from disk. Handles automatic migration for old file formats.
    ///
    /// Migration history:
    /// - v0 → v1: Moved default server address from the old community server (45.32.179.33) to mnr.quackcraft.net.
    /// - v1 → v2: Extracted MNR_RESOLUTION, MNR_ANISO, MNR_FXAA from ExtraEnvironment into typed Settings properties.
    /// </summary>
    public static Settings Load()
    {
        try
        {
            if (File.Exists(Paths.SettingsFile))
            {
                var s = JsonSerializer.Deserialize<Settings>(File.ReadAllText(Paths.SettingsFile)) ?? new Settings();

                // Migration v0 → v1: update default server address
                if (s.SettingsVersion < 1)
                {
                    if (s.ServerAddress.Trim() == "45.32.179.33") s.ServerAddress = "mnr.quackcraft.net";
                    s.SettingsVersion = 1;
                }

                // Migration v1 → v2: convert legacy ExtraEnvironment graphics flags into typed properties
                if (s.SettingsVersion < 2)
                {
                    var keep = new List<string>();
                    foreach (var raw in s.ExtraEnvironment.Split('\n'))
                    {
                        var line = raw.Trim(); int eq = line.IndexOf('=');
                        string k = eq > 0 ? line[..eq].Trim() : "", v = eq > 0 ? line[(eq + 1)..].Trim() : "";
                        if (k == "MNR_RESOLUTION" && int.TryParse(v, out var r) && r >= 720) s.Resolution = r;
                        else if (k == "MNR_ANISO" && int.TryParse(v, out var a)) s.Anisotropy = a > 1 ? Math.Min(a, 16) : 0;
                        else if (k == "MNR_FXAA") s.Fxaa = v != "0";
                        else if (line.Length > 0) keep.Add(line);
                    }
                    s.ExtraEnvironment = string.Join("\r\n", keep);
                    s.SettingsVersion = 2;
                }

                return s;
            }
        }
        catch (Exception) { /* a corrupted settings file falls back to defaults */ }
        return new Settings();
    }

    /// <summary>
    /// Serialises settings to JSON and writes to the settings file. Creates the parent directory if needed.
    /// </summary>
    public void Save()
    {
        Directory.CreateDirectory(Paths.LauncherData);
        File.WriteAllText(Paths.SettingsFile, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
    }
}
