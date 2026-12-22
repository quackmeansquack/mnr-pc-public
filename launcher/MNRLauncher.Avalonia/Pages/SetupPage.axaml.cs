using Avalonia;
using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Pages;

/// <summary>(public edition) Where the game comes from: the player points the launcher at their disc (image or folder),
/// their 1.11 update package and, for voice chat when their disc
/// copy lacks it, a PS3 system update file; Set up then runs GameSetup's steps. Shown at start while anything is missing.
/// On Linux nothing is downloaded: stage 4 checks the system's compiler, Python and libraries, and this page lists them with
/// the install command for the distribution (a checklist, a Copy button, "Check again").</summary>
public partial class SetupPage : UserControl, IRefresh, IShotPage
{
    CancellationTokenSource? cts;
    /// <summary>Linux: the system provides the tools (nothing to download), so the page shows them as a checklist.</summary>
    readonly bool checkTools = !Plat.Current.Toolchain.CanProvision;
    Task toolsTask = Task.CompletedTask;
    int toolsRun;

    /// <summary>Creates the setup page.</summary>
    public SetupPage()
    {
        InitializeComponent();
        if (checkTools)
        {
            ToolsPanel.IsVisible = true;
            Intro.Text = "The PC version is made from your own copy of ModNation Racers: the US disc (BCUS98167) or a European disc (BCES00764 or BCES00701), and that disc's 1.11 update. Point the launcher at your files below, then press Set up. It copies the disc, installs your update package, downloads the C compiler and the libraries the build needs (below) and builds the game on this PC, once: about 10 to 30 minutes. About 20 GB of free space is needed.";
        }
    }

    /// <summary>Shows the state of each setup step (disc, update, voice, build) and enables the applicable buttons.</summary>
    public void Refresh()
    {
        if (cts != null) return;
        DiscState.Text = GameSetup.DiscDone ? "✓ The disc files are copied." : "Not set up yet.";
        UpdateState.Text = GameSetup.UpdateDone ? "✓ The 1.11 update is installed." : "Not installed yet.";
        VoiceState.Text = GameSetup.VoiceReady ? "✓ Found: voice chat will work." : "Not found (the game still runs; voice chat stays off until a system update file is given).";
        SetupButton.Content = GameSetup.Complete ? "Set up (everything is ready)" : "Set up";
        RebuildButton.IsEnabled = GameSetup.DiscDone && GameSetup.UpdateDone;
        Status.Text = GameSetup.Complete ? "The game is ready to play." : "";
        if (checkTools) toolsTask = CheckToolsAsync();
    }

    /// <summary>--shot: waits until the tool checklist is filled in.</summary>
    public Task PrepareForShot() => toolsTask;

    // ------------------------------------------------------------------------------------------------ the Linux checklist

    /// <summary>Checks the system's tools (runs processes: off the UI thread) and shows the result.</summary>
    async Task CheckToolsAsync()
    {
        int run = ++toolsRun;
        ToolsState.Text = "Checking what is installed...";
        CheckToolsButton.IsEnabled = false;
        ToolchainReport? report = null;
        try { report = await Task.Run(GameSetup.CheckTools); }
        catch (Exception ex) { if (run == toolsRun) ToolsState.Text = "Couldn't check the tools: " + ex.Message; }
        if (run != toolsRun) return;   // a newer check is under way
        CheckToolsButton.IsEnabled = true;
        if (report != null) ShowReport(report);
    }

    void CheckTools_Click(object? sender, RoutedEventArgs e) { if (cts == null) toolsTask = CheckToolsAsync(); }

    /// <summary>Fills the checklist: each requirement with a tick or cross, then the install command (or the advice for a
    /// distribution without one).</summary>
    void ShowReport(ToolchainReport r)
    {
        ToolsState.Text = r.ReadyToBuild ? "✓ Everything the build needs is installed." : "The build needs some tools that are not installed yet.";
        ToolsDistro.IsVisible = r.Distro != null;
        ToolsDistro.Text = r.Distro != null ? $"Detected system: {r.Distro}" : "";
        ToolList.Children.Clear();
        foreach (var t in r.Items)
        {
            var glyph = t.Present ? "✓" : t.Required ? "✗" : "–";
            var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
            row.Children.Add(Colored(new TextBlock { Text = glyph, Width = 16, FontWeight = FontWeight.Bold }, t.Present ? "Good" : t.Required ? "Warn" : "SubText"));
            row.Children.Add(Colored(new TextBlock { Text = t.Name + (t.Required ? "" : " (optional)") }, "Text"));
            if (t.Detail.Length > 0) row.Children.Add(Colored(new TextBlock { Text = t.Detail, FontSize = 12, VerticalAlignment = VerticalAlignment.Center }, "SubText"));
            ToolList.Children.Add(row);
        }
        bool missing = r.Missing.Any();
        CommandCard.IsVisible = missing && r.InstallCommand != null;
        CommandBox.Text = r.InstallCommand ?? "";
        ToolsHint.IsVisible = missing && r.InstallCommand == null && r.InstallHint != null;
        ToolsHint.Text = r.InstallHint ?? "";
    }

