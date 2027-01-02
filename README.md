# ModNation Racers PC

A native PC version of ModNation Racers (PS3, version 1.11) for **Windows and Linux**, made from your own copy of
the game. **Experimental:** ARM64 Linux (handhelds, Raspberry Pi 5 class boards) and macOS (Apple Silicon and Intel).

**Website:** [mnr.quackcraft.net](https://mnr.quackcraft.net): server status, who's playing, leaderboards, and every
creation on the server to browse and download.

**Community:** join the [Discord](https://discord.gg/CkDggKNHsM) to find races, share creations, get help
with setup and report bugs.

This repository holds no game files and no game code. The launcher builds the PC version on your PC, once, from
the copy you own: it translates the game's own executable to C and compiles it. That takes about 10 to 30
minutes and about 20 GB of free space. The last step prepares the game's shaders, so that the first races don't stutter
while they are made.

## What you need

1. Your **ModNation Racers disc**, US (BCUS98167) or European (BCES00764 or BCES00701): a decrypted disc image (.iso) or the game
   folder from your own dump.
2. That disc's **1.11 update** package: UP9000-BCUS98167_00-MODNATIONKART002-A0111-V0200-PE.pkg for the US disc,
   EP9000-BCES00764_00-… or EP9000-BCES00701_00-MODNATIONKART002-A0111-V0200-PE.pkg (the one with your disc's title id) for a European one.
3. Optionally a **PS3 system update file** (PS3UPDAT.PUP) for voice chat, if your disc copy doesn't carry one.

## Windows

Download `MNRLauncher.exe` from the [latest release](../../releases/latest) and run it. Its Setup page asks for the
files above, downloads the free llvm-mingw C compiler (about 200 MB, once) and builds the game.

## Linux (64-bit)

Download `MNRLauncher-linux-x64.tar.gz` from the [latest release](../../releases/latest), extract it somewhere you
own (no root needed) and run the launcher in it:

    tar -xzf MNRLauncher-linux-x64.tar.gz -C ~
    ~/MNRLauncher/MNRLauncher

`~/MNRLauncher/install-desktop.sh` adds it to your applications menu. The launcher updates itself in place, so
don't put the folder in /usr/bin or /opt.

Nothing else to install on any distribution, Steam Deck (SteamOS) included: Set up downloads the C compiler
([Zig](https://ziglang.org)'s clang, from ziglang.org) and the libraries the game uses (SDL3, shaderc and the Vulkan
headers, this project's `linux-kit` release download), about 65 MB in all, into the launcher's install folder, each
checked against a pinned checksum. No sudo password or developer mode is needed. The game is built for glibc 2.35,
so it runs on any distribution from 2022 on, and SDL3 and shaderc go next to it. What your system needs is Python 3
(every desktop distribution has it) and a Vulkan driver for your graphics card (Mesa for AMD and Intel, or the NVIDIA
driver); Setup checks both and shows the install command if one is missing. On the Steam Deck, run the launcher in
Desktop Mode for setup.

Developers who want their own compiler and libraries: set `$CC` before starting the launcher, and Setup checks the
system's clang, ld.lld and SDL3 / shaderc / Vulkan development packages instead. The kit is built by
`launcher/linux/build_kit.sh`.

## Experimental: ARM64 Linux and macOS

These builds are new and **nobody has played them on real hardware yet**. They compile on GitHub's ARM and Mac
machines with every change, and the ARM64 Linux build boots under emulation, but expect problems, and please report
what you find on the Discord (with the bug report the launcher makes).

**ARM64 Linux** (Retroid Pocket, AYN Odin, ROCKNIX devices, Raspberry Pi 5...): download
`MNRLauncher-linux-arm64.tar.gz` and use it as described for Linux above. Set up downloads the ARM64 versions of the
compiler and libraries. You need a Vulkan driver (Mesa's Turnip on Snapdragon, PanVK on Mali, or V3DV on the Pi) and
about 3 GB of free memory to build; a handheld takes a long time to build the game (expect an hour or more).

**macOS** (Apple Silicon `osx-arm64`, or Intel `osx-x64`; macOS 12 Monterey or newer):
1. Download `MNRLauncher-osx-arm64.tar.gz` (or `-osx-x64`), double-click it, and move `MNRLauncher.app` to
   Applications.
2. The app isn't notarized by Apple (that needs a paid developer account), so the first start is **right-click >
   Open**, then Open in the warning. On macOS 15 and later: open it once, then System Settings > Privacy & Security >
   Open Anyway.
3. Setup asks you to install Apple's free **Command Line Tools** (the C compiler and Python; macOS shows its own
   install window, no Apple account needed) and downloads the libraries (SDL3, shaderc and MoltenVK, which runs
   Vulkan on Metal).

The game goes in `~/Games/MNR` as on Linux; the launcher's settings are in `~/Library/Application Support`.

## Playing

- **Online:** the launcher signs in with an RPCN account and plays on the MNR PC server (below) by default; another
  server can be entered under Settings > Online.
- **Bigger tracks:** a new track in the Track Studio gets a map of 2048 x 2048 m, twice as wide and twice as long as on
  the PS3. Tracks you already have, and downloads made on the old size, keep it. Every track has room for about twice as
  many pieces of road, props and textures, and 1,500 animated props instead of 750. Tracks that use this need this
  version or newer; a PS3 or an older version of the port may crash on them. For a track with the PS3's map size and
  limits, set Map Size to Original on the Theme Select screen when you start a new track.
- **Creations:** browse the server's characters, karts and tracks on the launcher's Creations page, search them or
  pick a whole pack, and download them into the game. My creations shows what you made and what you installed: turn
  them on and off, export, delete (with Recently deleted to get them back) or drop a `.mnrcreation` file on it. What the
  game downloads by itself while racing is kept apart, under From racing online. In the game, the creation station
  shares and downloads them as it always did.
- **Controls:** Xbox controllers work without setup. Keys, wheels, pedals and other controllers can be bound under
  Settings > Controls.
- **Slow PC or laptop?** The first time it starts, the launcher picks a preset for your graphics chip: Low or Medium
  for graphics built into the processor, High for a graphics card. If it doesn't know the chip, it leaves the
  console's look (720p, 30 fps). Settings you already have are never changed. To pick one yourself, go to
  Settings > Graphics:
  - **Minimal:** as Very low, and below the console's lowest detail: props and ground at their simplest, and things that look
    small on the screen (distant trees, for example) not drawn. For laptops that can't keep up with Very low.
  - **Very low:** 360p, the game's three-player split-screen detail, the game's own anti-aliasing off, sharper upscaling, 30 fps. For
    laptops with built-in graphics (Intel HD and similar).
  - **Low:** 540p and the game's two-player split-screen detail (no shadows, grass or motion blur, shorter draw
    distances), sharper upscaling, 30 fps.
  - **Medium:** 720p as on the console, 60 fps. **High:** 1080p, FXAA and sharper textures, 60 fps.

  Each setting below the preset can still be changed on its own. Lower settings mostly help the graphics chip; the
  game still needs a reasonably fast processor, because the work of the PS3's own processors is now done by yours.
  On battery or in a power-saving mode the game may run slower; the Play page says so when that's the case.
- **Sharper upscaling:** Settings > Graphics > Sharper upscaling enlarges the picture with sharper edges when the
  game draws at a lower resolution than your screen. Its sharpness goes from 0 to 100.
- **Adjust resolution to keep up (Windows):** Settings > Graphics. Draws the game smaller while your graphics chip
  can't hold the frame rate.
- **Controller vibration:** Xbox-style controllers vibrate as the console's did. Settings > Controls turns it off or
  changes its strength. PlayStation 4 and 5 controllers set up on the Controls page vibrate over USB on Windows, not
  over Bluetooth.
- **Speedometer:** Settings > Game > Speedometer shows your speed while you race, in km/h or mph. Off by default, and not shown in split screen.
- **Free camera:** press F6 in the game to fly the game's own debug camera, and F6 again to go back. I/K move
  forward and back, J/L sideways, U/O down and up, F/H turn, R/V tilt, Shift goes faster, and holding the right
  mouse button looks around with the mouse. The keys can be changed under Settings > Controls. It is for
  screenshots and looking around: the game carries on underneath, and your controller still drives your kart.
- **Photo mode:** the game's own Photo Mode (pause menu, offline) pauses the race and hides the race HUD. Its photos
  (L1) are saved in the `photos` folder (Play page > Photos folder). In Photo Mode, F6 swaps its orbit camera for
  the free camera (which also hides the button hints), and F12 saves the picture as a PNG at the resolution the game
  draws at (Settings > Graphics > Resolution), without the FPS counter or chat. The keys can be changed under
  Settings > Controls.
- **Mods:** the launcher's Mods page imports mods (`.mnrmod`, `.zip` or PS3 `.pkg` mod packages), turns them on
  and off, and sets their load order by dragging. Mods that change gameplay are left out while Play online is on, so
  races and the Hot Lap boards stay fair; mods that only change looks and sound always load. To make your own, see [MODDING.md](MODDING.md).
- **Field of view:** Settings > Graphics > Field of view widens the race camera and the game's other cameras.
- **Screens that aren't 16:9:** Settings > Graphics > Screen shape (16:10, 3:2, 21:9, 24:10 or 32:9). The race and the 3D scenes fill
  the whole screen; the menus and HUD keep the console's 16:9 shape in the middle. Off (16:9) by default.

## Track editor

**Track editor** in the launcher's sidebar, under Creations, is a 3D editor (it runs on your PC and sends nothing
anywhere). It has what Track Studio has, and works more like a picture editor: tools down the left side, their settings along the top, and undo for
everything.

- Draw the road with points, set its height, width, banking, surface, fences and shoulders, shape and paint the ground,
  and place, spray or line up props. Props can be scaled and tilted, and placed on a snap grid. Auto populate fills in
  scenery, item pods and boost pads.
- Sky, sun, haze, water and wind, and the parts of every theme and expansion pack in your copy of the game.
- The view uses the light of a race. Motion shows how moving props move, and test karts (up to eight, the first one is
  your own kart and character from your last recorded race) drive the lap while you work.
- Ride goes round the lap in the editor. Test Drive saves the track and puts you on it in the game. It is
  also under Race, Creations, and in Track Studio; share it from there as usual.
- Lay a picture under the track and draw over it, or open one of your tracks or a downloaded one (as a copy, when its
  creator allows remixes). Checks lists what would make the game refuse the track.
- Every save keeps the version before it. The tracks are the game's own files, so Track Studio opens them too.

It reads the models and pictures from your own copy of the game; none come with the launcher.

The editor is unloaded when you go to another page of the launcher, and opens where you were when you come back. It asks
first when a track has changes that aren't saved. It is drawn with what the system has for this: WebView2 on Windows
(part of Windows 11, and of Windows 10 with Edge), WebKit on macOS, WebKitGTK on Linux (Ubuntu, Debian: `libwebkit2gtk-4.1-0`,
Fedora: `webkit2gtk4.1`, Arch: `webkit2gtk-4.1`). Without it the editor can still open in the browser.

## Replays

The game records your races, online and offline, and **Replays** in the launcher's sidebar plays them back in 3D: the real
karts and drivers with their own parts, paint and stickers, and the track's moving objects as they moved in that race.

- Play, pause, go frame by frame, or slow down to a tenth of the speed. Click anywhere on the timeline; it shows the laps, drifts and boosts.
- Follow any racer from behind, from on board or from the trackside, look at the whole track from above, or fly the
  camera yourself (W A S D, Q and E, Shift to go faster, drag to look).
- **Inputs** shows what the followed racer does: stick, gas, brake and buttons, and the last seconds as a graph. It works
  for every racer; for other players online, both of you need this version or newer.
- The game keeps the last 10 races and clears older ones. **Save** keeps a race for good. Settings > Game > Record races
  changes the number or turns recording off. A race takes a few megabytes.
- A replay is one file (`.mnrreplay` in the `replays` folder). To watch a friend's, use **Import** on the page; you both need the game's
  files, since the replay has none of its models.

Replays have no sound, and item effects (rockets, shields, explosions) aren't drawn yet.

## Extra race modes (experimental)

Race setup (single player, split screen and online rooms) offers five more race types than the original game:

- **Time Trial, Hot Lap, Thug Race and Score Attack** are the game's own modes. Their code is still in the game, only
  hidden from race setup; the PC version shows them again.
  - **Time Trial:** endless timed laps. Everyone else drives as a ghost (drawn see-through, no kart-to-kart
    collisions), and the board top right shows each racer once, with their best lap. Online, it has everyone's laps,
    the other players' and their AI's too.
  - **Hot Lap:** one timed lap each, with the same ghosts and board. A player who is done watches the others
    (L1/R1 switch karts), and the results with everyone's time come once the last kart is in. Online, a Hot Lap
    room starts by itself once enough players are ready (the game treats it as a Hot Seat room, with no host), and
    the rest get 90 s more after the first lap is in.
  - **Thug Race:** an action race against thugs, the aggressive AI drivers of the career's thug races. Online, with
    AI on, the server fills the room with thugs and shares them out evenly (8 racer slots with two players: three
    each), and each player's thugs go after that player.
  - **Score Attack:** no weapons; points for drifts, jumps and stunts, plus a bonus each lap.
- **Extreme**, a fourth speed class above Elite, is in the Speed Class row for races against the AI, offline Hot Laps and
  Track Studio's test races, and for online rooms on this project's server. Only games that have Extreme online see such a room;
  everyone else needs to update first. An Extreme Hot Lap counts on a board of its own, shown on the website and the Discord.
- **Braking in a drift** slows the kart and tightens the drift, in every speed class, offline and online.
- **Last Kart Standing** was made from scratch for the PC version. Only its name was left in the game files (its rules
  were an empty placeholder). Each time the leader completes a lap, the last karts still racing are knocked out, as
  many as it takes to be down to one kart by the final lap: with 8 karts and 9 laps one a lap, with 12 karts and 3 laps
  four a lap. Each knock-out is announced on screen with the racer's character and name and how many karts are left
  (karts knocked out together share one announcement), and the
  knocked-out kart disappears from the track, the minimap and the racer bar; the place and racer count on the HUD
  count only karts still racing. A knocked-out player watches the rest of the race (L1/R1 switch karts), and the
  results, at the end, show knocked-out karts as **OUT** with the lap they went out on. Online, every player sees the
  same knock-outs, and the race runs until the last kart is out (this needs the MNR PC server).

Players who join an online room with one of these modes need this version. These modes were never finished or tested
in the original game, so expect rough edges (split screen is untested so far). To get the game's own race setup back
(Pure and Action only), add `MNR_EXTRA_MODES=0` under Settings > Advanced > Extra environment switches.

## The new ModSpot

Behind the ModSpot's bridge there is now an island with roads, grass, ramps and a kart park, built by Drew. The computer's
karts drive there too. The launcher makes it from your own game files the first time you press Play, in about a second; the game's
files stay as they are. With Play online on, everyone is in the current ModSpot: when the server has a new one, the launcher
gets it before the game starts (about 1 MB, signed, and like the one in the launcher it holds no file of the game). Offline you choose under
Settings, Game, "ModSpot when you play offline": the current one, the one as on the console, or one you made yourself. A mod
that replaces the ModSpot's files also brings its own, offline only.

### ModSpot editor

**ModSpot editor** in the launcher's sidebar, under Track editor, is for making an island of your own behind the bridge. You
draw its outline (the boardwalk, railings and bridge come by themselves), paint the ground with the game's own surfaces, add
roads, hills, raised areas, ramps and props, and lay the routes the computer's karts drive. Every station has to be there
once; the editor says what is missing. "Try it in the game" makes it your ModSpot when you play offline. "Export hub file and
pictures" writes a `.mnrhub` file others can open in their editor. It holds your design and no files of the game. Online
everyone stays in the current ModSpot.

If the launcher says a file isn't the 1.11 update's own, "Repair the 1.11 update" on the Updates page puts the files back from
your own update package.

## Road Trip (experimental)

If you have your own copy of ModNation Racers: Road Trip (PS Vita), already decrypted, the launcher can add parts of it to
the game: Updates page, Add my Road Trip files, then pick the folder with `wad_game_all.hdr` and `wad_game_all.dat`.
It is optional. Nothing of Road Trip comes with the launcher, nothing of your files is sent anywhere, the PS3 game's
own files are never replaced, and Remove takes everything out again.

- **Tracks:** Road Trip's 30 race tracks, after the game's own. Most of them use parts of the PS3 game's DLC packs, and
  the game doesn't list a track without its packs. They open in the track editor to look at, but copies of them can't be saved or shared.
- **Landmarks:** 15 props (Big Ben, the Taj Mahal, the Colosseum and others) for your own tracks. Only players who added
  their Road Trip files can race a track with them.
- **Weapons:** the Weapons row in race setup switches between PS3 and Road Trip. Road Trip has Nature, Fire, Ice and
  Mines, and trades a weapon for boost (10, 25 or 50 % for level 1, 2 or 3) where the PS3 game has its second way to fire.
  They fly, hit and last as in Road Trip. Sounds and the drivers' reactions are still the PS3 game's, and some warnings are missing.
- **Online**, everyone in the room needs Road Trip's files for its weapons, tracks and landmarks, and an up to date launcher.

Tracks you made yourself on the Vita can be added too, without the rest: My creations, from the decrypted save.
They are not used for Hot Laps.

## Track Shuffle

Track Shuffle races random community tracks from a pool you choose, one after another. Each track is downloaded for
you, so you don't need any of them installed first, and a track doesn't come back until you've raced the whole pool.

**How to use it**

1. In the launcher, keep **Online** on, with the server set to `mnr.quackcraft.net`. Shuffle gets its tracks from the
   MNR PC server, in single player too.
2. Start a **Single-Player Race**, or host an **Online Casual Race**, and pick any track.
3. In **Race Settings**, go down to the last row, **Track Shuffle**, and press left or right to choose a pool. Then
   start the race. Set the row back to **Off** to race normally.

**Pools**

| Pool | Tracks |
|---|---|
| **All Tracks** | any community track on the server |
| **Hearted Tracks** | the tracks you've marked as a favorite in the game (L1 in a track list) |
| **Hearted Creators** | every track by the players you've hearted |
| **This Creator** | tracks by whoever made the track you picked |

**How it plays**

- **Online rooms:** the host picks the pool. The room races a run of up to 10 tracks back to back, and everyone in
  the room downloads them automatically. When the run is over, the server deals the next one.
- **Single player:** one track at a time. The next track downloads while you race the one before. Your first race
  needs a few seconds in Race Settings to download its track. If a track isn't ready in time, you race the track you
  picked. Restarting a race gives you the next track.
- With **This Creator** in single player, the first race is on the track you picked, then the creator's other tracks.
- Tracks that use DLC parts are in the pool only if you have DLC installed.
- A pool with nothing in it (no hearts yet) leaves you on the track you picked. Downloaded tracks stay in your game.

To hide the row, add `MNR_SHUFFLE=0` under Settings > Advanced > Extra environment switches. Servers of your own need
the PLGarage add-on and the Bombd patch in `server/` (see [server/README.md](server/README.md)).

## The MNR PC server

The launcher plays on **mnr.quackcraft.net** by default: a private ModNation server (PLGarage for the web side,
Bombd for matchmaking and races) run by the project's maintainer for players of this PC version.

- **Sign-in:** your RPCN account; the server makes your ModNation profile the first time you sign in.
- **Online play:** races, rooms and matchmaking as on the PS3.
- **Community Hot Laps:** the purple booth in the ModSpot has a new community track every day, with its best lap so
  far. Open it and press X to race the track; it's downloaded first if you don't have it, and stays with your tracks.
- **Creations:** the community archive, about 13,000 characters, karts and tracks the community collected in
  packs, each under its original id and credited to its original creator (a creator who signs
  in with the same name gets their account), plus everything players share in the game from now on. The launcher's
  Creations page browses it by name, creator, type and pack; the [website](https://mnr.quackcraft.net) does too, and
  its downloads install with Creations > Install from file.
- **Status:** it runs on a rented server and can be down now and then. The website shows whether it's up, and
  outages and maintenance are posted in #server-status on the [Discord](https://discord.gg/CkDggKNHsM).

To run your own server, see [`server/README.md`](server/README.md): the setup, the small add-on it uses (the
creation catalogue and archive import) and how to point players at it.

## Source

How to build it by hand: [BUILDING.md](BUILDING.md). Every environment switch: [ENV_FLAGS.md](ENV_FLAGS.md). Making
mods: [MODDING.md](MODDING.md).

- `launcher/MNRLauncher.Avalonia`: the launcher (C#, Avalonia), the same on Windows, Linux and macOS.
  `launcher/MNRLauncher.Core`: its shared code (platform layer, setup, updater). `launcher/MNRLauncher.Core.Tests`:
  tests (`dotnet run --project launcher/MNRLauncher.Core.Tests`). `launcher/MNRSetupCli`: command-line setup.
  `launcher/linux`: the Linux package's files and the script that builds the Linux build kit. Public edition:
  `dotnet publish -c Release -r win-x64|linux-x64|linux-arm64 -p:Edition=Public` (needs the .NET 10 SDK); the macOS apps are made
  by `.github/workflows/mac-launcher.yml`.
- `re/recomp`: the PC runtime (C) and the recompiler (`ppu2c.py`, `spu2c.py`, `build.py --target
  windows|linux|linux-arm64|macos-arm64|macos-x64`). Direct3D 11 on Windows, Vulkan and SDL3 on Linux and macOS; how the port is put together is in
  [re/recomp/PORTING.md](re/recomp/PORTING.md) and [launcher/PORTING_LAUNCHER.md](launcher/PORTING_LAUNCHER.md).
- `re/functions_v111.tsv`: the game executable's function list. `re/mnr_race.profdata`: the build's play profile.
- `patches/patches_v111.txt`: data patches.
- `server/`: for people who host an online server: the PLGarage patch and how to set the server up
  ([server/README.md](server/README.md)). The launcher never downloads or changes these files.

## Credits

The Linux port (platform layer, Vulkan renderer, SDL3 front end and the Avalonia launcher) is by
[PlayingKarrde](https://github.com/PlayingKarrde). The new ModSpot was built by Drew. The server's creation archive is the community's: creations collected
and shared in packs, each credited to its creator. The Linux build kit uses [Zig](https://ziglang.org),
SDL3, shaderc and the Vulkan loader (licences in the kit). The launcher's icons are Microsoft's Fluent System Icons (MIT
licence, see `launcher/MNRLauncher.Avalonia/THIRD_PARTY_NOTICES.txt`).

ModNation is a trademark of Sony Computer Entertainment America LLC. This project is not affiliated with or
endorsed by Sony.
