using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Pages;

/// <summary>A UI row displaying a control definition and its current bindings (the WPF ControlsPage.Row).</summary>
public class ControlRow
{
    public ControlDef Def { get; init; } = null!;
    public string Text { get; set; } = "";
    public bool Key { get; init; }   // a keyboard row
}

/// <summary>Settings &gt; Controls tab: maps keyboard, controller and wheel inputs and configures the wheel. The controllers'
/// live state is read ~30 times a second (axis bars, held buttons, and the capture of a binding) through
/// Platform.Current.Joysticks (winmm on Windows, SDL3 on Linux); the devices are released when the page is hidden.</summary>
public partial class ControlsPage : UserControl, IRefresh
{
    static IJoysticks Joy => Platform.Current.Joysticks;

    List<JoystickInfo> devices = new();
    List<Core.Binding> binds = new();
    readonly DispatcherTimer timer = new() { Interval = TimeSpan.FromMilliseconds(33) };
    readonly List<(TextBlock label, ProgressBar bar, Control row)> axisRows = new();
    readonly TextBlock buttonsText = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 0) };
    readonly JoystickState state = new();   // (reused by every read: the page polls at 30 Hz)
    DispatcherTimer? hideTimer;

    // split screen: the player whose controls are shown (1-4)
    int player = 1;
    bool filling;   // (the pickers are being filled: their change events are ours)
    List<(string Id, string Name)> sources = new();

    // listening for a binding
    ControlRow? listening;
    DateTime listenStart;
    readonly Dictionary<int, JoystickState> baseline = new();
    (int dev, int axis, uint rest, uint extreme)? moving;

    /// <summary>Creates the controls page.</summary>
    public ControlsPage()
    {
        InitializeComponent();
        for (int i = 0; i < JoystickState.MaxAxes; i++)   // (a bar per axis a device may have; the ones it lacks are hidden)
        {
            var row = new DockPanel { Margin = new Thickness(0, 2, 0, 2), IsVisible = false };
            var label = new TextBlock { Width = 56, VerticalAlignment = VerticalAlignment.Center };
            label.Bind(TextBlock.ForegroundProperty, label.GetResourceObservable("SubText"));
            DockPanel.SetDock(label, Dock.Left);
            var bar = new ProgressBar { Maximum = 65535, Height = 10, BorderThickness = new Thickness(0), VerticalAlignment = VerticalAlignment.Center };
            bar.Bind(TemplatedControl.BackgroundProperty, bar.GetResourceObservable("Panel"));
            bar.Bind(ProgressBar.ForegroundProperty, bar.GetResourceObservable("Accent"));
            row.Children.Add(label); row.Children.Add(bar);
            Live.Children.Add(row);
            axisRows.Add((label, bar, row));
        }
        buttonsText.Bind(TextBlock.ForegroundProperty, buttonsText.GetResourceObservable("SubText"));
        Live.Children.Add(buttonsText);
        timer.Tick += Tick;
        AttachedToVisualTree += (_, _) => timer.Start();
        DetachedFromVisualTree += (_, _) => { timer.Stop(); StopListening(null); Joy.Release(); };   // (the next Refresh opens the devices again)
        AddHandler(KeyDownEvent, OnKeyDown, RoutingStrategies.Tunnel);
    }

    /// <summary>While listening, keys belong to the page (the key must not also click the focused button or move the focus).</summary>
    void OnKeyDown(object? sender, KeyEventArgs e)
    {
        if (listening == null) return;
        e.Handled = true;
        if (e.Key == Key.Escape) { StopListening("Cancelled."); return; }
        if (listening.Key) BindKey(e);
    }

    /// <summary>Refreshes the controls page: lists available joysticks, loads control bindings, and displays wheel options.</summary>
    public void Refresh()
    {
        var keep = Devices.SelectedItem as JoystickInfo;
        devices = Joy.List().ToList();
        Devices.ItemsSource = devices;
        if (devices.Count > 0 && Devices.SelectedIndex < 0)
            Devices.SelectedIndex = Math.Max(0, devices.FindIndex(d => keep != null && d.Index == keep.Index && d.Key == keep.Key));
        DeviceProblem.Text = Joy.Available ? "" : Joy.Problem ?? "Game controllers can't be read on this system.";
        DeviceProblem.IsVisible = DeviceProblem.Text.Length > 0;
        binds = ControlMap.Load();
        ShowPlayer();
        var o = ControlMap.LoadOptions();
        WheelDeg.Text = o.WheelDegrees.ToString("0"); SteerLock.Text = o.SteerLock.ToString("0");
        Ffb.IsChecked = o.ForceFeedback; Boost.Value = o.SteerBoost; Spring.Value = o.Spring; Damper.Value = o.Damper; WheelSaved.Text = "";
        Ffb_ValueChanged(null, null!);
        var s = MainWindow.Settings;
        filling = true;
        try
        {
            Haptics.IsChecked = s.Haptics; HapticsRumble.IsChecked = s.HapticsRumble; HapticsStrength.Value = s.HapticsStrength;
            HapticsStrengthText.Text = $"{s.HapticsStrength}%"; HapticsOptions.IsEnabled = s.Haptics;
        }
        finally { filling = false; }
    }

    /// <summary>Saves the haptics boxes.</summary>
    void Haptics_Click(object? sender, RoutedEventArgs e)
    {
        var s = MainWindow.Settings;
        s.Haptics = Haptics.IsChecked == true; s.HapticsRumble = HapticsRumble.IsChecked == true;
        HapticsOptions.IsEnabled = s.Haptics;
        s.Save();
    }

    /// <summary>Shows and saves the haptics strength.</summary>
    void HapticsStrength_ValueChanged(object? sender, RangeBaseValueChangedEventArgs e)
    {
        if (filling || HapticsStrengthText == null) return;   // (null while the page is being made)
        HapticsStrengthText.Text = $"{HapticsStrength.Value:0}%";
        MainWindow.Settings.HapticsStrength = (int)HapticsStrength.Value; MainWindow.Settings.Save();
    }

    /// <summary>Fills the player and source pickers for the player shown, then the rows.</summary>
    void ShowPlayer()
    {
        filling = true;
        try
        {
            if (PlayerPick.ItemCount == 0) PlayerPick.ItemsSource = Enumerable.Range(1, ControlMap.Players).Select(p => $"Player {p}").ToList();
            PlayerPick.SelectedIndex = player - 1;
            sources = ControlMap.Sources.Where(s => player > 1 || s.Id != "off").ToList();   // player 1 is always connected
            SourcePick.ItemsSource = sources.Select(s => s.Name).ToList();
            var cur = ControlMap.LoadOptions().PlayerSource[player - 1];
            SourcePick.SelectedIndex = Math.Max(0, sources.FindIndex(s => s.Id == cur));
            SourceSaved.Text = "";
        }
        finally { filling = false; }
        PlayerHint.Text = player == 1
            ? "Player 1 also has the keyboard keys below. With Automatic, Xbox controllers go to the players in order: the first to player 1 (or to player 2 when player 1 has a wheel or another controller bound below), the next to the next player."
            : $"Player {player} plays split screen when their controller is connected. Bind keys or a controller (a PlayStation pad, a wheel) below for player {player} only; two identical controllers are told apart by the order they are listed in.";
        KeysTitle.Text = player == 1 ? "KEYBOARD" : $"KEYBOARD (PLAYER {player})";
        DevicesTitle.Text = player == 1 ? "WHEELS, PEDALS AND OTHER CONTROLLERS" : $"WHEELS, PEDALS AND OTHER CONTROLLERS (PLAYER {player})";
        ShowRows();
    }

    void Player_Changed(object? sender, SelectionChangedEventArgs e)
    {
        if (filling || PlayerPick.SelectedIndex < 0) return;
        StopListening(null);
        player = PlayerPick.SelectedIndex + 1;
        ShowPlayer();
    }

    /// <summary>Saves where the shown player's pad comes from (used the next time the game starts).</summary>
    void Source_Changed(object? sender, SelectionChangedEventArgs e)
    {
        if (filling || SourcePick.SelectedIndex < 0) return;
        var o = ControlMap.LoadOptions();
        o.PlayerSource[player - 1] = sources[SourcePick.SelectedIndex].Id;
        ControlMap.Save(binds, o);
        SourceSaved.Text = "Saved: used the next time the game starts.";
    }

    /// <summary>Populates the UI rows with control definitions and the shown player's bindings.</summary>
    void ShowRows()
    {
        Rows.ItemsSource = ControlMap.Controls.Select(d =>
        {
            var b = binds.Where(x => !x.IsKey && x.Player == player && (x.Control == d.Id || x.Control.StartsWith(d.Id + "-") || x.Control.StartsWith(d.Id + "+"))).ToList();
            return new ControlRow { Def = d, Text = b.Count == 0 ? "not bound" : string.Join("   +   ", b.Select(x => x.Describe(devices))) };
        }).ToList();
        KeyRows.ItemsSource = ControlMap.KeyControlsFor(player).Select(c =>
        {
            var b = binds.Where(x => x.IsKey && x.Player == player && x.Control == c.Id).ToList();
            return new ControlRow { Def = new ControlDef(c.Id, c.Name, false, "Keyboard"), Key = true, Text = b.Count == 0 ? "not bound" : string.Join(" / ", b.Select(x => x.Describe(devices))) };
        }).ToList();
    }

    /// <summary>The key pressed while a keyboard row listens becomes that control's key (and leaves any other control).</summary>
    void BindKey(KeyEventArgs e)
    {
        int vk = KeyMap.ToVirtualKey(e.PhysicalKey);
        if (vk <= 0 || vk > 255) return;
        if (VirtualKeys.Reserved.Contains(vk))   // F8 F9 F11 - = numpad - +
        { StopListening($"{ControlMap.KeyName(vk)} is used by the game window; pick another key."); return; }
        var r = listening!;
        binds.RemoveAll(x => x.IsKey && ((x.Player == player && x.Control == r.Def.Id) || x.Index == vk));   // (a key belongs to one control of one player)
        binds.Add(new Core.Binding { Player = player, Control = r.Def.Id, Device = "keyboard", Kind = "key", Index = vk });
        ControlMap.Save(binds);
        StopListening(null);
        ShowRows();
    }

    /// <summary>Puts the keyboard back to the layout the game starts with.</summary>
    async void ResetKeys_Click(object? sender, RoutedEventArgs e)
    {
        if (!await Dialogs.Confirm(player == 1 ? "Put the keyboard back to its default keys?" : $"Remove player {player}'s keys?", "Controls")) return;
        StopListening(null);
        binds.RemoveAll(x => x.IsKey && x.Player == player);
        if (player == 1)   // the defaults, except keys another player has taken
            binds.AddRange(ControlMap.DefaultKeys().Where(d => !binds.Any(x => x.IsKey && x.Index == d.Index)));
        ControlMap.Save(binds); ShowRows();
    }

    /// <summary>Rescans for available joysticks and reloads the controls page.</summary>
    void Rescan_Click(object? sender, RoutedEventArgs e) => Refresh();

    void Ffb_ValueChanged(object? sender, RoutedEventArgs? e)
    {
        if (SpringText == null || DamperText == null || BoostText == null) return;
        SpringText.Text = $"{Spring.Value:0}%"; DamperText.Text = $"{Damper.Value:0}%"; BoostText.Text = $"{Boost.Value:0}%";
    }

    /// <summary>Applies wheel configuration settings (degrees, steer lock, force feedback, steering boost, spring/damper).</summary>
    void ApplyWheel_Click(object? sender, RoutedEventArgs e)
    {
        if (!double.TryParse(WheelDeg.Text, out var deg) || deg < 0 || deg > 3600 || !double.TryParse(SteerLock.Text, out var lk) || lk < 0 || lk > 3600)
        { WheelSaved.Text = "  Enter degrees as numbers (0 to 3600)."; return; }
        ControlMap.Save(binds, new ControlMap.WheelOptions { WheelDegrees = deg, SteerLock = lk, ForceFeedback = Ffb.IsChecked == true, SteerBoost = Math.Round(Boost.Value), Spring = Math.Round(Spring.Value), Damper = Math.Round(Damper.Value),
                                                             PlayerSource = ControlMap.LoadOptions().PlayerSource });
        WheelSaved.Text = "  Saved: used the next time the game starts.";
    }

    /// <summary>Periodic tick handler: reads joystick state, updates axis bars and button display, and processes listening for bindings.</summary>
    void Tick(object? sender, EventArgs e)
    {
        if (Devices.SelectedItem is JoystickInfo d && Joy.Read(d.Index, state))
        {
            int shown = Math.Min(Math.Max(d.Axes, 2), JoystickState.MaxAxes);
            for (int i = 0; i < JoystickState.MaxAxes; i++)
            {
                var (label, bar, row) = axisRows[i];
                row.IsVisible = i < shown;
                if (i >= shown) continue;
                var text = "Axis " + Joy.AxisName(i);
                if (label.Text != text) label.Text = text;
                bar.Value = state.Axes[i];
            }
            var pressed = Enumerable.Range(0, 32).Where(i => (state.Buttons >> i & 1) != 0).Select(i => (i + 1).ToString()).ToList();
            buttonsText.Text = "Buttons held: " + (pressed.Count == 0 ? "none" : string.Join(", ", pressed)) + (state.Pov != 0xFFFF ? $"   ·   hat {state.Pov / 100}°" : "");
        }
        if (listening != null) Listen();
    }

    /// <summary>The row a Bind / Clear button belongs to (the button's DataContext).</summary>
    static ControlRow? RowOf(object? sender) => (sender as Control)?.DataContext as ControlRow;

    /// <summary>Initiates binding capture for a control: prompts the user to press a button, move an axis, or press a pedal.</summary>
    async void Bind_Click(object? sender, RoutedEventArgs e)
    {
        if (RowOf(sender) is not { } r) return;
        if (r.Key)
        {
            listening = r; moving = null; listenStart = DateTime.Now;
            ListeningText.Text = $"{r.Def.Name}: press the key…   (Esc cancels)";
            Listening.IsVisible = true;
            return;
        }
        devices = Joy.List().ToList();
        if (devices.Count == 0)
        {
            await Dialogs.Message(Joy.Available ? "No game controllers found. Connect the wheel or pedals and click Refresh list." : Joy.Problem ?? "Game controllers can't be read on this system.", "Controls");
            return;
        }
        baseline.Clear();
        foreach (var d in devices) { var b = new JoystickState(); if (Joy.Read(d.Index, b)) baseline[d.Index] = b; }
        listening = r; moving = null; listenStart = DateTime.Now;
        ListeningText.Text = r.Def.Axis && r.Def.Id is "lx" or "rx" ? $"{r.Def.Name}: turn / push it to the RIGHT and back…   (Esc cancels)"
                           : r.Def.Axis && r.Def.Id is "ly" or "ry" ? $"{r.Def.Name}: push it DOWN and back…   (Esc cancels)"
                           : $"{r.Def.Name}: press the button or pedal (all the way) and release…   (Esc cancels)";
        Listening.IsVisible = true;
        Focus();
    }

    /// <summary>Continuously polls joystick devices to detect button presses, POV hat directions, and axis movements for binding capture.</summary>
    void Listen()
    {
        var r = listening!;
        if ((DateTime.Now - listenStart).TotalSeconds > 12) { StopListening(r.Key ? "No key pressed; try again." : "Nothing moved; try again."); return; }
        if (r.Key) return;   // (the key arrives in the key handler)
        foreach (var d in devices)
        {
            if (!baseline.TryGetValue(d.Index, out var b) || !Joy.Read(d.Index, state)) continue;
            var st = state;
            // a button that wasn't held when we started
            uint newly = st.Buttons & ~b.Buttons;
            if (newly != 0 && moving == null)
            {
                int bit = System.Numerics.BitOperations.TrailingZeroCount(newly);
                Add(new Core.Binding { Control = r.Def.Id, Device = ControlMap.DeviceKey(d, devices), Kind = "button", Index = bit });
                return;
            }
            if (st.Pov != 0xFFFF && b.Pov == 0xFFFF && moving == null)
            {
                int dir = (int)Math.Round(st.Pov / 9000.0) % 4;
                Add(new Core.Binding { Control = r.Def.Id, Device = ControlMap.DeviceKey(d, devices), Kind = "pov", Index = dir });
                return;
            }
            // an axis: follow it while it moves, bind when it comes back (or after 6 s)
            for (int i = 0; i < Math.Max(d.Axes, 2) && i < JoystickState.MaxAxes; i++)
            {
                uint rest = b.Axes[i], now = st.Axes[i];
                if (moving is { } m && m.dev == d.Index && m.axis == i)
                {
                    uint ext = Math.Abs((long)now - m.rest) > Math.Abs((long)m.extreme - m.rest) ? now : m.extreme;
                    moving = (d.Index, i, m.rest, ext);
                    if (Math.Abs((long)now - m.rest) < 6000 || (DateTime.Now - listenStart).TotalSeconds > 6) { FinishAxis(d, i, m.rest, ext); return; }
                }
                else if (moving == null && Math.Abs((long)now - rest) > 9000) moving = (d.Index, i, rest, now);   // (some pads' sticks cover only part of the axis's range)
            }
        }
    }

    /// <summary>Finalizes an axis binding with appropriate low/high values, deadzone, and inversion based on the detected movement direction.</summary>
    void FinishAxis(JoystickInfo d, int axis, uint rest, uint extreme)
    {
        var r = listening!;
        bool full = r.Def.Axis && r.Def.Id is "lx" or "ly" or "rx" or "ry";
        var b = new Core.Binding { Control = r.Def.Id, Device = ControlMap.DeviceKey(d, devices), Kind = "axis", Index = axis };
        long reach = Math.Abs((long)extreme - rest);
        if (full && reach < 26000)
        {   // a stick that only covers part of the range (or rests off-centre): its range is what it reached, both ways
            // around where it rests, so the game still sees full deflection and the centre where the stick rests
            b.Low = Math.Max(0, rest - reach); b.High = Math.Min(65535, rest + reach); b.Invert = extreme < rest; b.Deadzone = 0.06;
        }
        else if (full) { b.Low = 0; b.High = 65535; b.Invert = extreme < rest; b.Deadzone = 0.04; }   // moved right/down: should rise
        else { b.Low = rest; b.High = extreme; b.Deadzone = 0.05; }                            // pedal: rest -> fully pressed
        Add(b);
    }

    /// <summary>Adds a binding to the list, saves it, and refreshes the UI rows.</summary>
    void Add(Core.Binding b)
    {
        b.Player = player;
        binds.RemoveAll(x => !x.IsKey && x.Player == player && x.Control == b.Control);
        binds.Add(b);
        ControlMap.Save(binds);
        StopListening(null);
        ShowRows();
    }

    /// <summary>Stops the current binding capture and optionally displays a status message.</summary>
    void StopListening(string? message)
    {
        listening = null; moving = null;
        hideTimer?.Stop();
        if (message == null) { Listening.IsVisible = false; return; }
        ListeningText.Text = message;
        var t = hideTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2) };
        t.Tick += (_, _) => { t.Stop(); if (listening == null) Listening.IsVisible = false; };
        t.Start();
    }

    /// <summary>Clears all bindings for the selected control definition.</summary>
    void Clear_Click(object? sender, RoutedEventArgs e)
    {
        if (RowOf(sender) is not { } r) return;
        if (r.Key) binds.RemoveAll(x => x.IsKey && x.Player == player && x.Control == r.Def.Id);
        else binds.RemoveAll(x => !x.IsKey && x.Player == player && (x.Control == r.Def.Id || x.Control.StartsWith(r.Def.Id + "-") || x.Control.StartsWith(r.Def.Id + "+")));
        ControlMap.Save(binds); ShowRows();
    }

    /// <summary>Clears all the shown player's controller bindings after user confirmation.</summary>
    async void ClearAll_Click(object? sender, RoutedEventArgs e)
    {
        var who = player == 1 ? "" : $" of player {player}";
        if (!binds.Any(x => !x.IsKey && x.Player == player) || !await Dialogs.Confirm($"Remove all wheel, pedal and controller bindings{who}? (The keyboard keeps its keys.)", "Controls")) return;
        binds.RemoveAll(x => !x.IsKey && x.Player == player); ControlMap.Save(binds); ShowRows();
    }
}
