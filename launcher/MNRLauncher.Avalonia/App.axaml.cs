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
            if (shot != null)
            {   // (tests) --shot <folder> [theme]: every page drawn to PNG files, then exit
                w.ShowActivated = false; w.ShowInTaskbar = false;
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
