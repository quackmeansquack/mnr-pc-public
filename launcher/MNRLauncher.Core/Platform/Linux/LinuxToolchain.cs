using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using System.Text.RegularExpressions;

namespace MNRLauncher.Core.Platform.Linux;

/// <summary>The Linux build needs the system's tools (build.py --target linux: clang or $CC, python3, and the SDL3,
/// shaderc and Vulkan development packages; ld.lld for ThinLTO). Nothing is downloaded: Check() finds what's missing and
/// the distribution's package manager command that installs it.
///
/// Libraries are checked by compiling and linking a three-line C program against each (in parallel; well under a
/// second): exactly what the build will do, whatever the distribution's header and library layout. Without a compiler
/// they are checked by their header files only. For playing, the runtime libraries must load and a Vulkan driver
/// (an ICD manifest) must exist.
///
/// SteamOS (Steam Deck) is the exception: it has no headers and a read-only system, so Provision downloads the build's
/// packages, matching the installed SteamOS version, into &lt;root&gt;/tools/steamos-sysroot (<see cref="SteamOsSysroot"/>)
/// and the build uses the clang in there.</summary>
[UnsupportedOSPlatform("windows")]
public sealed partial class LinuxToolchain : IToolchain
{
    public bool CanProvision => false;

    /// <summary>A package family: its install command and the package (or packages) for each requirement id.
    /// Package names checked on Fedora 45; the others from the distributions' package indexes - confirm on each
    /// (PORTING_LAUNCHER.md, open questions).</summary>
    sealed record Family(string Command, Dictionary<string, string> Packages, string DriverHint);

    static readonly Dictionary<string, Family> Families = new()
    {
        ["fedora"] = new("sudo dnf install", new()
        {
            ["clang"] = "clang", ["lld"] = "lld", ["python"] = "python3", ["sdl3"] = "SDL3-devel", ["shaderc"] = "libshaderc-devel",
            ["vulkan"] = "vulkan-loader-devel vulkan-headers", ["vulkan-driver"] = "mesa-vulkan-drivers",
        }, "NVIDIA: the driver from RPM Fusion (akmod-nvidia) includes Vulkan."),
        ["debian"] = new("sudo apt install", new()
        {
            ["clang"] = "clang", ["lld"] = "lld", ["python"] = "python3", ["sdl3"] = "libsdl3-dev", ["shaderc"] = "libshaderc-dev",
            ["vulkan"] = "libvulkan-dev", ["vulkan-driver"] = "mesa-vulkan-drivers",
        }, "NVIDIA: the proprietary driver package includes Vulkan."),
        ["arch"] = new("sudo pacman -S --needed", new()
        {
            ["clang"] = "clang", ["lld"] = "lld", ["python"] = "python", ["sdl3"] = "sdl3", ["shaderc"] = "shaderc",
            ["vulkan"] = "vulkan-icd-loader vulkan-headers", ["vulkan-driver"] = "vulkan-radeon",
        }, "Vulkan driver: vulkan-radeon (AMD), vulkan-intel (Intel) or nvidia-utils (NVIDIA)."),
        ["suse"] = new("sudo zypper install", new()
        {
            ["clang"] = "clang", ["lld"] = "lld", ["python"] = "python3", ["sdl3"] = "SDL3-devel", ["shaderc"] = "shaderc-devel",
            ["vulkan"] = "vulkan-devel", ["vulkan-driver"] = "libvulkan_radeon",
        }, "Vulkan driver: libvulkan_radeon (AMD), libvulkan_intel (Intel), or the NVIDIA driver."),
    };

    static string? EnvCC => Environment.GetEnvironmentVariable("CC") is { Length: > 0 } cc ? cc : null;
    static readonly Lazy<bool> SteamOs = new(() => SteamOsSysroot.IsSteamOs(OsRelease()));
    /// <summary>SteamOS without $CC set: the build's compiler comes from the downloaded sysroot.</summary>
    static bool UseSysroot => SteamOs.Value && EnvCC == null;
    static string Compiler(string toolsDir) => EnvCC ?? (UseSysroot ? SteamOsSysroot.Compiler(toolsDir) : "clang");   // build.py: $CC or clang