    TextBlock Colored(TextBlock tb, string brushKey)
    {
        tb.Bind(TextBlock.ForegroundProperty, this.GetResourceObservable(brushKey));
        return tb;
    }

    async void Copy_Click(object? sender, RoutedEventArgs e)
    {
        var text = CommandBox.Text;
        if (string.IsNullOrEmpty(text)) return;
        try { if (TopLevel.GetTopLevel(this)?.Clipboard is { } cb) await cb.SetTextAsync(text); }
        catch (Exception) { return; }
        CopyButton.Content = "Copied";
        await Task.Delay(1500);
        CopyButton.Content = "Copy";
    }

    /// <summary>Linux: the toolchain check failed during Set up / Rebuild: show the list and say what to do.</summary>
    void ToolsMissing(ToolchainMissingException ex)
    {
        ShowReport(ex.Report);
        Status.Text = "Some tools the build needs aren't installed (listed under 4). Install them, press Check again, then press Set up: it continues where it stopped.";
    }

    // ------------------------------------------------------------------------------------------------ the sources

    /// <summary>Lets the player pick a disc image (.iso) as the game source.</summary>
    async void PickIso_Click(object? sender, RoutedEventArgs e)
    {
        var f = await Dialogs.OpenFiles("Your ModNation Racers disc image", [("Disc images", ["*.iso"])]);
        if (f.Count > 0) DiscSource.Text = f[0];
    }
    /// <summary>Lets the player pick an extracted disc folder (containing PS3_GAME).</summary>
    async void PickDiscFolder_Click(object? sender, RoutedEventArgs e)
    {
        var d = await Dialogs.OpenFolder("The game folder from your disc dump (containing PS3_GAME)");
        if (d != null) DiscSource.Text = d;
    }
    /// <summary>Lets the player pick the 1.11 update package.</summary>
    async void PickPkg_Click(object? sender, RoutedEventArgs e)
    {
        var f = await Dialogs.OpenFiles("The ModNation Racers 1.11 update package", [("PS3 packages", ["*.pkg"])]);
        if (f.Count > 0) UpdateSource.Text = f[0];
    }
    /// <summary>Lets the player pick a PS3 system update file for voice chat.</summary>
    async void PickPup_Click(object? sender, RoutedEventArgs e)
    {
        var f = await Dialogs.OpenFiles("A PS3 system update file", [("PS3 system update (PS3UPDAT.PUP)", ["*.PUP"])]);
        if (f.Count > 0) PupSource.Text = f[0];
    }

    // ------------------------------------------------------------------------------------------------ setup and rebuild

    /// <summary>Shows progress text and fraction on the UI thread (a negative fraction means indeterminate). Progress that
    /// arrives after its run has ended is dropped: a step that fails at once (e.g. the wrong update package) throws while an
    /// earlier step's "already done" is still queued, and that would otherwise replace the error on screen.</summary>
    void Report(string text, double fraction)
    {
        var run = cts;
        Dispatcher.UIThread.Post(() =>
        {
            if (run == null || run != cts) return;
            Status.Text = text;
            Bar.IsIndeterminate = fraction < 0;
            if (fraction >= 0) Bar.Value = 1000 * Math.Clamp(fraction, 0, 1);
        });
    }
    /// <summary>Appends a line to the setup log on the UI thread.</summary>
    void AddLog(string line) => Dispatcher.UIThread.Post(() => Log.Text = (Log.Text?.Length > 0 ? Log.Text + "\n" : "") + line);

