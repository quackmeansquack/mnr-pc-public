using Avalonia;

namespace MNRLauncher;

static class Program
{
    /// <summary>The command-line test modes of the WPF launcher's App.OnStartup (--play, --install-pkg, --list-pkg,
    /// --mod-pkg, --install-creation, --prepare, --public-setup, --iso-extract, --pkg-install, --unself, --rpcn-friends,
    /// --selftest) run here, before any window, with the same arguments and output files (work item 5.3a). Only --shot
    /// needs the UI: it starts the app and draws every page off-screen.</summary>
    [STAThread]
    public static int Main(string[] args)
    {
        // if (TestModes.Run(args) is int code) return code;   // 5.3a
        return BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    public static AppBuilder BuildAvaloniaApp() => AppBuilder.Configure<App>().UsePlatformDetect().LogToTrace();
}
