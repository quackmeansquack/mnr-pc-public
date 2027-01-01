using System.Diagnostics;
using System.Runtime.InteropServices;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

/// <summary>
/// Launches the native build (mnr.exe on Windows, mnr on Linux: Paths.GameExe) with all settings applied as environment variables.
///
/// Responsibilities:
/// - Validates that the game is installed and the CPU is one the build runs on (an old Haswell-only Windows build needs AVX2).
/// - Maps exit codes to human-readable error messages (Platform.Current.ExplainExitCode).
/// - Builds the environment dictionary from Settings + enabled mods.
/// - Starts the game with EBOOT.elf as boot parameter, captures output to logs (always, on Linux: no console window).
/// - Manages the RPCN ticket service for online play.
/// </summary>
public static class GameRunner
{
    public static Process? Running { get; private set; }
    /// <summary>Why the game started with its old ModSpot though the new one is switched on, or null.</summary>
    public static string? HubProblem { get; private set; }
    public static bool IsRunning => Running is { HasExited: false };
    /// <summary>The track the editor's Test Drive wants to drive (its creation id); the game reads and removes it.</summary>
    public static string TestDriveFile => Path.Combine(Paths.LauncherData, "testdrive.txt");

    /// <summary>
    /// Pre-flight validation: checks that the game is fully installed and the CPU supports the required instructions.
    /// Returns a human-readable error message if anything is missing, or null if everything is fine.
    /// </summary>
    public static string? Problem()
    {
        if (!File.Exists(Paths.GameExe)) return $"The game isn't installed in {Paths.Root} yet: open {(Edition.IsPublic ? "Setup" : "Updates")}.";
        if (!File.Exists(Paths.Eboot)) return $"The decrypted 1.11 EBOOT is missing:\n{Paths.Eboot}";
        if (!Directory.Exists(Paths.GameData)) return $"The game files are missing:\n{Paths.GameData}";
        if (NotX64Problem() is string arch) return arch;
        // Pre-universal builds (a Windows mnr.exe with no march.txt beside it) require a Haswell-class CPU
        if (Paths.GameExeMarch == "haswell" && CpuProblem() is string cpu) return cpu + "\n\nThe Updates page downloads the build for this processor.";
        // A build made for a newer CPU (build.py --march auto picks x86-64-v3 on a PC that has it) moved to an older PC
        if (Paths.GameExeMarch.StartsWith("x86-64-v3") && CpuProblem() is string cpu3) return cpu3 + "\n\nThis build was made for a newer processor: rebuild the game on this PC.";
        return null;
    }

    /// <summary>The game builds for x86-64 and ARM64 (ARM64: Linux and macOS, experimental; Windows on ARM runs the x64
    /// build through its own emulation). Null on those.</summary>
    public static string? NotX64Problem() =>
        !OperatingSystem.IsWindows() && RuntimeInformation.OSArchitecture is not (Architecture.X64 or Architecture.Arm64)
            ? $"The game builds for x86-64 and ARM64 processors; this PC has a {RuntimeInformation.OSArchitecture} one."
            : null;

    /// <summary>
    /// Checks whether the current CPU supports all x86 instruction sets required by the native build.
    /// The build targets Haswell architecture: AVX2, FMA, BMI1, BMI2, LZCNT, MOVBE.
    /// These map to Intel Core 4th gen (2013)+ or AMD Ryzen/Excavator/FX+.
    /// Uses System.Runtime.Intrinsics to query CPUID at runtime.
    /// </summary>
    public static string? CpuProblem()
    {
        var missing = new List<string>();
        try
        {
            if (!System.Runtime.Intrinsics.X86.Avx2.IsSupported) missing.Add("AVX2");
            if (!System.Runtime.Intrinsics.X86.Fma.IsSupported) missing.Add("FMA");
            if (!System.Runtime.Intrinsics.X86.Bmi1.IsSupported) missing.Add("BMI1");
            if (!System.Runtime.Intrinsics.X86.Bmi2.IsSupported) missing.Add("BMI2");
            if (!System.Runtime.Intrinsics.X86.Lzcnt.IsSupported) missing.Add("LZCNT");
            if (System.Runtime.Intrinsics.X86.X86Base.IsSupported && (System.Runtime.Intrinsics.X86.X86Base.CpuId(1, 0).Ecx & (1 << 22)) == 0) missing.Add("MOVBE");
        }
        catch (Exception) { return null; }
        return missing.Count == 0 ? null :
            $"This processor lacks instructions the game build needs ({string.Join(", ", missing)}).\n\nThe build needs an Intel Core 4th generation (2013) or newer, or an AMD Ryzen / FX Excavator or newer.";
    }