    public ToolchainReport Check(string toolsDir)
    {
        var (distro, family) = Distro();
        if (UseSysroot && SteamOsSysroot.NotReadyReason(toolsDir) is { } why) return SteamOsNotReady(distro, why);
        var items = new List<ToolRequirement>();
        var compiler = Compiler(toolsDir);
        var clang = Run(compiler, "--version");
        var clangVer = clang is { code: 0 } ? VersionIn(clang.Value.output) : null;
        items.Add(new("clang", "C compiler (clang)", clangVer != null, clangVer ?? $"{compiler} not found"));
        var lld = UseSysroot ? Path.Combine(SteamOsSysroot.BinDir(toolsDir), "ld.lld") is var l && File.Exists(l) ? l : null : Which("ld.lld");
        items.Add(new("lld", "Linker for whole-program optimisation (ld.lld)", lld != null, lld ?? "not found: the build works, the game runs slower", Required: false));
        var py = Run("python3", "--version");
        var pyVer = py is { code: 0 } ? VersionIn(py.Value.output) : null;
        items.Add(new("python", "Python 3", pyVer != null, pyVer ?? "python3 not found"));

        var probes = new (string id, string name, string header, string body, string lib)[]
        {
            ("sdl3", "SDL3 (window, sound, controllers)", "SDL3/SDL.h", "return SDL_GetVersion() == 0;", "-lSDL3"),
            ("shaderc", "shaderc (shader compiler)", "shaderc/shaderc.h", "shaderc_compiler_t c = shaderc_compiler_initialize(); return c == 0;", "-lshaderc_shared"),
            ("vulkan", "Vulkan (graphics)", "vulkan/vulkan.h", "uint32_t v = 0; return (int)vkEnumerateInstanceVersion(&v);", "-lvulkan"),
        };
        var results = new ToolRequirement[probes.Length];
        Parallel.For(0, probes.Length, i =>
        {
            var p = probes[i];
            bool ok; string detail;
            if (clangVer != null) { (ok, detail) = Probe(compiler, p.header, p.body, p.lib); }
            else { ok = HeaderExists(p.header); detail = ok ? "headers found (not test-compiled: no compiler)" : $"{p.header} not found"; }
            results[i] = new ToolRequirement(p.id, p.name, ok, detail, ForBuild: true, ForPlay: false);
        });
        items.AddRange(results);

        foreach (var (id, name, so) in new[] { ("sdl3-run", "SDL3 library", "libSDL3.so.0"), ("shaderc-run", "shaderc library", "libshaderc_shared.so.1"), ("vulkan-run", "Vulkan loader", "libvulkan.so.1") })
        {
            bool ok = NativeLibrary.TryLoad(so, out var h);
            if (ok) NativeLibrary.Free(h);
            items.Add(new(id, name, ok, ok ? so : $"{so} not found", ForBuild: false, ForPlay: true));
        }
        var icd = new[] { "/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d", "/usr/local/share/vulkan/icd.d" }
            .Where(Directory.Exists).SelectMany(d => Directory.EnumerateFiles(d, "*.json")).Where(f => !Path.GetFileName(f).StartsWith("lvp_")).ToList();   // (lvp: llvmpipe, the CPU renderer, far too slow)
        items.Add(new("vulkan-driver", "Vulkan driver for the graphics card", icd.Count > 0, icd.Count > 0 ? $"{icd.Count} driver manifest(s)" : "no Vulkan driver found", ForBuild: false, ForPlay: true));

        string? command = null, hint = null;
        var missing = items.Where(i => !i.Present && (i.Required || i.Id == "lld")).Select(i => i.Id.Replace("-run", "")).Distinct().ToList();
        if (missing.Count > 0)
        {
            if (family != null && !UseSysroot)
            {
                var pkgs = missing.Where(family.Packages.ContainsKey).SelectMany(m => family.Packages[m].Split(' ')).Distinct().ToList();
                if (pkgs.Count > 0) command = $"{family.Command} {string.Join(' ', pkgs)}";
                if (missing.Contains("vulkan-driver")) hint = family.DriverHint;
            }
            if (UseSysroot) { command = null; hint = "SteamOS: the compiler and libraries were downloaded into the install folder's tools/steamos-sysroot but don't work. Delete that folder and press Set up to download them again."; }
            else if (family == null) hint = "Install with your distribution's package manager: clang, lld, python3, and the development packages of SDL3, shaderc and the Vulkan loader, plus your graphics card's Vulkan driver.";
        }
        return new ToolchainReport(items, distro, command, hint);
    }

    const string SteamOsHint = "SteamOS: you don't need to install anything. Set up downloads the compiler and the libraries' headers for " +
        "this SteamOS version (about 200 MB, from SteamOS's own package server) into the install folder. No developer mode or password is needed.";

    /// <summary>SteamOS before the sysroot is downloaded: everything the build needs is "downloaded by Set up".</summary>
    ToolchainReport SteamOsNotReady(string? distro, string why)
    {
        var items = new List<ToolRequirement>
        {
            new("clang", "C compiler (clang)", false, why),
            new("lld", "Linker for whole-program optimisation (ld.lld)", false, why, Required: false),
        };
        var py = Run("python3", "--version");
        var pyVer = py is { code: 0 } ? VersionIn(py.Value.output) : null;
        items.Add(new("python", "Python 3", pyVer != null, pyVer ?? "python3 not found"));
        items.Add(new("sdl3", "SDL3 (window, sound, controllers)", false, "headers: " + why, ForBuild: true, ForPlay: false));
        items.Add(new("shaderc", "shaderc (shader compiler)", false, "headers: " + why, ForBuild: true, ForPlay: false));
        items.Add(new("vulkan", "Vulkan (graphics)", false, "headers: " + why, ForBuild: true, ForPlay: false));
        return new ToolchainReport(items, distro, null, SteamOsHint);
    }

