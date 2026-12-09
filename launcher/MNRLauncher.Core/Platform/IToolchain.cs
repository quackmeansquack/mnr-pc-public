using System.Diagnostics;

namespace MNRLauncher.Core.Platform;

/// <summary>One thing the build (or the game) needs, and whether this PC has it.</summary>
/// <param name="Id">Stable id: "clang", "lld", "python", "sdl3", "shaderc", "vulkan", "vulkan-driver", "llvm-mingw".</param>
/// <param name="Name">What the player reads: "C compiler (clang)".</param>
/// <param name="Present">Found and usable.</param>
/// <param name="Detail">Version found, or why it isn't usable ("clang 17: too old, needs 18 or newer").</param>
/// <param name="Required">False for something the build can do without (ld.lld: no ThinLTO, a slower game).</param>
/// <param name="ForBuild">Needed to build the game.</param>
/// <param name="ForPlay">Needed to run the built game (shared libraries, a Vulkan driver).</param>
public sealed record ToolRequirement(string Id, string Name, bool Present, string Detail, bool Required = true, bool ForBuild = true, bool ForPlay = false);

/// <summary>The result of <see cref="IToolchain.Check"/>.</summary>
/// <param name="Items">Every requirement, present or not.</param>
/// <param name="Distro">The Linux distribution's name from /etc/os-release ("Fedora Linux 45"), null on Windows.</param>
/// <param name="InstallCommand">One command that installs everything missing, for this distro
/// ("sudo dnf install clang lld SDL3-devel ..."), or null when nothing is missing or the distro is unknown.</param>
/// <param name="InstallHint">Plain-language advice when there's no single command (unknown distro: the package names
/// to look for).</param>
public sealed record ToolchainReport(IReadOnlyList<ToolRequirement> Items, string? Distro, string? InstallCommand, string? InstallHint)
{
    public bool ReadyToBuild => Items.All(i => i.Present || !i.Required || !i.ForBuild);
    public bool ReadyToPlay => Items.All(i => i.Present || !i.Required || !i.ForPlay);
    public IEnumerable<ToolRequirement> Missing => Items.Where(i => !i.Present && i.Required);
}

/// <summary>Thrown by <see cref="IToolchain.Provision"/> when the player has to install something themselves (Linux).
/// The Setup page shows the report: what is missing and the command to install it.</summary>
public sealed class ToolchainMissingException(ToolchainReport report)
    : Exception("Some tools the build needs aren't installed: " + string.Join(", ", report.Missing.Select(m => m.Name)) +
                (report.InstallCommand != null ? "\n\nInstall them with:\n" + report.InstallCommand : report.InstallHint != null ? "\n\n" + report.InstallHint : ""))
{
    public ToolchainReport Report { get; } = report;
}

/// <summary>The C toolchain, Python and libraries that build.py needs (GameSetup stage 4 "Tools"), and how to start it
/// (stage 5 "Build").
///
/// Windows: llvm-mingw and the embeddable Python are downloaded into &lt;root&gt;/tools (checksummed), as the WPF
/// launcher does; build.py finds the compiler there.
/// Linux: nothing is downloaded. The system's clang, ld.lld, python3 and the SDL3 / shaderc / Vulkan development
/// packages are checked (a tiny test compile per library: exactly what the build will need), and what's missing is
/// reported with the distribution's install command (dnf / apt / pacman / zypper). SteamOS, which has no headers and a
/// read-only system, is the exception: Provision downloads a sysroot matching the installed SteamOS (SteamOsSysroot).</summary>
public interface IToolchain
{
    /// <summary>Whether <see cref="Provision"/> can fetch what's missing by itself (Windows) or only report it (Linux).</summary>
    bool CanProvision { get; }

    /// <summary>What's present and what's missing. Quick (well under a second on Linux; file checks on Windows), but
    /// runs processes: call it off the UI thread.</summary>
    /// <param name="toolsDir">&lt;root&gt;/tools: where Windows keeps the downloaded tools (Linux ignores it).</param>
    ToolchainReport Check(string toolsDir);

    /// <summary>Makes the toolchain ready: downloads (Windows; progress through <paramref name="report"/>, fraction &lt; 0
    /// for "unknown") or checks (Linux: throws <see cref="ToolchainMissingException"/> when something is missing).</summary>
    Task Provision(string toolsDir, Action<string, double> report, CancellationToken ct);

    /// <summary>The process that runs build.py in <paramref name="recompDir"/> with the given arguments (the platform
    /// adds "-I", "--target" and anything it needs, e.g. dropping --pgo-use when the system clang can't read the
    /// profile). Redirect and start it as GameSetup.Build does.</summary>
    ProcessStartInfo BuildProcess(string toolsDir, string recompDir, IEnumerable<string> buildArgs);
}
