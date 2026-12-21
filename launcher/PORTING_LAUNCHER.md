# Porting the launcher to Avalonia (Windows and Linux)

> **History.** The port is finished: the Avalonia launcher replaced the WPF one on Windows and Linux, and
> `launcher/MNRLauncher` (WPF) has been deleted. This is the design document it was done from, kept because code comments
> refer to its sections; "today" and "unchanged" below mean the time of the port. To build the launcher, see
> [BUILDING.md](../BUILDING.md).

Step 5.1 of the Linux port: the design, the contracts, and the split of the remaining work.

**Decided with the user:** one launcher for both systems, written with **Avalonia (Fluent theme)**, replacing the
WPF launcher (`launcher/MNRLauncher`, `net8.0-windows`, WPF-UI 4.2.1). On Windows it builds and runs
`re/recomp/out_v111/mnr.exe` with the downloaded llvm-mingw and Python, as today. On Linux it builds
`re/recomp/out_v111_linux/mnr` with `python3 -I build.py --target linux` using Zig's clang and the SDL3 / shaderc / Vulkan
build kit that Set up downloads (tools/linux-kit) and the system's python3, and runs that.

**What exists after 5.1** (all compile with the .NET 10 SDK on Linux, `dotnet build`):

| Project | What | State |
|---|---|---|
| `launcher/MNRLauncher` | the WPF launcher | unchanged; frozen until the cut-over (below) |
| `launcher/MNRSetupCli` | command-line setup for Linux (disc, update, EBOOT) | unchanged |
| `launcher/MNRLauncher.Core` | **new** class library, `net10.0`, no UI framework, no packages | the platform layer done: `IPlatform` + Windows/Linux implementations, `IniFile`, `ISecretStore`, `IToolchain`, `IJoysticks`/`IMicrophones`, `VirtualKeys`, `Themes` (data), `Edition` |
| `launcher/MNRLauncher.Core.Tests` | **new** console test runner (no packages) | 207 checks on the platform layer on Fedora 45, incl. a differential test of `IniFile` against the game's own `pcsettings.c`; 5.2c adds the Core port's (`CoreTests.cs`) |
| `launcher/MNRLauncher.Avalonia` | **new** app, `net10.0`, Avalonia 12.1.6 + Fluent | skeleton: App, theme applier, main window with the sidebar and placeholder pages, `IDialogs` contract, `KeyMap`. Assembly name `MNRLauncher`. Builds; starts on Linux (KDE Wayland). |

Run the tests: `dotnet run --project launcher/MNRLauncher.Core.Tests` (add `-- devices` to list this PC's controllers
and microphones through the same back-ends the game uses).

---

## 1. Inventory: everything Windows-only in the WPF launcher

Line numbers are those of `launcher/MNRLauncher` at the base of this branch.

### 1.1 Core (`launcher/MNRLauncher/Core`)

