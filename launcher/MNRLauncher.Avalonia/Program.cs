using Avalonia;
using MNRLauncher.Core;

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
        if (args.Length == 3 && args[0] == Updater.FinishArg) return Updater.FinishUpdate(args[1], args[2]);   // a downloaded launcher takes the old one's place
        if (TestModes.Run(args) is int code) return code;
        return BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    /// <summary>MNR_LAUNCHER_TOUCH=0: X11 without XInput2 touch (pointer events only). For X servers on Android
    /// (Termux-X11, VNC desktops) where the launcher drew but its buttons didn't take clicks.</summary>
    public static AppBuilder BuildAvaloniaApp()
    {
        var b = AppBuilder.Configure<App>().UsePlatformDetect().LogToTrace();
        if (Environment.GetEnvironmentVariable("MNR_LAUNCHER_TOUCH") == "0")
            b = b.With(new X11PlatformOptions { EnableMultiTouch = false, EnableIme = false });
        return b;
    }
}