    /// <summary>
    /// Explains an exit code of the game: Platform.Current.ExplainExitCode (Windows: NTSTATUS codes such as a missing
    /// instruction, missing DLLs, access violations, stack overflows, out-of-memory, and 3 = Direct3D 11 failed to start;
    /// Linux: 127 = a shared library missing, 128 + signal for crashes), else "exit code N" (hex on Windows, where codes are NTSTATUS).
    /// </summary>
    public static string ExitMeaning(int code) => Plat.Current.ExplainExitCode(code)
        ?? (Plat.Current.Os == Platform.OsKind.Windows ? $"The game stopped with exit code 0x{code:X8}." : $"The game stopped with exit code {code}.");

    /// <summary>Raised (on a worker thread) when the game exits within 20 s of starting: the explanation and the end of the log.</summary>
    public static event Action<string>? EarlyExit;

    // Lazy-initialized RPCN ticket service. Created on first call to Tickets(), lives for the launcher's lifetime.
    static TicketService? tickets;
    static Settings? ticketSettings;

    /// <summary>
    /// Gets (or creates) the local RPCN ticket service. This service runs on a random local port and handles
    /// PSN authentication by translating RPCN credentials into PSN tickets the game understands.
    /// </summary>
    public static TicketService Tickets(Settings s)
    {
        ticketSettings = s;
        return tickets ??= new TicketService(() => (ticketSettings!.RpcnHost, ticketSettings.RpcnUser.Trim(), ticketSettings.RpcnPassword, ticketSettings.RpcnToken.Trim()))
        {   // a join request from someone who isn't a friend only reaches the game when the player lets anyone join
            JoinPolicy = () => JoinTarget.PolicyOf(ticketSettings!.DiscordJoin),
        };
    }

    /// <summary>
    /// Resolves a server hostname to an IPv4 address. The game's host map (MNR_HOSTS) expects IP addresses,
    /// not hostnames. If the input is already an IP, returns it unchanged. If DNS lookup fails, returns the
    /// original string (the game may handle it).
    /// </summary>
    static string ServerIp(string address)
    {
        if (System.Net.IPAddress.TryParse(address, out _)) return address;
        try
        {
            var ip = System.Net.Dns.GetHostAddresses(address).FirstOrDefault(a => a.AddressFamily == System.Net.Sockets.AddressFamily.InterNetwork);
            return ip?.ToString() ?? address;
        }
        catch (Exception) { return address; }
    }

