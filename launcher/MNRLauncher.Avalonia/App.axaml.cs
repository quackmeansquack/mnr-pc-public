using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;
using MNRLauncher.Core;

namespace MNRLauncher;

public partial class App : Application
{
    public override void Initialize() => AvaloniaXamlLoader.Load(this);

    public override void OnFrameworkInitializationCompleted()
    {
        var desktop = ApplicationLifetime as IClassicDesktopStyleApplicationLifetime;
        var shot = ShotOptions.Parse(desktop?.Args ?? []);
        // the saved theme before the window: no flash of the default colours (--shot: each theme in turn)
        try { ThemeApplier.Apply(shot?.Theme ?? Settings.Load().Theme); } catch (Exception) { ThemeApplier.Apply(Themes.Default); }
        if (desktop != null)
        {
            var w = new MainWindow(shot != null);
            desktop.MainWindow = w;
            if (System.Environment.GetEnvironmentVariable("MNR_LAUNCHER_OFFSCREEN") == "1")
            {   // (tests) the whole launcher, out of sight
                w.ShowActivated = false; w.WindowStartupLocation = Avalonia.Controls.WindowStartupLocation.Manual; w.Opened += (_, _) => w.Position = new PixelPoint(-30000, -30000);
            }
            if (shot != null)
            {   // (tests) --shot <folder> [theme]: every page drawn to PNG files, then exit
                w.ShowActivated = false; w.ShowInTaskbar = false;
                w.WindowStartupLocation = Avalonia.Controls.WindowStartupLocation.Manual; w.Position = new PixelPoint(-30000, -30000);   // (nothing to see on the desktop)
                if (System.Environment.GetEnvironmentVariable("MNR_SHOT_SIZE")?.Split('x') is [var sw, var sh] && int.TryParse(sw, out var iw) && int.TryParse(sh, out var ih)) { w.Width = iw; w.Height = ih; }
                w.Opened += async (_, _) =>
                {
                    int code = 0;
                    try { Console.WriteLine($"{await w.SaveShots(shot)} pictures in {shot.Folder}"); }
                    catch (Exception ex) { Console.Error.WriteLine(ex); code = 1; }
                    desktop.Shutdown(code);
                };
            }
        }
        base.OnFrameworkInitializationCompleted();
    }
}
