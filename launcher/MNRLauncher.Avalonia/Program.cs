using Avalonia;

namespace MNRLauncher;

static class Program
{
    /// <summary>The command-line test modes of the WPF launcher's App.OnStartup (--play, --install-pkg, --list-pkg,
    /// --mod-pkg, --install-creation, --prepare, --public-setup, --iso-extract, --pkg-install, --unself, --rpcn-friends,
    /// --selftest; Services/TestModes.cs) run here, before any window, with the same arguments and output files. Only
    /// --shot needs the UI: it starts the app, which draws every page in every theme to PNG files and exits (App.axaml.cs).</summary>
    [STAThread]
    public static int Main(string[] args)
    {
        if (TestModes.Run(args) is int code) return code;
        return BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    public static AppBuilder BuildAvaloniaApp() => AppBuilder.Configure<App>().UsePlatformDetect().LogToTrace();
}