    /// <summary>
    /// Builds the environment variable dictionary passed to the game. Each setting is converted into an MNR_*
    /// environment variable that the native build reads at startup.
    ///
    /// Variables set here (all prefixed MNR_):
    /// - MNR_SAVEDATA_DIR: Custom save profile folder
    /// - MNR_FPS_CAP / MNR_NO_FPS: Frame rate and FPS display
    /// - MNR_MUTE: Audio mute
    /// - MNR_GAME_LOG / MNR_SAVEDATA_LOG: Detailed logging
    /// - MNR_NO_XINPUT: Controller disable (also on Linux, where it switches the SDL gamepads off)
    /// - MNR_RESOLUTION / MNR_ANISO / MNR_FXAA / MNR_FOV / MNR_ASPECT: Graphics settings, the cameras' field of view, wide screens
    /// - MNR_UPSCALE / MNR_UPSCALE_SHARP: sharper upscaling
    /// - MNR_RUMBLE / MNR_RUMBLE_GAIN: the game's controller vibration
    /// - MNR_INPUT_CONFIG: Custom input mapping file
    /// - MNR_MODS / MNR_MOD_PATCHES: Mod paths and patch files
    /// - MNR_RT_ITEMS: the weapons of the player's own Road Trip files
    /// - MNR_UNLOCK_TRACKS / MNR_ALLOW_REMIX: Game feature flags
    /// - MNR_LOW_DETAIL / MNR_GAME_AA: detail level and the game's own 2x anti-aliasing
    /// - MNR_STATUS_FILE: where the game writes what the player is doing (status.json, for the Discord status)
    /// - MNR_JOIN_FILE: a player to join (from Discord's Join button)
    /// - MNR_HOSTS: DNS host override (hostname=IP)
    /// - MNR_NET / MNR_P2P_PORT / MNR_NET_LOG / MNR_P2P_LOG: Online networking
    /// - MNR_NP_ID / MNR_NP_HELPER: RPCN authentication credentials
    /// </summary>
    public static Dictionary<string, string> Environment(Settings s, IEnumerable<Mod> enabledMods)
    {
        var env = new Dictionary<string, string>();   // (the game is lenient about unimplemented system calls by default; MNR_HLE_STRICT=1 stops at the first)
        var profile = Profiles.Active(s);
        if (!profile.IsDefault) env["MNR_SAVEDATA_DIR"] = profile.Folder;
        if (s.FpsCap != 30) env["MNR_FPS_CAP"] = Math.Max(0, s.FpsCap).ToString();   // 0 = unlocked (host.c, rsx.c wait_vblank)
        env["MNR_REPLAYS"] = Math.Max(0, s.Replays).ToString();   // races kept for the Replays page, 0 = none (replay.h)
        if (!s.ShowFps) env["MNR_NO_FPS"] = "1";
        if (s.Speedometer is "kmh" or "mph") env["MNR_SPEEDO"] = s.Speedometer;   // (speedo.h)
        if (s.Mute) env["MNR_MUTE"] = "1";
        if (s.DetailedLog) { env["MNR_GAME_LOG"] = "1"; env["MNR_SAVEDATA_LOG"] = "1"; }
        if (!s.UseController) env["MNR_NO_XINPUT"] = "1";
        if (s.Resolution != 720 && s.Resolution >= 360) env["MNR_RESOLUTION"] = s.Resolution.ToString();   // graphics (rsx_d3d.c; below 720: a smaller main scene)
        if (s.Detail is >= 1 and <= 3) env["MNR_LOW_DETAIL"] = s.Detail.ToString();   // split-screen detail in single player, 3 = below it (host.c)
        if (!s.GameAa) env["MNR_GAME_AA"] = "0";   // the main scene at 1280 wide, not 2560 (rsx_gpu_common.c)
        if (s.Anisotropy > 1) env["MNR_ANISO"] = s.Anisotropy.ToString();
        if (s.Fxaa) env["MNR_FXAA"] = "1";
        if (!string.IsNullOrWhiteSpace(s.ScreenShape)) env["MNR_ASPECT"] = s.ScreenShape.Trim();   // wide screens (rsx_gpu_common.c)
        if (s.DynamicResolution) env["MNR_DYNRES"] = "1";   // (rsx_gpu_common.c; the Vulkan renderer ignores it)
        if (s.FieldOfView != 0) env["MNR_FOV"] = s.FieldOfView.ToString(System.Globalization.CultureInfo.InvariantCulture);   // cameras (host.c fov_adjust)
        if (s.Upscale)
        {
            env["MNR_UPSCALE"] = "1";
            if (s.UpscaleSharpness != 50) env["MNR_UPSCALE_SHARP"] = Math.Clamp(s.UpscaleSharpness, 0, 100).ToString();
        }
        if (!s.Rumble) env["MNR_RUMBLE"] = "0";   // the game's controller vibration (host.c pad_set_act_direct)
        else if (s.RumbleStrength != 100) env["MNR_RUMBLE_GAIN"] = Math.Clamp(s.RumbleStrength, 0, 200).ToString();
        if (ControlMap.Saved) env["MNR_INPUT_CONFIG"] = ControlMap.File;   // keyboard layout, wheels, pedals, ...
        var play = ModManager.ForPlay(s, enabledMods); var (mods, patches) = ModManager.Environment(play);   // (online: none that change gameplay)
        if (RoadTrip.Ready)   // first in the list: its files belong together, so a mod with some of the same gives way
        {
            env["MNR_RT_ITEMS"] = RoadTrip.WeaponsFile;   // (rtmode.h)
            mods = mods.Length > 0 ? RoadTrip.Folder + ";" + mods : RoadTrip.Folder;
        }
        mods = ModSpotHub.AddTo(mods, s, play);
        if (mods.Length > 0) env["MNR_MODS"] = mods;
        if (s.UnlockAllTracks) env["MNR_UNLOCK_TRACKS"] = "1";   // the game marks every career track unlocked (host.c)
        if (s.AllowRemix) env["MNR_ALLOW_REMIX"] = "1";   // the studios open anyone's creations (native.c)
        env["MNR_STATUS_FILE"] = GameStatus.File;   // what the player is doing, for the Discord status (host.c pcst_*)
        env["MNR_TEST_FILE"] = TestDriveFile;   // a track to drive at once, from the track editor (host.c test_drive)
        env["MNR_JOIN_FILE"] = JoinTarget.File;   // a player to join, from Discord's Join button (host.c npb_join_check)
        try { CreationInstaller.UndoRemixPatches(); } catch (Exception) { }   // .CMD bytes an earlier launcher changed
        if (patches.Length > 0) env["MNR_MOD_PATCHES"] = patches;
        // for the game's network layer (as RPCS3's "IP/hosts switches": modnation.ps3.playstationcloud.com=45.32.179.33)
        if (!string.IsNullOrWhiteSpace(s.ServerAddress))   // an empty host name means the game's own server name
        {
            var host = string.IsNullOrWhiteSpace(s.ServerHost) ? "modnation.ps3.playstationcloud.com" : s.ServerHost.Trim();
            env["MNR_HOSTS"] = $"{host}={ServerIp(s.ServerAddress.Trim())}";
        }
        if (s.OnlineEnabled)
        {   // sockets on, and the PSN sign-in answered with tickets from the player's RPCN account (Rpcn.cs)
            env["MNR_NET"] = "1";
            if (s.RacePort > 0 && s.RacePort != 3658) env["MNR_P2P_PORT"] = s.RacePort.ToString();   // this PC's race port
            if (s.DetailedLog) env["MNR_NET_LOG"] = "1";   // connections and transfers in the bug-report log
            if (s.DetailedLog) env["MNR_P2P_LOG"] = "1";   // player-to-player port and signaling (p2p.c)
            if (!string.IsNullOrWhiteSpace(s.RpcnUser) && !string.IsNullOrEmpty(s.RpcnPasswordProtected))
            {
                env["MNR_NP_ID"] = s.RpcnUser.Trim();
                env["MNR_NP_HELPER"] = $"127.0.0.1:{Tickets(s).Port}";
            }
        }
        foreach (var line in s.ExtraEnvironment.Split('\n').Select(l => l.Trim()).Where(l => l.Length > 0 && !l.StartsWith("#")))
        {
            int eq = line.IndexOf('=');
            if (eq > 0) env[line[..eq].Trim()] = line[(eq + 1)..].Trim();
        }
        return env;
    }

