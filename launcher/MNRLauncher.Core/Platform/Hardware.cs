using System.Diagnostics;

namespace MNRLauncher.Core.Platform;

/// <summary>A graphics chip as the system describes it (GraphicsAuto sorts them). VendorId and DeviceId are the PCI ids (0: not
/// known), DedicatedMemory its own memory in bytes (-1: not known), OnBoard that the system says it is part of the processor.</summary>
public sealed record GraphicsAdapter(string Name, int VendorId = 0, int DeviceId = 0, long DedicatedMemory = -1, bool OnBoard = false);

/// <summary>How the PC is powered: on its battery, or in a power-saving mode.</summary>
public sealed record PowerState(bool OnBattery, bool Saving)
{
    public static readonly PowerState Normal = new(false, false);

    /// <summary>The state under a Linux /sys/class/power_supply, with /sys/firmware/acpi/platform_profile's content.</summary>
    public static PowerState FromSysfs(string supplies, string profileFile)
    {
        static string Read(string f) { try { return File.ReadAllText(f).Trim(); } catch (Exception) { return ""; } }
        bool battery = false, mains = false;
        if (Directory.Exists(supplies))
            foreach (var s in Directory.GetFileSystemEntries(supplies))
            {
                if (Read(Path.Combine(s, "scope")) == "Device") continue;   // a controller's or mouse's own battery
                if (Read(Path.Combine(s, "type")) == "Battery") battery |= Read(Path.Combine(s, "status")) == "Discharging";
                else mains |= Read(Path.Combine(s, "online")) is "1" or "2";
            }
        return new PowerState(battery && !mains, Read(profileFile) == "low-power");
    }

    /// <summary>The state in macOS's "pmset -g batt" and "pmset -g".</summary>
    public static PowerState FromPmset(string batt, string settings) => new(batt.Contains("'Battery Power'", StringComparison.Ordinal),
        settings.Split('\n').Any(l => l.Split(' ', StringSplitOptions.RemoveEmptyEntries) is ["lowpowermode", "1", ..]));

    /// <summary>The Play page's note: its title and what to do, or null when there's nothing to say.</summary>
    public (string title, string text)? Note(OsKind os)
    {
        var mode = os switch { OsKind.Windows => "Windows", OsKind.MacOS => "macOS", _ => "This PC" };
        const string slow = "The game may run slower like this. ";
        return (OnBattery, Saving) switch
        {
            (true, true) => ("On battery, saving power", slow + "Plug in the charger and turn off power saving for the best speed."),
            (true, false) => ("Running on battery", slow + "Plug in the charger for the best speed."),
            (false, true) => ($"{mode} is saving power", slow + (os == OsKind.Windows ? "Pick another power mode in the Windows power settings for the best speed." : "Turn off power saving in the system settings for the best speed.")),
            _ => null,
        };
    }

    /// <summary>A system tool's output, or "" when it fails or takes too long.</summary>
    internal static string Output(string file, int timeoutMs, params string[] args)
    {
        try
        {
            var psi = new ProcessStartInfo(file) { UseShellExecute = false, RedirectStandardOutput = true };
            foreach (var a in args) psi.ArgumentList.Add(a);
            using var p = Process.Start(psi);
            if (p == null) return "";
            var text = p.StandardOutput.ReadToEndAsync();
            if (text.Wait(timeoutMs)) return text.Result;
            p.Kill();
        }
        catch (Exception) { }
        return "";
    }
}