| Where | What | Replacement |
|---|---|---|
| `PcSettings.cs:16-17, 22, 27` | `GetPrivateProfileString` / `WritePrivateProfileString` (kernel32 P/Invoke) on `pc_settings.ini` | `IniFile` (done): same parser and same write rules as the game's portable reader `re/recomp/pcsettings.c`; encoding from `IPlatform.IniEncoding` (ANSI code page on Windows, because the game uses the `...A` functions; UTF-8 on Linux) |
| `PcSettings.cs:33-34, 44-56` | `waveInGetNumDevs` / `waveInGetDevCapsA` (winmm) microphone names | `IPlatform.Microphones` (done): `WinmmDevices` on Windows; `Sdl3Devices` on Linux = `SDL_GetAudioRecordingDevices` + `SDL_GetAudioDeviceName`, the names `voice_sdl.c` matches `[voice] mic` against |
| `PcSettings.cs:75` | `%UserProfile%\Downloads\PS3UPDAT.PUP` | fine on Linux (`~/Downloads`); `Path.Combine` already used. Could use `xdg-user-dir DOWNLOAD` for localized folder names (minor) |
| `Joystick.cs:28-29` | `joyGetPosEx` / `joyGetDevCapsW` (winmm) | `IPlatform.Joysticks` (done): `WinmmDevices` (ported as is) / `Sdl3Devices` (SDL3 joysticks, as `input_sdl.c`) |
| `Joystick.cs:68` | `Registry.CurrentUser/LocalMachine` OEM joystick names | inside `WinmmDevices` (Windows only); SDL already reports real names |
| `Joystick.cs:73` (`AxisNames` X Y Z R U V) | winmm's six axes | `IJoysticks.AxisName(i)`; Linux axes are SDL axis numbers (`input_sdl.c` uses the index directly), any count |
| `ControlMap.cs:113` | `System.Windows.Input.KeyInterop.KeyFromVirtualKey` for key names | `VirtualKeys.Name(vk)` (done, full table) |
| `ControlMap.cs:14, 198` | keys stored as Windows VK codes | **kept**: `controls.cfg` speaks VK codes on both systems (`input_sdl.c` `vk_scancodes` maps VK to SDL scancodes at US-layout positions). The app converts a key press with `KeyMap.ToVirtualKey(PhysicalKey)` (done) |
| `ControlMap.cs:23-35` `Binding.Describe(IEnumerable<Joystick.Device>)` | WPF launcher's device type | takes `IEnumerable<JoystickInfo>` and an axis-name function |
| `Settings.cs:143, 152` | `ProtectedData.Protect/Unprotect` (DPAPI) for the RPCN password | `Platform.Current.Secrets` (done); `Settings.Protect/Unprotect` keep their names and delegate, so `Accounts.cs` is unchanged |
| `Updater.cs:76, 79` | DPAPI for the GitHub token | same |
| `Updater.cs:93` | `%APPDATA%\MNRLauncher` | `IPlatform.UserConfigDir(Edition.ConfigDirName)` (`~/.config/MNRLauncher Public` on Linux) |
| `Updater.cs:228, 308-321` | self-update swaps `Environment.ProcessPath` with `.new`/`.old` | works on Linux too (rename of a running file is fine); add `MakeExecutable` on the new file; asset chosen per RID (section 3.8) |
| `Updater.cs:276-278` | `DriveInfo(Path.GetPathRoot(...))` free space | `IPlatform.FreeBytes(path)` (done; Linux: the mount point holding the path, not "/") |
| `Updater.cs:330-331` | `Restart()`: `UseShellExecute=true` + `System.Windows.Application.Current.Shutdown()` | Core starts the new process (`UseShellExecute=false`); the app shuts itself down (`IClassicDesktopStyleApplicationLifetime.Shutdown()`) |
| `Updater.cs` packs | manifest packs include `re/recomp/out_v111/mnr.exe` | packs get an optional `platforms` list; Linux skips Windows-only packs (section 3.8) |
| `GameSetup.cs:30-39, 160-183` | downloads llvm-mingw + Python embeddable into `tools\`; `clang.exe`, `python.exe` | `IPlatform.Toolchain` (done): `WindowsToolchain` (moved as is) / `LinuxToolchain` (checks, no download) |
| `GameSetup.cs:186-191` | `PythonExe` + `build.py` args | `IToolchain.BuildProcess(toolsDir, recompDir, args)` (done; Linux adds `--target linux`) |
| `GameSetup.cs:248` | `FreeBytes` via `GetPathRoot` | `IPlatform.FreeBytes` |
| `GameSetup.cs:44-46` | `BuildDone => File.Exists(Paths.GameExe)` | unchanged, `Paths.GameExe` becomes per platform |
| `Paths.cs:69` | `out_v111\mnr.exe` | `Path.Combine(ReDir, "recomp", Platform.Current.GameExeRelative)` |
| `Paths.cs:36` | default root `%UserProfile%\Games\MNR` | same expression gives `~/Games/MNR`: keep |
| `Paths.cs:41` | `root.txt` under `Updater.AppDataDir` | `UserConfigDir` |
| `GameRunner.cs:66-75` | `ExitMeaning`: NTSTATUS codes, 3 = Direct3D 11 | `IPlatform.ExplainExitCode` (done; Linux: 128+signal, 127 = a shared library missing) |
| `GameRunner.cs:192-203` | `CreateNoWindow=false` gives the game a **console window** ("Show the log window") | `IPlatform.HasGameConsoleWindow`: false on Linux, so the log always goes to `logs/last_run.txt` and the setting is hidden (a live log viewer in the app is optional) |
| `GameRunner.cs:195` | `FileName = Paths.GameExe` | also `MakeExecutable` check (a copied/extracted build may have lost +x) |
| `GameRunner.cs:44-53` | `CpuProblem()` AVX2 checks, only when `march.txt` says haswell | builds are `x86-64-v2` now; keep; add "not x86-64" (`RuntimeInformation.OSArchitecture`) for ARM Linux |
| `GameRunner.cs:135` | `MNR_NO_XINPUT` when "Use controller" is off | same variable on Linux (`input_sdl.c:264`, `host.c:3697`); only the setting's text mentions XInput |
| `BugReport.cs:77-78` | `explorer.exe /select,` and `System.Windows.MessageBox` in Core | `MakeAndShow` moves to the app: `Platform.Current.RevealFile(BugReport.Make())` + `IDialogs.Message` |
| `CreationInstaller.cs:166-176, 189` | WPF imaging (`BitmapImage`, `TransformedBitmap`, `PngBitmapEncoder`, `BitmapDecoder`) to write the 128x128 `_SMALL.PNG` | SkiaSharp (already shipped by Avalonia: `SkiaSharp` 3.119.x, the version `Avalonia.Skia` 12.1.6 requires) — `SKBitmap.Decode`, `Resize(..., SKSamplingOptions(SKCubicResampler.Mitchell))`, `Encode(PNG)`; width check by reading the PNG header |
| `CreationStore.cs:23-37` | `ImageSource ThumbnailImage` (WPF type in a Core model) | Core keeps `Thumbnail` (path) only; the app converts with a `PathToBitmapConverter` that reads the file into memory (the game must be able to rewrite it) |
| `CreationStore.cs:113-114` | path classification by `\DOWNLOAD\` after `Replace('/', '\\')` | fine (normalizes first) |
| `Themes.cs:3-5, 51-66` | WPF resources, `Wpf.Ui.Appearance.ApplicationThemeManager/ApplicationAccentColorManager` | split: data in Core `Themes` (done), `ThemeApplier.Apply` in the app (done) |
| `Accounts.cs:173` | `%APPDATA%\rpcs3\config\rpcn.yml` | `SpecialFolder.ApplicationData` is `~/.config` on Linux, which is where RPCS3 keeps it: works as is |
| `Accounts.cs:161` | `Environment.UserName` | fine |
| several (display strings) | `logs\last_run.txt`, `re\recomp\input.c`, `launcher\data\...` in messages and comments | cosmetic; use `Path.Combine` or "/" in user-visible text in the ported copies |
| `CreationSync.cs`, `CreationDownload.cs`, `ModManager.cs`, `CreationStore.cs`, `SaveBackup.cs` (45 places) | `GetFiles(..., "*.CMD")`, `OrdinalIgnoreCase` path comparisons | **case sensitivity audit** (5.2c): Linux file names are case-sensitive and .NET's search patterns match case-sensitively there. PS3 names are upper case; mods and imports may not be. Use `new EnumerationOptions { MatchCasing = MatchCasing.CaseInsensitive, RecurseSubdirectories = ... }` where a pattern names a PS3 file, and `Platform.Current.PathComparison` for "is this inside that folder" checks |
| `CreationInstaller` index (`creations_index.json`) | stores absolute `Stem` paths | fine per machine; a folder moved between systems re-indexes (note) |

### 1.2 App, pages and code-behind (`launcher/MNRLauncher/*.xaml*`, `Pages/`)

| Where | What | Replacement |
|---|---|---|
| `MainWindow.xaml:1-17` | `ui:FluentWindow`, `ui:TitleBar`, `ui:ImageIcon` (WPF-UI custom title bar) | Avalonia `Window` with the system title bar (Wayland/X11 decorations; Windows' own). `Icon="avares://MNRLauncher/Assets/app.ico"` |
| `MainWindow.xaml:29-37`, `App.xaml:76-106` | nav `RadioButton`s with `Tag="{x:Static ui:SymbolRegular.Play24}"` drawn by `ui:SymbolIcon` in a ControlTemplate with Triggers | `RadioButton` + `ControlTheme`/style with `:checked`/`:pointerover` selectors; icons as `PathIcon` geometries (7 icons from Fluent UI System Icons, MIT: Play, VehicleCar, PuzzlePiece, People, Settings, ArrowDownload, Wrench) in `Styles/Icons.axaml` |
| `App.xaml:8-12` | `ui:ThemesDictionary`, `ui:ControlsDictionary` | `<FluentTheme/>` (done) |
| `App.xaml:14-30` | colour brushes and `pack://application:,,,/Fonts/#...` | `App.axaml` resources (done), `avares://MNRLauncher/Assets/Fonts#ModNation Title` (done; files linked from the WPF project) |
| `App.xaml:31-131` | styles `H1 H2 Sub Card Primary Nav`, implicit `Button CheckBox RadioButton ListBox ListBoxItem` `BasedOn=Default...Style`, 6 `Trigger`s | `Styles/Launcher.axaml`: classes (`TextBlock.h1`, `Border.card`, `Button.primary`...) — pages change `Style="{StaticResource Primary}"` to `Classes="primary"` |
| `SettingsTabs.cs:12, 59-61` | `Wpf.Ui.Controls.ToggleSwitch` | Avalonia `ToggleSwitch` (built in; set `OnContent`/`OffContent` to empty) |
| `SetupPage.xaml` / one `ui:TextBox` | WPF-UI TextBox with placeholder | `TextBox` with `PlaceholderText` (Avalonia 12; `Watermark` in 11) |
| `MainWindow.xaml.cs:10, 118-153` | `FluentWindow` base; `--shot` with `RenderTargetBitmap`, `Dispatcher.Invoke(..., ApplicationIdle)` | `Window`; Avalonia `RenderTargetBitmap(PixelSize)` + `Render(control)` + `Save(png)`, `Dispatcher.UIThread.RunJobs()` to pump |
| `App.xaml.cs:16-161` | test modes in `OnStartup` (`--play`, `--install-pkg`, `--list-pkg`, `--mod-pkg`, `--install-creation`, `--prepare`, `--public-setup`, `--iso-extract`, `--pkg-install`, `--unself`, `--rpcn-friends`, `--selftest`, `--shot`) | `Program.Main` runs all but `--shot` before Avalonia starts (`TestModes.cs`), same arguments and output files |
| Pages: 35 `MessageBox.Show` (Accounts 3, Controls 3, Creations 5, Mods 6, Play 6, Saves 8, SettingsTabs 1, Update 2, + BugReport) | modal, synchronous | `IDialogs.Message/Confirm` (contract done), **async**: handlers become `async void` and `if (!await Dialogs.Confirm(...)) return;` |
| `AccountsPage:133`, `ModsPage:61,83`, `CreationsPage:28,42`, `SetupPage:36,42,48,54`, `UpdatePage:71,154`, `SettingsTabs:176` | `Microsoft.Win32.OpenFileDialog/SaveFileDialog/OpenFolderDialog` | `IDialogs.OpenFiles/SaveFile/OpenFolder` → `StorageProvider` (on Linux: the XDG desktop portal's native picker) |
| `Pages/Prompt.cs` | a WPF `Window.ShowDialog()` text prompt | `IDialogs.Ask` |
| `ModsPage:96,100,102`, `PlayPage:153,155`, `SavesPage:54,101`, `CreationsPage:61,72`, `SettingsTabs:270`, `BugReport:77` | `Process.Start("explorer.exe", dir)` / `/select,` | `Platform.Current.OpenFolder` / `RevealFile` (done) |
| `ControlsPage:23, 232`, `PlayPage:14` | `DispatcherTimer` | `Avalonia.Threading.DispatcherTimer` (same API) |
| `BrowsePage:144`, `PlayPage:124,145`, `SetupPage:59,66`, `UpdatePage:90,120,135,136`, `App.xaml.cs:54` | `Dispatcher.Invoke/BeginInvoke` | `Dispatcher.UIThread.Invoke/Post` |
| `ControlsPage:48-56, 89-104` | `PreviewKeyDown`, `e.Key/SystemKey/ImeProcessedKey`, `KeyInterop.VirtualKeyFromKey` | `AddHandler(KeyDownEvent, ..., RoutingStrategies.Tunnel)`; `KeyMap.ToVirtualKey(e.PhysicalKey)` (done); reserved keys `VirtualKeys.Reserved` (done) |
| `ControlsPage:20-47, 150-200` | `Joystick.List/Read/Axis`, `JOYINFOEX` fields, 6 axis bars | `Platform.Current.Joysticks` + `JoystickState` (Axes[], Buttons, Pov); axis bars built from `JoystickInfo.Axes` (Linux wheels may have more than 6); call `Joysticks.Release()` when the page unloads |
| `BrowsePage:18, 83-95` | `ImageSource`/`BitmapImage` from a URL | download with `HttpClient`, `new Bitmap(stream)` / `Bitmap.DecodeToWidth` |
| `CreationsPage.xaml:23`, `ModsPage.xaml:27` | `Image Source="{Binding path}"` (WPF converts a string path) | converter path → `Bitmap` read into memory |
| XAML generally | `Visibility="Collapsed"`, `ToolTip=`, `RenderOptions.BitmapScalingMode`, `MouseLeftButtonUp`, `PasswordBox` (Accounts, 2) | `IsVisible`, `ToolTip.Tip`, `RenderOptions.BitmapInterpolationMode`, `PointerReleased`, `TextBox PasswordChar="●"` (`.Password` → `.Text`) |
| `SettingsTabs.cs:267` | "Show the log window while playing" | shown only when `HasGameConsoleWindow` |
| `SettingsTabs.cs:110` | "Use controller" (XInput wording) | wording per OS |

### 1.3 Build and publishing

| Where | What | Replacement |
|---|---|---|
| `MNRLauncher.csproj` | `net8.0-windows`, `UseWPF`, `WPF-UI 4.2.1` | `MNRLauncher.Avalonia.csproj` (done): `net10.0`, Avalonia 12.1.6; `MNRLauncher.Core.csproj` (done) |
| `publish_release.py:39, 230-250` | `dotnet publish -r win-x64` of `launcher/MNRLauncher`, one `launcher` manifest entry | publish `launcher/MNRLauncher.Avalonia` for `win-x64` and `linux-x64`; manifest `launchers` map (3.8) |
| `publish_public.py:25, 51-56, 194-195` | same for the public edition, `MNRLauncher.exe` asset, README text "C#, WPF" | both RIDs; assets `MNRLauncher.exe` and `MNRLauncher-linux-x64` (or a `.tar.gz` with a `.desktop` file, see open questions) |
| `public_files.py:24-34` | `source_files()` walks only `launcher/MNRLauncher` | add `launcher/MNRLauncher.Core`, `launcher/MNRLauncher.Avalonia` (and `MNRSetupCli`, `MNRLauncher.Core.Tests` if they are public) |
| `launcher/MNRLauncher/C_/Users/Quack/...` | **committed by mistake**: creation downloads written to a literal `C_\Users\...` folder (a Windows path used as a relative path) | delete from the repository (ask the user; not done here) |

---

## 2. Project layout

```
launcher/
  MNRLauncher.Core/              class library, net10.0, no UI framework
    Platform/IPlatform.cs          IPlatform + Platform.Current
    Platform/ISecretStore.cs       ISecretStore
    Platform/IToolchain.cs         IToolchain, ToolchainReport, ToolRequirement, ToolchainMissingException
    Platform/IInputDevices.cs      IJoysticks, IMicrophones, JoystickInfo, JoystickState
    Platform/Windows/              WindowsPlatform, DpapiSecretStore, WinmmDevices, WindowsToolchain
    Platform/Linux/                LinuxPlatform, FileKeySecretStore, Sdl3Devices, LinuxToolchain
    IniFile.cs  VirtualKeys.cs  Themes.cs  Edition.cs
    Core/  (5.2c) the Core files of the WPF launcher, ported here (PathCase, Paths, Settings, GameRunner...); the unchanged
           ones are linked from ../MNRLauncher/Core in the csproj (section 4)
  MNRLauncher.Core.Tests/        console test runner (no packages)
  MNRLauncher.Avalonia/          the app (AssemblyName MNRLauncher), net10.0, Avalonia 12.1.6
    Program.cs  App.axaml(.cs)  MainWindow.axaml(.cs)
    Services/  ThemeApplier.cs, IDialogs.cs, KeyMap.cs   (5.3a adds Dialogs.cs, Converters.cs, TestModes.cs)
    Styles/    (5.3a) Launcher.axaml, Icons.axaml
    Pages/     (5.3b) one .axaml + .axaml.cs per WPF page
  MNRLauncher/                   WPF launcher: frozen, removed at the cut-over
  MNRSetupCli/                   unchanged (it may later reference MNRLauncher.Core instead of linking files)
```

Why a separate Core library: it compiles and tests without any UI (the test runner, the CLI, CI on Linux), it
keeps WPF/Avalonia types out of the logic (the WPF Core had `BitmapSource`, `MessageBox` and `Application.Current`
in it), and the platform split is enforced by the compiler (`[SupportedOSPlatform]` on the Windows classes).

Packages (checked on nuget.org, 2026-11-30): `Avalonia`, `Avalonia.Desktop`, `Avalonia.Themes.Fluent` **12.1.6**
(2026-11-09; 12.2.0 is a week old). Core adds `SkiaSharp` **3.119.4** in 5.2c (the version `Avalonia.Skia` 12.1.6
requires; no second copy). No FluentAvaloniaUI (3.1.0 exists for Avalonia 12): the only WPF-UI pieces in use are the
window chrome, seven icons and the toggle switch, which Avalonia covers itself. No MVVM toolkit: the WPF pages are
code-behind; the port keeps them that way (compiled bindings for the item templates, `x:DataType` set).

Framework: plain `net10.0` for every project. DPAPI is called through `crypt32` directly (no
`System.Security.Cryptography.ProtectedData` package, no `-windows` TFM), the registry through
`Microsoft.Win32.Registry` (part of the shared framework), behind `[SupportedOSPlatform("windows")]`.

Publishing: `dotnet publish launcher/MNRLauncher.Avalonia -c Release -r win-x64|linux-x64 -p:Edition=Public` gives one
self-contained file (`PublishSingleFile`, `IncludeNativeLibrariesForSelfExtract`, set in the project for any RID).

---

## 3. Target architecture

### 3.1 IPlatform (`MNRLauncher.Core/Platform/IPlatform.cs`, done)

`Platform.Current` is `WindowsPlatform` on Windows, `LinuxPlatform` elsewhere (`Platform.Use(fake)` for tests).

| Member | Windows | Linux |
|---|---|---|
| `Os`, `Rid` | Windows, `win-x64` | Linux, `linux-x64` |
| `BuildTarget` | `windows` | `linux` |
| `GameExeRelative` (under `re/recomp`) | `out_v111/mnr.exe` | `out_v111_linux/mnr` |
| `LauncherFileName` | `MNRLauncher.exe` | `MNRLauncher` |
| `Toolchain` | `WindowsToolchain`: downloads llvm-mingw + Python into `<root>/tools` | `LinuxToolchain`: checks, install hints |
| `HasGameConsoleWindow` | true | false (log always to `logs/last_run.txt`) |
| `ExplainExitCode(code)` | NTSTATUS + 3 (Direct3D 11) | 127 (library missing), 128+4/6/7/8/9/11 |
| `MakeExecutable(path)` | no-op | chmod 755 |
| `OpenFolder`, `OpenUrl` | `explorer.exe`, shell execute | `xdg-open` |
| `RevealFile` | `explorer /select,` | D-Bus `org.freedesktop.FileManager1.ShowItems` via `dbus-send`, else `xdg-open` the folder |
| `UserConfigDir(name)` | `%APPDATA%\name` | `$XDG_CONFIG_HOME/name` (`~/.config/name`) |
| `FreeBytes(path)` | drive root | the mount point holding the path |
| `IniEncoding` | ANSI code page | UTF-8 (no BOM) |
| `PathComparison` | OrdinalIgnoreCase | Ordinal |
| `Secrets` | `DpapiSecretStore` | `FileKeySecretStore` |
| `Joysticks`, `Microphones` | `WinmmDevices` | `Sdl3Devices` |

Not in IPlatform on purpose: dialogs, dispatching to the UI thread, images (app concerns, `IDialogs` etc.), and the
install root (`Paths`, which uses `IPlatform` but stays the one place for folder layout).

### 3.2 Controllers and microphones: P/Invoke SDL3 from the launcher (recommended, done)

The game on Linux reads input and the microphone through SDL3. The launcher must list the **same** devices with the
**same** names, order, axis numbering and value scaling, and the Controls page must **read live state at 30 Hz** while
the player presses "the button for Cross".

* **Chosen: the launcher loads `libSDL3.so.0` itself** (`Sdl3Devices`: ~20 functions bound with
  `NativeLibrary.GetExport` function pointers; no binding package, no SDL shipped). It calls exactly what
  `input_sdl.c` and `voice_sdl.c` call: `SDL_InitSubSystem(SDL_INIT_GAMEPAD)` with
  `SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1`, `SDL_GetJoysticks` (the index is the game's `#n`),
  `SDL_GetJoystickVendorForID/ProductForID` (the `VID:PID` key), `SDL_GetJoystickAxis + 32768`, buttons as a bit mask,
  the first hat as winmm's POV (`hat_pov`); `SDL_GetAudioRecordingDevices` + `SDL_GetAudioDeviceName` (audio
  subsystem only while listing). SDL3 is a hard dependency of the game, so it's there whenever the game can run; when
  it isn't, `IJoysticks.Available` is false and the page shows `Problem` (pointing at Setup's install hint).
  Verified here: microphones list as the game names them ("Starship/Matisse HD Audio Controller Analog Stereo");
  no controller was connected on this PC, so joystick reading is untested on hardware (open question 6).
* **Rejected: asking the game (`mnr --list-devices`).** It needs a change in `re/` (out of scope here) and a built
  game (the Controls page should work before the ten-minute build), and binding needs continuous state, which a
  one-shot listing can't give; a streaming "device monitor" mode would be a second program inside the game for the
  launcher's sake. It would also start a 4.5 GB-reserving process for a device list.
* Windows keeps winmm and waveIn (`WinmmDevices`, ported unchanged), because that's what the Windows game reads.

Consequence: wheel **axis indices** in `controls.cfg` are back-end specific (winmm X Y Z R U V vs. SDL axis
numbers); a `controls.cfg` made on Windows needs its wheel axes rebound on Linux. Keys and VID:PID keys carry over.

### 3.3 Secrets (`ISecretStore`, done)

* Windows: DPAPI CurrentUser, base64 — byte-compatible with the WPF launcher, so existing `settings.json` and
  `github.json` keep their passwords and tokens.
* Linux: AES-256-GCM, random 32-byte key in `<UserConfigDir>/secret.key` created with mode 0600; stored as
  `lx1:` + base64(nonce | tag | ciphertext). Protects the password when the MNR folder, a backup or a bug report is
  shared; like DPAPI it doesn't protect against other programs of the same user. **libsecret was considered** and
  left out for now: it needs a running Secret Service (GNOME Keyring / KWallet), which minimal desktops and SteamOS'
  game mode may not have, and it adds a native dependency; it can be added later behind `ISecretStore` with this
  store as the fallback.
* A value from the other system opens as "" (the player signs in again); nothing throws.

### 3.4 Toolchain (`IToolchain`, done)

* Windows: `WindowsToolchain` = the WPF `GameSetup.EnsureTools` code (same URLs and checksums), `CanProvision` true.
* Linux: `LinuxToolchain`, `CanProvision` false (Setup shows the checklist). Without `$CC`, `Provision` downloads the
  build kit into `tools/linux-kit` (`LinuxBuildKit`): Zig (ziglang.org, pinned version and SHA-256) and
  `mnr-linux-kit-N.tar.xz` (this repository's `linux-kit-N` release; SDL3, shaderc and Vulkan loader built on Ubuntu
  22.04 by `launcher/linux/build_kit.sh`; pinned SHA-256). `mnr-cc` runs `zig cc -target x86_64-linux-gnu.2.35` with
  the kit's headers and libraries and `-Wl,-rpath,$ORIGIN`; `bin/ld.lld` is Zig's lld; build.py copies the kit's SDL3
  and shaderc next to the game (`MNR_RUNTIME_LIBS`). The same on every distribution, SteamOS included (this replaced
  the SteamOS-only sysroot download, which failed on some Steam Decks). `Check` reports the kit, python3 and, for
  playing, `libvulkan.so.1` and a Vulkan ICD manifest (ignoring llvmpipe), with the distribution's install command
  for those. With `$CC` set, the system's tools are checked instead: clang, ld.lld and a test compile+link per library.
* `BuildProcess(toolsDir, recompDir, args)`: Windows `tools/python/python.exe -I build.py ...`; Linux
  `python3 -I build.py --target linux ...`. GameSetup keeps choosing `--game v111 --regen --lto --pgo-use ../mnr_race.profdata`.

### 3.5 INI files (`IniFile`, done)

Managed replacement for the profile API with the game's own semantics (`pcsettings.c`): trimmed lines, `;` comments,
`[section]`, `key=value` with one pair of quotes stripped, ASCII case-insensitive names, first match wins (also across a
repeated section); writes touch only the key's line (line ending kept), add new keys after the section's last key, new
sections at the end; temp file + rename. Additions: null value deletes the key, `RemoveSection`. New lines follow the
file's own line ending. `GetInt` reads like the game (`strtol`). The test runner compiles the game's `pcsettings.c`
with a small driver and checks `Get`, `GetInt` and `Set` against it byte for byte (48 combinations).
Only `pc_settings.ini` uses the profile API today; `controls.cfg` has its own `|` format (ControlMap, unchanged).

### 3.6 Keyboard

`controls.cfg` keeps Windows VK codes on both systems. The app turns a key press into a VK code from the key's
**physical position** (`KeyMap.ToVirtualKey(e.PhysicalKey)`), which is what `input_sdl.c` maps back (US-layout
positions). `VirtualKeys.Name` names them; `VirtualKeys.Reserved` lists the game window's own keys.

### 3.7 Running the game on Linux (GameRunner, 5.2c)

* `Paths.GameExe` per platform; `MakeExecutable` before starting if needed; arguments and working directory unchanged
  (`"<EBOOT.elf>" --boot`, working dir `re/`). Use `ArgumentList` (no quoting by hand).
* Log: always redirected to `logs/last_run.txt` on Linux (`HasGameConsoleWindow` false).
* `ExitMeaning(code)` = `Platform.Current.ExplainExitCode(code) ?? $"The game stopped with exit code {code}"` (hex on
  Windows). On early exit with 127, the message points at Setup's check.
* `GameSetup.Problem`/`Paths.Installed` unchanged apart from the exe path. Environment variables unchanged
  (`MNR_NO_XINPUT` also disables SDL gamepads).

### 3.8 Updater per platform (5.2d)

* Manifest (written by `publish_release.py` / `publish_public.py`), backwards compatible:
  ```json
  "launcher":  { "release": "...", "asset": "MNRLauncher.exe", "size": 0, "sha256": "..." },          // win-x64, as today
  "launchers": { "win-x64":   { "release": "...", "asset": "MNRLauncher.exe", ... },
                 "linux-x64": { "release": "...", "asset": "MNRLauncher-linux-x64", ... } },
  "packs": [ { "name": "game", "platforms": ["win-x64"], ... }, ... ]                                     // no "platforms": every platform
  ```
  The launcher reads `launchers[Platform.Current.Rid]`, falling back to `launcher` on win-x64 only. `Compare` skips
  packs whose `platforms` doesn't contain the RID.
* Self-update on Linux: download to `<exe>.new`, check the SHA-256, `MakeExecutable`, rename the running file to
  `.old` and the new one into place (allowed on Linux), restart with `Process.Start(Environment.ProcessPath)`.
  `Updater.Restart()` loses its WPF call; the app shuts down. The `.old` clean-up at start stays.
* As built (5.2d): the Linux asset is `MNRLauncher-linux-x64.tar.gz` (folder `MNRLauncher/` with the binary, `.desktop`,
  icon, install script and README, from `launcher/linux`), so its entry has `sha256` (of the archive, checked after the
  download) and `exeSha256` (of the binary inside; what the running launcher is compared with). The updater extracts only
  the binary (`Updater.ExtractLauncher`) to `<exe>.new`, checks `exeSha256`, then `Updater.SwapLauncher`. It only
  self-updates when `ProcessPath` is the launcher's own file name (not `dotnet MNRLauncher.dll`). `Plan.Launcher` and
  `Plan.LauncherBytes` replace `Manifest.Launcher!.Size` in the pages.
* The GitHub token goes through `ISecretStore`; `github.json` and `root.txt` live in `UserConfigDir(Edition.ConfigDirName)`.

### 3.9 Desktop integration

* Opening folders/files/URLs: `IPlatform` (done).
* File dialogs: Avalonia `StorageProvider` (XDG portal on Linux).
* Paths: always `Path.Combine`; never build paths with `\`. Display paths with the OS separator.
* Linux desktop entry (optional, open question 3): `~/.local/share/applications/mnr-launcher.desktop` + icon,
  written by the launcher on first start ("Add to applications menu" in Settings).

---

## 4. Core files: link, port, or move to the app

While the WPF launcher exists (until the cut-over), files that need **no** change are **linked** into
`MNRLauncher.Core.csproj` (`<Compile Include="../MNRLauncher/Core/X.cs" Link="Core/X.cs"/>`, as `MNRSetupCli` does),
so both launchers share one copy and a fix lands in both. Files that must change get a **ported copy** in
`MNRLauncher.Core/Core/`, keeping the same public API wherever possible so the linked files compile unchanged. At
the cut-over the linked files are moved (`git mv`) into `MNRLauncher.Core/Core/` and the WPF project is deleted.

| File | State (5.2c) | Notes |
|---|---|---|
| SelfDecrypter, Rpcn | **linked** | no OS-specific code |
| Profiles, SaveBackup, Accounts | **linked** | audited: they only use `ModManager.SafeName` (the ported copy), `Settings.Unprotect` (kept) and `ApplicationData` (`~/.config` on Linux, where RPCS3 keeps `rpcn.yml`) |
| IsoReader, PkgInstaller | **ported copy** | one line each: the "stay inside the folder" check used `OrdinalIgnoreCase` (`PathCase.IsInside`). The WPF originals stay linked by `MNRSetupCli` |
| ModManager | **ported copy** | `mod.json`, `files`, `patches.txt`, `preview.png` are found in any case (`PathCase.Child`: mods are made on Windows; the game itself finds `files/` case-insensitively but opens `patches.txt` by the exact path in `MNR_MOD_PATCHES`); import resolves folder spellings and uses `IsInside`; `SafeName` forbids Windows' characters on every OS |
| CreationSync, CreationDownload | **ported copy** | `*.CMD` patterns match any case, `File.Exists(stem + ".SAV")` and writes go through `PathCase`, folders are created/reused through `PathCase.CreateDir` (no `Vehicle` next to `VEHICLE`), data dir = `Paths.CreationsData` |
| Paths | **ported** | `GameExe` via `GameExeRelative`; `RootPointerFile` via `UserConfigDir`; new `ConfigDir`, `CreationsData`; `GameData`, `InstalledUsrdir`, `CreationsDir` resolve case on Linux; `GameExeMarch` default is `haswell` on Windows, `x86-64-v2` on Linux |
| Settings | **ported** | `Protect/Unprotect` delegate to `Platform.Current.Secrets` (same names, same JSON) |
| PcSettings | **ported** | `IniFile` with `IPlatform.IniEncoding`; `Microphones()` = `Platform.Current.Microphones.List()` |
| ControlMap | **ported** | `KeyName` = `VirtualKeys.Name`; `Binding.Describe(IEnumerable<JoystickInfo> devices, Func<int,string>? axisName = null)` |
| Joystick | **dropped** | `Platform.Current.Joysticks` |
| GameRunner | **ported** | per-platform exe, `MakeExecutable`, always logs to `logs/last_run.txt` when `!HasGameConsoleWindow`, `ArgumentList`, `ExitMeaning` via the platform, `NotX64Problem()`; **fix**: `EnableRaisingEvents` is switched on after the `Exited` handlers are attached (a game that dies in milliseconds, e.g. exit 127, never raised `EarlyExit`) |
| GameSetup | **ported** | stage 4 is `Toolchain.Provision` (new `CheckTools()`), stage 5 `Toolchain.BuildProcess`; a build that fails because the compiler can't read `mnr_race.profdata` is retried without `--pgo-use` (open question 5); disc folders are found in any case |
| Updater | **interim port** | Paths, GameSetup and BugReport call it, so it had to compile: token via `Settings.Protect`, `AppDataDir` = `Paths.ConfigDir`, `FreeBytes`, `PathCase.IsInside`, `MakeExecutable` on the new launcher, `Restart()` without WPF. **5.2d continues from this file** (manifest `launchers`, pack `platforms`, publishing) |
| BugReport | **ported** | `Make()` and `LastCrash()`; `MakeAndShow` is gone (app: `Platform.Current.RevealFile(BugReport.Make())` + `IDialogs.Message`); `MainWindow.LauncherVersion` is `AppInfo.LauncherVersion` |
| CreationInstaller | **ported** | SkiaSharp thumbnails (`PngSize` reads the PNG header); every PS3 name found through `PathCase`; names forbid Windows' characters on every OS |
| CreationStore | **ported** | no `ThumbnailImage` (`Thumbnail` is the path); import resolves folder spellings, `IsInside` |
| PathCase, AppInfo | **new** | `PathCase`: case-insensitive `Files/Resolve/FileExists/DirExists/CreateDir/DeleteFile`, `IsInside`, `InvalidFileNameChars`; `AppInfo.LauncherVersion` |
| Themes | done | data only in Core; `ThemeApplier` in the app |

**Case sensitivity (1.1), what the audit found.** Linux file names are case-sensitive, .NET's `GetFiles(dir, "*.CMD")` and
`File.Exists` too, but the game resolves every path case-insensitively (`host.c fs_ci_resolve`) and creates files in the
spelling it is asked for ("00001661_WildDuck.sav" next to the launcher's ".SAV"; `Data/Local` or `DATA/LOCAL`). So: (1) every
search pattern naming a PS3 file matches any case; (2) every existence check, delete, move and overwrite of a PS3 file goes
through `PathCase.Resolve` (component by component, like the game); (3) a folder is created through `PathCase.CreateDir` so
`VEHICLE` is reused for `Vehicle`; (4) "is this path inside that folder" uses the file system's comparison, never
`OrdinalIgnoreCase`: on Linux `MODS/x` is not inside `mods/x`, and `../../MODS/x` was an escape from an archive extraction;
(5) comparisons between names the game treats as one file (`stem` equality, conflicts between mods) stay case-insensitive.

---

## 5. WPF → Avalonia mapping (for 5.3)

| WPF / WPF-UI | Avalonia 12 |
|---|---|
| `ui:FluentWindow`, `ui:TitleBar`, `ui:ImageIcon` | `Window` (system decorations), `Icon` |
| `ui:SymbolIcon Symbol=...24` | `PathIcon Data="{StaticResource Icon.Play}"` |
| `ui:ToggleSwitch` | `ToggleSwitch` |
| `ui:TextBox` (placeholder) | `TextBox PlaceholderText=` |
| `ui:ThemesDictionary` / `ApplicationThemeManager.Apply` | `<FluentTheme/>` + `Application.RequestedThemeVariant` |
| `ApplicationAccentColorManager.Apply` | resources `SystemAccentColor`, `...Light1-3`, `...Dark1-3` (ThemeApplier) |
| `Style x:Key` + `BasedOn` + `Trigger` | style classes and selectors (`Button.primary:pointerover`), `ControlTheme` for templates |
| `{DynamicResource Bg}` | same |
| `UserControl`, `Grid`, `DockPanel`, `StackPanel`, `WrapPanel`, `UniformGrid`, `Border`, `ScrollViewer`, `ListBox`, `ItemsControl`, `ComboBox`, `Slider`, `ProgressBar`, `CheckBox`, `RadioButton`, `TabControl`, `Image`, `Run` | same names (Avalonia `Grid` also has `ColumnDefinitions="220,*"`) |
| `PasswordBox` | `TextBox PasswordChar="●"` |
| `Visibility` | `IsVisible` |
| `ToolTip="..."` | `ToolTip.Tip="..."` |
| `RenderOptions.BitmapScalingMode` | `RenderOptions.BitmapInterpolationMode` |
| `MessageBox.Show` | `await Dialogs.Message/Confirm` |
| `OpenFileDialog` etc. | `await Dialogs.OpenFiles/SaveFile/OpenFolder` |
| `Dispatcher.Invoke/BeginInvoke` | `Dispatcher.UIThread.Invoke/Post` |
| `DispatcherTimer` | `Avalonia.Threading.DispatcherTimer` |
| `PreviewKeyDown`, `KeyInterop` | tunnel `KeyDownEvent`, `KeyMap.ToVirtualKey(e.PhysicalKey)` |
| `MouseLeftButtonUp` | `PointerReleased` |
| `Loaded`/`Unloaded` | same events (or `AttachedToVisualTree`) |
| `BitmapImage` (file or URL) | `new Bitmap(stream)` / `Bitmap.DecodeToWidth(stream, w)` |
| `Application.Current.Shutdown()` | `(ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)!.Shutdown()` |
| `RenderTargetBitmap` + `PngBitmapEncoder` | `RenderTargetBitmap.Render` + `Save` |

---

## 6. Work items

Dependencies: 5.2a, 5.2b, 5.3a can start at once. 5.2c needs only the contracts (done). 5.2d after 5.2c's `Paths`.
5.3b-* need 5.3a (styles, dialogs) and code against 5.2c's APIs (same names as today, listed in section 4); they can
start with 5.2c in parallel if they stick to those names.

### 5.2a — Windows platform verification (Windows PC needed)
* Files: `MNRLauncher.Core/Platform/Windows/{WindowsPlatform,DpapiSecretStore,WinmmDevices,WindowsToolchain}.cs`.
* Build and run `MNRLauncher.Core.Tests` on Windows; check DPAPI values from an existing WPF `settings.json` open
  (`Unprotect`), joysticks/mics list as in the WPF launcher, `IniEncoding` round-trips a non-ASCII mic name with the
  game. Add a `[Windows]` section to the tests.

### 5.2b — Linux platform completion
* Files: `MNRLauncher.Core/Platform/Linux/*.cs`, tests.
* Test `Sdl3Devices` with a real gamepad and a wheel (`dotnet run --project launcher/MNRLauncher.Core.Tests -- devices`):
  same order/VID:PID/axis values as the game's `[pad]`/`input` log lines; check the launcher holding joysticks open
  doesn't disturb the running game (and FFB). Verify the distro package names on Debian/Ubuntu, Arch, openSUSE
  containers (`LinuxToolchain.Families`). Decide clang/python minimum versions (open question 4) and add them to
  `Check`. Optional: libsecret store.

### 5.2c — Core port (done)
* Files created in `MNRLauncher.Core/Core/`: `Paths, Settings, PcSettings, ControlMap, GameRunner, GameSetup, BugReport,
  CreationInstaller, CreationStore` (as planned), plus what the audit and the dependencies needed: `PathCase`, `AppInfo`,
  ported copies of `IsoReader, PkgInstaller, ModManager, CreationSync, CreationDownload`, and the interim `Updater`
  (section 4). Linked: `SelfDecrypter, Rpcn, Profiles, SaveBackup, Accounts`.
* `MNRLauncher.Core.csproj`: `SkiaSharp` 3.119.4 and `SkiaSharp.NativeAssets.Linux` 3.119.4 (SkiaSharp itself carries only
  the Windows and macOS libraries; Avalonia.Skia pulls the same two, so the app has one copy).
* Tests (`MNRLauncher.Core.Tests/CoreTests.cs`, 300+ checks, a throw-away MNR folder and config folder): Paths per platform
  (a fake `IPlatform`), Settings (secrets round trip, a WPF-written settings.json and its migrations), PcSettings, ControlMap
  (a CRLF controls.cfg from Windows), thumbnails (128x128 out of PNG/JPEG, 64x64 redone), CreationInstaller/Store/Sync/Download
  and ModManager with lower-case and mixed-case names, GameRunner (environment, exit codes, a stand-in game that dies with 127
  and is started without +x), GameSetup (a lower-case disc dump), BugReport (secrets blanked), the linked files, Updater.
* Acceptance met: `dotnet build launcher/MNRLauncher.Core` (also `-p:Edition=Public`) 0 warnings, CA1416 clean;
  `dotnet run --project launcher/MNRLauncher.Core.Tests` all pass.

### 5.2d — Updater and publishing (done)
* Files: `MNRLauncher.Core/Core/Updater.cs` (port), `launcher/publish_release.py`, `launcher/publish_public.py`,
  `launcher/public_files.py`.
* Manifest `launchers` map and pack `platforms` (3.8); publish both RIDs from `MNRLauncher.Avalonia`; Linux
  self-update (chmod, restart); `public_files.source_files()` includes the new projects.
* Acceptance: a dry-run publish lists both launcher assets; an old WPF launcher still updates (reads `launcher`).

### 5.3a — App shell and infrastructure
* Files: `MNRLauncher.Avalonia/{Program.cs, App.axaml(.cs), MainWindow.axaml(.cs)}`, `Styles/Launcher.axaml`,
  `Styles/Icons.axaml`, `Services/Dialogs.cs` (implements `IDialogs`), `Services/Converters.cs` (path → Bitmap,
  bool → visibility helpers if needed), `Services/TestModes.cs` (all `App.xaml.cs` modes), `Pages/TabsPage.cs`.
* Port `App.xaml` styles, the nav style with icons, version text, "Update available" button and the quiet update check
  (`MainWindow.xaml.cs:85-115`), first-run work (`MainWindow.xaml.cs:28-43`), `--shot`.
* Acceptance: `--shot` writes a picture of every page in each theme on Linux and Windows.

### 5.3b-1 — Play, Setup, Updates
* Files: `Pages/PlayPage.axaml(.cs)`, `Pages/SetupPage.axaml(.cs)`, `Pages/UpdatePage.axaml(.cs)`
  (from `PlayPage.xaml*`, `SetupPage.xaml*`, `UpdatePage.xaml*`).
* Setup on Linux: show `Toolchain.Check()` as a checklist with the install command (copy button) and "Check again";
  stage 4 is "Check tools" instead of "Download tools".

### 5.3b-2 — Settings tabs and Controls
* Files: `Pages/SettingsTabs.cs` (Game, Graphics, Audio and voice, Online, Appearance, Advanced),
  `Pages/ControlsPage.axaml(.cs)` (from `SettingsTabs.cs`, `ControlsPage.xaml*`).
* Controls page on `IJoysticks`/`JoystickState`/`KeyMap`; variable axis count; `Release()` on unload. Hide
  "Show the log window" when `!HasGameConsoleWindow`.

### 5.3b-3 — Creations, Mods, Profiles
* Files: `Pages/BrowsePage.axaml(.cs)`, `Pages/CreationsPage.axaml(.cs)`, `Pages/ModsPage.axaml(.cs)`,
  `Pages/AccountsPage.axaml(.cs)`, `Pages/SavesPage.axaml(.cs)`.
* URL images (BrowsePage), path images (converters), `PasswordBox` → `TextBox PasswordChar`, folder opening via IPlatform.

### Cut-over (after all of the above, on both systems)
Move the linked files into `MNRLauncher.Core/Core/`, delete `launcher/MNRLauncher`, point `MNRSetupCli` at the Core
project (drop `CliShims.cs`), update `README.md`/`publish_public.py` texts ("C#, WPF" → "C#, Avalonia").

---

## 7. Open questions for the user

1. **Linux edition:** DECIDED (user, 2026-11-30): public edition only. The private edition stays Windows-only; adding it
   later would need prebuilt Linux `mnr` packs in the private releases (`platforms` in the manifest supports it).
2. **Launcher distribution on Linux:** DECIDED (user, 2026-11-30): `.tar.gz` with a `.desktop` file and icon. a single executable `MNRLauncher-linux-x64` (as on Windows), a `.tar.gz` with a
   `.desktop` file and icon, an AppImage, or Flatpak? (Flatpak's sandbox would make building with the host's clang
   awkward; the single file is the simplest.)
3. **Desktop entry:** should the launcher add itself to the applications menu on first start?
4. **Minimum versions:** which clang and python3 does build.py need? (Here: clang 23.1.6, Python 3.15.2.) Ubuntu 24.04
   has clang 18 and no SDL3 package; Debian 13 has SDL3. Is a distribution without SDL3 packages (Ubuntu 24.04 LTS)
   in scope?
5. **PGO profile:** `re/mnr_race.profdata` is written by llvm-mingw's LLVM; an older system clang may reject a newer
   profile format. Fall back to building without `--pgo-use` on that error, or ship a profile per LLVM version?
6. **Controllers on Linux** couldn't be tested here (none connected): can you run
   `dotnet run --project launcher/MNRLauncher.Core.Tests -- devices` with a pad and the wheel plugged in?
7. **Secrets on Linux:** is the 0600 key file enough, or do you want the desktop keyring (libsecret) when available?
8. **Committed junk:** `launcher/MNRLauncher/C_/Users/Quack/...` (creation downloads saved under a literal Windows path)
   is in the repository; delete it?
9. **Avalonia version:** 12.1.6 chosen (12.2.0 came out a week ago). OK to stay on 12.1.x until the port is done?