    public Task Provision(string toolsDir, Action<string, double> report, CancellationToken ct) => Task.Run(async () =>
    {
        if (UseSysroot && SteamOsSysroot.NotReadyReason(toolsDir) != null) await SteamOsSysroot.Fetch(toolsDir, report, ct);
        report("Checking the compiler, Python and libraries…", -1);
        var r = Check(toolsDir);
        if (!r.ReadyToBuild) throw new ToolchainMissingException(r);
        report("Tools ready.", 1);
    }, ct);

    public ProcessStartInfo BuildProcess(string toolsDir, string recompDir, IEnumerable<string> buildArgs)
    {
        var psi = new ProcessStartInfo("python3") { WorkingDirectory = recompDir, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
        psi.ArgumentList.Add("-I");
        psi.ArgumentList.Add("build.py");
        psi.ArgumentList.Add("--target"); psi.ArgumentList.Add("linux");
        foreach (var a in buildArgs) psi.ArgumentList.Add(a);
        if (UseSysroot)
        {   // build.py runs $CC and looks for ld.lld on PATH
            psi.Environment["CC"] = SteamOsSysroot.Compiler(toolsDir);
            psi.Environment["PATH"] = SteamOsSysroot.BinDir(toolsDir) + ":" + (Environment.GetEnvironmentVariable("PATH") ?? "/usr/bin");
        }
        return psi;
    }

    // ------------------------------------------------------------------------------------------------ helpers
    static (int code, string output)? Run(string file, params string[] args)
    {
        try
        {
            var psi = new ProcessStartInfo(file) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true, RedirectStandardInput = true };
            foreach (var a in args) psi.ArgumentList.Add(a);
            using var p = Process.Start(psi);
            if (p == null) return null;
            p.StandardInput.Close();
            var err = p.StandardError.ReadToEndAsync();
            var o = p.StandardOutput.ReadToEnd();
            if (!p.WaitForExit(15000)) { try { p.Kill(true); } catch (Exception) { } return null; }
            return (p.ExitCode, o + err.Result);
        }
        catch (Exception) { return null; }   // not installed
    }

    [GeneratedRegex(@"(\d+\.\d+(\.\d+)?)")] private static partial Regex VersionRx();
    static string? VersionIn(string s) => VersionRx().Match(s) is { Success: true } m ? m.Groups[1].Value : null;

    static string? Which(string exe) =>
        (Environment.GetEnvironmentVariable("PATH") ?? "").Split(':', StringSplitOptions.RemoveEmptyEntries)
            .Select(d => Path.Combine(d, exe)).FirstOrDefault(File.Exists);

    static bool HeaderExists(string header) =>
        new[] { "/usr/include", "/usr/local/include" }.Any(d => File.Exists(Path.Combine(d, header)));

    /// <summary>Compiles and links a tiny program using the library; (works, the first error line otherwise).</summary>
    static (bool, string) Probe(string compiler, string header, string body, string lib)
    {
        var dir = Directory.CreateTempSubdirectory("mnr-probe-");
        try
        {
            var src = Path.Combine(dir.FullName, "probe.c");
            File.WriteAllText(src, $"#include <stdint.h>\n#include <{header}>\nint main(void) {{ {body} }}\n");
            var r = Run(compiler, src, "-o", Path.Combine(dir.FullName, "probe"), lib);
            if (r is { code: 0 }) return (true, "ok");
            var first = r?.output.Split('\n').FirstOrDefault(l => l.Contains("error")) ?? "the test program didn't build";
            return (false, first.Trim());
        }
        finally { try { dir.Delete(true); } catch (Exception) { } }
    }

    /// <summary>/etc/os-release: the distribution's name and its package family (ID, then ID_LIKE).</summary>
    static Dictionary<string, string> OsRelease()
    {
        try
        {
            return File.ReadAllLines("/etc/os-release").Select(l => l.Split('=', 2)).Where(p => p.Length == 2)
                       .GroupBy(p => p[0]).ToDictionary(g => g.Key, g => g.First()[1].Trim('"'));
        }
        catch (Exception) { return []; }
    }

    static (string? name, Family? family) Distro()
    {
        try
        {
            var kv = OsRelease();
            var name = kv.GetValueOrDefault("PRETTY_NAME") ?? kv.GetValueOrDefault("NAME");
            var ids = (kv.GetValueOrDefault("ID", "") + " " + kv.GetValueOrDefault("ID_LIKE", "")).Split(' ', StringSplitOptions.RemoveEmptyEntries);
            foreach (var id in ids)
            {
                var key = id switch
                {
                    "fedora" or "rhel" or "centos" or "nobara" => "fedora",
                    "debian" or "ubuntu" or "linuxmint" or "pop" => "debian",
                    "arch" or "manjaro" or "endeavouros" or "cachyos" => "arch",
                    "opensuse" or "opensuse-tumbleweed" or "opensuse-leap" or "suse" => "suse",
                    _ => null,
                };
                if (key == null) continue;
                var f = Families[key];
                // image-based systems (Silverblue, Kinoite, Bazzite...): packages are layered, not installed
                if (key == "fedora" && File.Exists("/run/ostree-booted")) f = f with { Command = "sudo rpm-ostree install" };
                return (name, f);
            }
            return (name, null);
        }
        catch (Exception) { return (null, null); }
    }
}
