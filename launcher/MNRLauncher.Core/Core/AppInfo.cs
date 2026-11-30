using System.Reflection;

namespace MNRLauncher.Core;

/// <summary>What BugReport and the pages show about the running launcher.</summary>
public static class AppInfo
{
    /// <summary>The release the launcher was built for (publish_release.py sets the informational version), else the
    /// assembly version of the program: the WPF launcher's MainWindow.LauncherVersion.</summary>
    public static string LauncherVersion
    {
        get
        {
            var asm = Assembly.GetEntryAssembly() ?? typeof(AppInfo).Assembly;
            var info = asm.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion;
            if (!string.IsNullOrEmpty(info)) { var plus = info.IndexOf('+'); return plus > 0 ? info[..plus] : info; }
            return asm.GetName().Version?.ToString() ?? "?";
        }
    }
}