    /// <summary>
    /// Starts the native game build with the given settings and enabled mods.
    ///
    /// Launch strategy:
    /// - Windows, KeepConsole true and DetailedLog false: the game runs with a visible console window
    ///   (log output goes to the console + last_run.txt).
    /// - Otherwise (always on Linux, which has no console window to give: Platform.Current.HasGameConsoleWindow):
    ///   the game runs with no console window; all output is captured to last_run.txt
    ///   and flushed every 500ms to avoid blocking the game on busy logs.
    ///
    /// On exit:
    /// - If the game exits within 20 seconds with a non-zero code, raises EarlyExit with a
    ///   human-readable explanation and the last 12 lines of the log.
    /// - Ends the RPCN ticket session when the game closes.
    /// </summary>
    public static Process Start(Settings s, IEnumerable<Mod> enabledMods)
    {
        try
        {   // a Join from Discord that a game long gone never took (host.c npb_join_check removes the file it acts on)
            foreach (var f in new[] { JoinTarget.File, TestDriveFile })   // (nor a Test Drive, host.c test_drive)
            {
                var jf = new FileInfo(f);
                if (jf.Exists && DateTime.UtcNow - jf.LastWriteTimeUtc > TimeSpan.FromMinutes(3)) jf.Delete();
            }
        }
        catch (Exception) { }
        try { CreationInstaller.FixLargePreviews(); } catch (Exception) { }   // or their tracks can't be shared
        bool toFile = !s.KeepConsole || s.DetailedLog || !Plat.Current.HasGameConsoleWindow;   // a detailed log always goes to the file
        try { Plat.Current.MakeExecutable(Paths.GameExe); } catch (Exception) { /* Process.Start says what's wrong */ }   // a copied or extracted build may have lost +x
        var psi = new ProcessStartInfo
        {
            FileName = Paths.GameExe,
            WorkingDirectory = Paths.ReDir,   // the shader cache lives here, shared with run_mnr.bat
            UseShellExecute = false,
            CreateNoWindow = toFile,
            RedirectStandardOutput = toFile,
            RedirectStandardError = toFile,
        };
        psi.ArgumentList.Add(Paths.Eboot);
        psi.ArgumentList.Add("--boot");
        try { File.Delete(GameStatus.File); } catch (Exception) { }   // the last session's status
        HubProblem = ModSpotHub.Wanted(s) ? ModSpotHub.Ensure() : null;   // (a second or two, once)
        foreach (var kv in Environment(s, enabledMods)) psi.Environment[kv.Key] = kv.Value;
        if (!toFile)
        {   // the log window is showing: the game also copies its output to MNR/logs/last_run.txt
            Directory.CreateDirectory(Paths.LogsDir);
            psi.Environment["MNR_LOG_FILE"] = Path.Combine(Paths.LogsDir, "last_run.txt");
        }
        var p = Process.Start(psi) ?? throw new InvalidOperationException("The game didn't start.");
        if (toFile)
        {   // keep the log in MNR/logs/last_run.txt
            Directory.CreateDirectory(Paths.LogsDir);
            // written in blocks and flushed twice a second (flushing every line kept the game waiting on a busy log)
            var log = new StreamWriter(new FileStream(Path.Combine(Paths.LogsDir, "last_run.txt"), FileMode.Create, FileAccess.Write, FileShare.ReadWrite, 1 << 16)) { AutoFlush = false };
            object gate = new(); bool closed = false;
            void Write(string? line) { if (line == null) return; lock (gate) { if (!closed) try { log.WriteLine(line); } catch (Exception) { } } }
            var flusher = new System.Threading.Timer(_ => { lock (gate) { if (!closed) try { log.Flush(); } catch (Exception) { } } }, null, 500, 500);
            p.OutputDataReceived += (_, e) => Write(e.Data);
            p.ErrorDataReceived += (_, e) => Write(e.Data);
            p.Exited += (_, _) =>
            {
                System.Threading.Thread.Sleep(300);   // the last lines are still on their way through the pipe
                lock (gate) { closed = true; flusher.Dispose(); try { log.Dispose(); } catch (Exception) { } }
            };
            p.BeginOutputReadLine(); p.BeginErrorReadLine();
        }
        var started = DateTime.Now;
        p.Exited += (_, _) => tickets?.EndSession();   // sign out of RPCN with the game
        p.Exited += (_, _) =>
        {
            int code; try { code = p.ExitCode; } catch { return; }
            if (code == 0 || DateTime.Now - started > TimeSpan.FromSeconds(20)) return;
            string tail = "";
            if (toFile)
            {
                System.Threading.Thread.Sleep(500);   // let the log writer finish
                try
                {
                    using var fs = new FileStream(Path.Combine(Paths.LogsDir, "last_run.txt"), FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
                    var lines = new StreamReader(fs).ReadToEnd().Split('\n').Select(l => l.TrimEnd()).Where(l => l.Length > 0).TakeLast(12);
                    tail = $"\n\nLast lines of {Path.Combine("logs", "last_run.txt")}:\n" + string.Join("\n", lines);
                }
                catch (Exception) { }
            }
            else tail = $"\n\nFor details, untick \"Show the log window\" in Settings (the log then goes to {Path.Combine("logs", "last_run.txt")}) and try again.";
            EarlyExit?.Invoke(ExitMeaning(code) + tail);
        };
        // PORT: events are switched on only after every handler is attached. A game that fails to start (a missing shared
        // library: exit 127 within milliseconds) had exited before the handlers were added, and its explanation was never shown.
        p.EnableRaisingEvents = true;
        Running = p;
        try { DiscordPresence.Start(() => s, register: false); } catch (Exception) { }   // (the window app started it already)
        return p;
    }
}