    /// <summary>Runs the setup steps in order (system update, runtime, disc, update, tools, build); cancellable.</summary>
    async void Setup_Click(object? sender, RoutedEventArgs e)
    {
        if (GameRunner.IsRunning) { Status.Text = "Close the game first."; return; }
        var disc = DiscSource.Text?.Trim() ?? ""; var pkg = UpdateSource.Text?.Trim() ?? ""; var pup = PupSource.Text?.Trim() ?? "";
        if (!GameSetup.DiscDone && disc.Length == 0) { Status.Text = "Pick your disc image or game folder first (1)."; return; }
        if (!GameSetup.UpdateDone && pkg.Length == 0) { Status.Text = "Pick your 1.11 update package first (2)."; return; }
        if (!GameSetup.Complete && GameSetup.FreeBytes() < GameSetup.NeedBytes - GameSetup.BytesAlreadyThere())
        { Status.Text = $"Not enough free space on this drive: about {GameSetup.NeedBytes / 1e9:0} GB is needed (Install folder on the Updates page)."; return; }
        Busy(true); Log.Text = "";
        try
        {
            if (pup.Length > 0) { await Task.Run(() => GameSetup.UseSystemUpdate(pup)); AddLog("System update file copied (voice chat)."); }
            if (!GameSetup.RuntimePresent) { await GameSetup.FetchRuntime(Report, cts!.Token); AddLog("PC runtime downloaded."); }
            await GameSetup.InstallDisc(disc, Report, cts!.Token); AddLog("Disc files copied.");
            await GameSetup.InstallUpdate(pkg, Report, cts.Token); AddLog("1.11 update installed.");
            await GameSetup.EnsureTools(Report, cts.Token); AddLog(checkTools ? "Build tools checked." : "Compiler ready.");
            if (!GameSetup.BuildDone) { await GameSetup.Build(Report, AddLog, cts.Token); }
            Report("The game is ready to play.", 1);
        }
        catch (OperationCanceledException) { Status.Text = "Cancelled. Set up continues where it stopped."; }
        catch (ToolchainMissingException ex) { ToolsMissing(ex); }
        catch (Exception ex) { Status.Text = ex.Message; }
        finally { Finish(); }
    }

    /// <summary>Starts a rebuild as the Rebuild button does (MainWindow: the game is older than its source).</summary>
    public void StartRebuild() { if (RebuildButton.IsEnabled) Rebuild_Click(null, new RoutedEventArgs()); }

    /// <summary>Recompiles the game from the already-installed files.</summary>
    async void Rebuild_Click(object? sender, RoutedEventArgs e)
    {
        if (GameRunner.IsRunning) { Status.Text = "Close the game first."; return; }
        Busy(true); Log.Text = "";
        try
        {
            await GameSetup.EnsureTools(Report, cts!.Token);
            try { File.Delete(Paths.GameExe); } catch (IOException) { }
            await GameSetup.Build(Report, AddLog, cts.Token);
        }
        catch (OperationCanceledException) { Status.Text = "Cancelled."; }
        catch (ToolchainMissingException ex) { ToolsMissing(ex); }
        catch (Exception ex) { Status.Text = ex.Message; }
        finally { Finish(); }
    }

    /// <summary>After a run: idle again, the page re-reads the disk, and the other pages are told. What a failed or cancelled run
    /// said stays on screen (the WPF page's Refresh wiped it); a finished game says it is ready.</summary>
    void Finish()
    {
        var said = Status.Text ?? "";
        Busy(false); Refresh();
        if (GameSetup.Complete) Status.Text = "The game is ready to play."; else if (said.Length > 0) Status.Text = said;
        MainWindow.SetupChanged();
    }

    /// <summary>Cancels the running setup or rebuild.</summary>
    void Cancel_Click(object? sender, RoutedEventArgs e) => cts?.Cancel();

    /// <summary>Switches the page between busy (progress bar and Cancel shown) and idle states.</summary>
    /// <summary>A setup or rebuild is under way (the install folder must not change now).</summary>
    public static bool Running { get; private set; }

    void Busy(bool on)
    {
        Running = on;
        if (on) cts = new CancellationTokenSource(); else { cts?.Dispose(); cts = null; }
        SetupButton.IsEnabled = RebuildButton.IsEnabled = !on;
        CheckToolsButton.IsEnabled = !on;
        CancelButton.IsVisible = on;
        Bar.IsVisible = on;
        if (on) { Bar.Value = 0; Bar.IsIndeterminate = true; }
    }
}
