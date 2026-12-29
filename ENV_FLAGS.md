# Environment variables (MNR_*)

Every switch the game, the launcher and the build script read. The launcher sets some of these for the game from its
settings; the rest are for testing and debugging. To use one by hand, add it under Settings > Advanced > Extra
environment switches (`NAME=value`), or set it before starting the game yourself (`set MNR_X=1` in a Windows command
prompt, `MNR_X=1 ./mnr ...` on Linux).

Unless an entry says otherwise, a switch is off when it isn't set. Many debug switches only check whether the variable
exists, so `MNR_X=0` can still turn one on: remove it to turn it off. The `MNR_D3D_*` switches belong to the Direct3D 11
renderer (Windows) and the `MNR_VK_*` ones to the Vulkan renderer (Linux and macOS); the Vulkan renderer also reads
those `MNR_D3D_*` ones that make sense there.

## Read by the launcher and the build

| Variable | What it does |
|---|---|
| `MNR_ROOT` | =<folder>: the MNR folder to use (otherwise the folder the launcher sits in, the chosen install folder, or `Games/MNR` in your user folder). The game reads it too (default: found from its own folder) |
| `MNR_KIT_URL` | =<url>: download the Linux or macOS build kit from there instead of the release (its checksum must still match) |
| `MNR_LAUNCHER_TOUCH` | =0: the launcher uses pointer events only on X11 (for X servers on Android where its buttons don't take clicks) |
| `MNR_BUILD_MEMORY` | =<GB>: build.py plans for this much memory instead of what is free (fewer files at once; under 4 GB no optimisation across files) |
| `MNR_RUNTIME_LIBS` | =<folder>: build.py takes the libraries the game ships with (SDL3, shaderc, MoltenVK) from there; the launcher sets it from the kit |

The recompiler scripts read these while they translate (rebuild with `build.py --regen --spu` after changing one):
`MNR_PPU_NOALIAS=0`, `MNR_SPU_DIRECT=0`, `MNR_SPU_CLEAN=0` and `MNR_SPU_TASK_BLOCKS=0` go back to the older, slower
generated code; `MNR_SPU_LOOPS=<programs>|all` picks the SPU programs whose loops keep their registers in one place (default:
skinning); `MNR_SPU_FNREGS=1` is an experiment; `MNR_HOOKS` (set by build.py) names the hook list.
`MNR_SPU_SPLIT=<programs>|all` picks the SPU programs that are cut into several files so they compile on several cores (default: two
that a race hardly uses), `MNR_SPU_PART=<MB>` how much C each of those files gets (default 6).

## Set by the launcher for the game

| Variable | Launcher setting | What it does |
|---|---|---|
| `MNR_SAVEDATA_DIR` | Profiles: a save profile other than the default | =<folder>: keep saves there (save profiles, test runs) |
| `MNR_FPS_CAP` | Settings > Game: frame rate (when not 30) | =<fps>: frame-rate cap (the game's frame lock and the flip pacing); default 30, =0 unlocked |
| `MNR_NO_FPS` | fps counter off | =1: no fps counter |
| `MNR_MUTE` | Settings > Audio: mute | =1: no sound (timing kept) |
| `MNR_GAME_LOG` | Settings > Advanced: detailed log | =1: the game's own debug messages in the log |
| `MNR_SAVEDATA_LOG` | Settings > Advanced: detailed log | =1: log save-data reads and writes |
| `MNR_RUMBLE` | =0: no controller vibration (default: the game's own, on Xbox-style controllers; on Linux and macOS every gamepad SDL knows) |
| `MNR_RUMBLE_GAIN` | 0-200: vibration strength in percent (default 100) |
| `MNR_RUMBLE_LOG` | =1: print every vibration change the game asks for |
| `MNR_NO_XINPUT` | Settings > Controls: controller off | =1: ignore Xbox (XInput) controllers |
| `MNR_RESOLUTION` | Settings > Graphics: resolution (when not 720p) | =<height> (360, 540, 1080, 1440, 2160...): render resolution |
| `MNR_ANISO` | Settings > Graphics: anisotropic filtering | =2..16: anisotropic texture filtering |
| `MNR_FXAA` | Settings > Graphics: FXAA | =1: FXAA edge smoothing |
| `MNR_DYNRES` | =1: the 3D scene's resolution goes down in steps (to 55% at most, never below 360p) while the graphics chip can't keep up, and back up (Direct3D only) |
| `MNR_BUDGET_LOG` | =1: in the track studio, print how full each memory pool behind the budget bar is |
| `MNR_BIG_MAP` | =0: new tracks get the PS3's map size (1024 m); =1: every track opens on the 2048 m map, also ones made on the small one (tests) |
| `MNR_TERRAIN_DUMP` | =<flips>: every so many flips, the ground heights to terrain_a.bin (8 bytes a cell, the first two a 16-bit float) and terrain_b.bin |
| `MNR_FORCE_TRACK` | =<creation id>: (tests) every offline race is on that downloaded track |
| `MNR_UPSCALE` | Settings > Graphics: upscaling | =1: a picture drawn smaller than the window (`MNR_RESOLUTION`) is enlarged with an edge-adaptive, sharpening upscale instead of plain stretching; no effect when it is as large as the window |
| `MNR_UPSCALE_SHARP` | Settings > Graphics: upscaling, sharpness | =0..100: how much `MNR_UPSCALE` sharpens; default 50 |
| `MNR_INPUT_CONFIG` | Settings > Controls: any bindings | =<file>: controller bindings for wheels, pedals and non-Xbox pads (the launcher's controls.cfg) |
| `MNR_MODS` | Mods: enabled mods | =<dir>;...: enabled mods, first one with a file wins |
| `MNR_UNLOCK_TRACKS` | unlock all career tracks | =1: every career track counts as unlocked |
| `MNR_ALLOW_REMIX` | allow remixing | =1: the creation studios open anyone's creations for remixing (only on our own server) |
| `MNR_MOD_PATCHES` | Mods: enabled mods with patches | =<file>;...: enabled mods' patches.txt, in load order |
| `MNR_HOSTS` | Settings > Online: server | =<name>=<ip>;...: host-name overrides for the game's network (the launcher points the PSN names at the chosen server) |
| `MNR_NET` | Settings > Online: play online | =1: networking on (online play) |
| `MNR_P2P_PORT` | Settings > Online: race port (when not 3658) | =<port>: this PC's race port instead of 3658 (two PCs on one network) |
| `MNR_NET_LOG` | online + detailed log | =1: log connections and transfers; =2 also the data |
| `MNR_P2P_LOG` | online + detailed log | =1: log player-to-player port and signalling traffic |
| `MNR_NP_ID` | Profiles: the signed-in account | =<RPCN name>: the online identity |
| `MNR_NP_HELPER` | online (the launcher's ticket service) | =<ip:port>: where the launcher serves sign-in tickets and RPCN events |
| `MNR_ASPECT` | Settings > Graphics: Screen shape (when not 16:9) | =<w>:<h> (16:10, 3:2, 21:9, 24:10, 32:9): the race and 3D scenes fill that shape, menus and HUD stay 16:9 |
| `MNR_FOV` | Settings > Graphics: Field of view | =<degrees>, -30..60: added to the game cameras' field of view |
| `MNR_LOW_DETAIL` | Settings > Graphics: detail | =1: the two-player split-screen detail (no shadows, grass or motion blur, shorter draw distances); =2: the three-player detail (lower still); =3: less than the four-player detail (props and ground at their simplest, things that look small on the screen not drawn) |
| `MNR_LOD` | (tests) | =<name>=<number>,...: changes numbers of the chosen detail set (LODPARAMETERS: PixelThreshold, Model_distanceD, ...) |
| `MNR_GAME_AA` | Settings > Graphics: the game's own anti-aliasing off | =0: the game's 2x anti-aliasing off |
| `MNR_STATUS_FILE` | always | =<file>: the game writes what the player is doing there (Discord status) |
| `MNR_JOIN_FILE` | always | =<file>: the launcher writes the player to join there (Discord "Join") |
| `MNR_LOG_FILE` | always | =<file>: also write the output to that file |

## Useful by hand (not set by the launcher)

| Variable | What it does |
|---|---|
| `MNR_FULLSCREEN` | =1: start in fullscreen |
| `MNR_RES_SCALE` | =<factor>: render-resolution scale instead of a height |
| `MNR_NO_VSYNC` | =1: no flip pacing and no vsync (uncapped) |
| `MNR_SPU_ASYNC` | =<n>: SPU job worker threads (0 = inline; default half the logical cores, 2..8) |
| `MNR_QTASK_WORKERS` | =<n>: number of qTask worker threads (default 4, or 3 on processors with up to 4 threads) |
| `MNR_NO_VCACHE` | =1: vertex cache off (copy all vertex data every draw; A/B); =2: only for data in main memory |
| `MNR_GCM_WHOLE_RING` | =1: old command-ring behaviour (wait for a full drain at every wrap; A/B) |
| `MNR_RUN_LOG` | =0: don't keep a copy of each run's log in logs (the newest 100 are kept) |
| `MNR_PATCHES` | =<file>: a different game patch file |
| `MNR_RSX` | =sw: the old software renderer instead of the GPU one (Direct3D 11 on Windows, Vulkan elsewhere) |
| `MNR_HLE_STRICT` | =1: stop at the first unimplemented system call (instead of returning 0) |
| `MNR_TEX_CHECK` | =1: check every texture for unseen writes (slow) and report |
| `MNR_SHOT` | =<flip>,...: screenshots of those frames (shot_<flip>.bmp) |
| `MNR_HEADLESS` | =1: no window (hidden test runs) |
| `MNR_EXTRA_MODES` | =0: race setup offers only the game's own Pure and Action |
| `MNR_SHUFFLE` | =0: no Track Shuffle row in Race Settings |
| `MNR_SPEED_CLASS` | =0: no fourth speed class in Race Settings; =<number>: its top speed (default 45; Fastest is 38) |
| `MNR_SPEED_CLASS_SET` | =<name>=<number>;...: other numbers of its karts, for tuning (`drift.` before a drift parameter) |
| `MNR_DRIFT_BRAKE` | braking in a drift, on at every speed: =0 off, =2 only in the fourth speed class |
| `MNR_DRIFT_BRAKE_SET` | =<brake 0-1>,<stick into the turn>,<centred>,<away from it>,<turning force>,<speed kept 0-1>,<speed lost per second>: how hard it brakes, how fast the kart turns while it does, and the part of the drift's speed a held brake settles at (default 0.25,165,45,-40,10000,0.6,12) |
| `MNR_SHUFFLE_SERVER` | =<address>: a different server for Track Shuffle |
| `MNR_FREECAM` | =0: the free camera (F6) off |
| `MNR_HOTLAP_GHOSTS` | =0: no ghosts in offline Hot Lap races |
| `MNR_HOTLAP_UPLOAD` | =0: don't send Hot Lap and Time Trial times and ghosts to the server; =any (tests): send any single-player race's |
| `MNR_BOOTH_RACE` | =0: the ModSpot's Community Hot Laps booth only shows the day's track; it can't be opened or raced from |
| `MNR_BOOTH_TRACK` | tests: the id of another track for that booth |
| `MNR_BOOTH_LOG` | =1: log the messages that booth's screen gets |
| `MNR_TEX_PATCHES` | =0: leave the game's texture data as it is (no picture fixes) |
| `MNR_VK_DEVICE` | =<index or part of the name>: which GPU the Vulkan renderer uses (default: the first discrete one) |
| `MNR_VK_FIFO` | =1: strict vsync (FIFO) in the Vulkan renderer |
| `MNR_VK_FENCE_TIMEOUT` | =<s>: how long the Vulkan renderer waits for the GPU before giving up (default 10; more for software Vulkan) |
| `MNR_FONT` | =<.ttf>: the font for the text entry and HUD (Vulkan renderer) |

## Testing and debugging

Most only add log lines or save pictures; the ones marked A/B switch a fix off to compare.

### Graphics

| Variable | What it does |
|---|---|
| `MNR_BBSHOT_SURF` | =1: with `MNR_BBSHOT`, the displayed surface at its own size instead |
| `MNR_BBSHOT` | =<flip>,...: the window's picture as presented (bb_<flip>.bmp; shows resolution and FXAA) |
| `MNR_BLIT_LOG` | =1: log the first scaled image copies (blits) |
| `MNR_CAMFIND` | =<flip>: guest addresses holding the eye position at that flip |
| `MNR_CAMLOG` | =1: per flip, the largest translation of a perspective transform (finds the camera) |
| `MNR_D3D_ALL_TEX_UNITS` | =1: bind all texture units every draw (old behaviour, A/B) |
| `MNR_D3D_BLITSAVE` | =1: save the source and result of each blit |
| `MNR_D3D_CONSTLOG` | =<from flip>,<texture 0 address, hex>: all vertex constants at the first main-pass draw with that texture, each flip |
| `MNR_D3D_CPUBLIT` | =1: do image copies (blits) on the CPU instead of the GPU (A/B) |
| `MNR_D3D_DARKDUMP` | =<from flip>: a frame much darker than the last one saves every surface (and the next frame's) |
| `MNR_D3D_DARKLOG` | =1: log frames much darker than the one before |
| `MNR_D3D_DEPTH_FB` | =<hex addr>,...: copy these depth buffers too when read while bound (test) |
| `MNR_D3D_DIRTYROWS` | =1: write back only the rows a surface was drawn in |
| `MNR_D3D_DRAWLOG` | =<from flip>: every draw into the main scene, with its shader programs and key state |
| `MNR_D3D_DROPLOG` | =<from flip>: draws the renderer drops before drawing, with the reason |
| `MNR_D3D_F16MASKSWAP` | =1: swap the colour mask for half-float targets (test) |
| `MNR_D3D_F16REV` | =1: read float RGBA surfaces as W,Z,Y,X (test) |
| `MNR_D3D_F16SCALE` | =<f>: scale for half-float targets shown as 8-bit (default 1/64) |
| `MNR_D3D_FEEDBACK_LOG` | =<flip>: log draws that sample their own render target, from that flip |
| `MNR_D3D_FLAT` | =1: a flat colour per 3D draw |
| `MNR_D3D_FLIPCULL` | =1: flip the triangle winding used for culling (test) |
| `MNR_D3D_FPDUMP_TEX` | =<hex texture 0 address>: the same for the fragment programs of draws with that texture |
| `MNR_D3D_FPDUMP` | =<hex> (the value `MNR_D3D_SAVETARGET` prints) or all: disassembly and HLSL of that fragment program |
| `MNR_D3D_FPFAIL` | =1: disassembly of programs the translator rejects |
| `MNR_D3D_FREQLOG` | =1: log vertex attributes with a frequency divider (instancing) |
| `MNR_D3D_LAZY` | =0: turn off lazy surface write-back (A/B) |
| `MNR_D3D_LOD0` | =1: textures use their base level only |
| `MNR_D3D_LOG` | =1: log surfaces the CPU overwrites while the GPU still owns them |
| `MNR_D3D_LUT_CPU` | =1: turn off the GPU colour-lookup path (A/B) |
| `MNR_D3D_NOCULL` | =1: draw without back-face culling (debug) |
| `MNR_D3D_NODEPTH` | =1: draw without depth testing (debug) |
| `MNR_D3D_NO_FEEDBACK_COPY` | =1: no copy when a draw samples its own render target (A/B) |
| `MNR_D3D_NO_RO_DEPTH` | =1: no read-only depth binding (A/B) |
| `MNR_D3D_NO_STATE_CACHE` | =1: create D3D state objects every draw (A/B) |
| `MNR_D3D_ONLYPROPS` | =1: draw only the prop batches |
| `MNR_D3D_POFSLOG` | =1: log polygon offset (depth bias) values |
| `MNR_D3D_SAVETARGET` | =<FP value>: save the render target after draws with that fragment program (debug) |
| `MNR_D3D_SAVE_CONSTS` | =1: print blend state and fragment constants with each saved target |
| `MNR_D3D_SAVE_FMT` | =<fmt>: MNR_D3D_SAVETARGET saves every target of that colour format |
| `MNR_D3D_SAVE_FROM` | =<flip>: MNR_D3D_SAVETARGET only from that flip |
| `MNR_D3D_SAVE_MAX` | =<n>: how many targets MNR_D3D_SAVETARGET saves (default 200) |
| `MNR_D3D_SAVE_SKIPADDR` | =<hex>,...: MNR_D3D_SAVETARGET skips these target addresses |
| `MNR_D3D_SAVE_SKIPFP` | =<hex>,...: `MNR_D3D_SAVETARGET` skips draws with these fragment programs |
| `MNR_D3D_SAVE_TEX` | =,<n>,...,: save the textures of those step-dump draws (commas at both ends) |
| `MNR_D3D_SAVE_WH` | =<w>,<h>: MNR_D3D_SAVETARGET saves every target of that size |
| `MNR_D3D_SHADOW_NOSWAP` | =1: old shadow-map behaviour (A/B) |
| `MNR_D3D_SKIP_TARGET` | =<hex>: drop draws into that colour target |
| `MNR_D3D_SKIP_ZPREPASS` | =1: skip depth-only pre-pass draws (test) |
| `MNR_D3D_STEPDUMP` | =<flip>: save the target after each draw of that frame (debug) |
| `MNR_D3D_STEPEVERY` | =<n>: with the step dump, save every n-th draw (default 40) |
| `MNR_D3D_STEPLOGALL` | =1: with the step dump, log every draw |
| `MNR_D3D_STEPTARGET` | =<hex>: with the step dump, only draws into that target |
| `MNR_D3D_STEPWHITE` | =1: with the step dump, report near-white pixels after each draw |
| `MNR_D3D_SURFSHOT` | =<flip>: save every live RGBA8 colour surface as surf_<addr>_<w>x<h>.bmp |
| `MNR_D3D_SYNC_MAX` | =<pixels>: largest surface written back to guest memory (default 512x512) |
| `MNR_D3D_SYNC_OFF_AT` | =<flip>: no surface write-backs from that flip on (experiment) |
| `MNR_D3D_SYNC_SHADERS` | =1: compile shaders in the draw instead of in the background |
| `MNR_SHADER_SEED` | =0: don't add the known shaders of the player's disc copy to the shader list |
| `MNR_SHADER_SEED_OUT` | =<file>, with `mnr EBOOT.elf --shaders`: write shader_seed.h from this PC's shader list (`--shaders` alone compiles every known shader and exits; the launcher does that after a build) |
| `MNR_D3D_TARGETS_AT` | =<flip>,...: the sequence of colour targets drawn into during those frames |
| `MNR_D3D_TEXDUMP` | =<hex addr>: raw bytes of that texture |
| `MNR_D3D_TEXLOG` | =1: log texture uploads |
| `MNR_D3D_TEXSET` | =<from flip>: per frame, the distinct textures the main scene samples |
| `MNR_D3D_TGTLOG` | =<hex addr> or <w>x<h>: log the draws into that colour target |
| `MNR_D3D_TRACE_ADDR` | =<hex>: trace draws and copies touching that address |
| `MNR_D3D_TXLLOG` | =1: vertex programs that fetch vertex textures |
| `MNR_D3D_VTXLOG` | =1: log the first vertex attributes read from RSX memory |
| `MNR_D3D_WATCHDRAW` | =<w>,<h>,<fmt>[,<count>]: act on blended draws whose texture 0 has that size and format (the `MNR_D3D_WATCH*` switches) |
| `MNR_D3D_WATCHOUT_AT` | =<n>: MNR_D3D_WATCHOUT outputs at instruction n |
| `MNR_D3D_WATCHOUT` | =<expression>: the watched draw outputs float3(<expression>), opaque |
| `MNR_D3D_WATCHSAVE` | =1: save the target after the watched draw, every 30th flip |
| `MNR_D3D_WATCHSTEP` | =<n>: step-dump the frame after the n-th watched draw |
| `MNR_D3D_WATCH_FROM` | =<flip>: MNR_D3D_WATCHDRAW only from that flip |
| `MNR_D3D_WATCH_NFP` | =<n>: MNR_D3D_WATCHDRAW only programs of that length |
| `MNR_D3D_WBLOG` | =1: log surface loads and write-backs, with what caused them |
| `MNR_WB_DELAY` | =<ms>: test, the write-back of the big targets a race leaves behind waits this long, as on a slow graphics card |
| `MNR_D3D_ZPASS_FIXED` | =1: occlusion queries always report "visible" (A/B) |
| `MNR_D3D_ZPASS_SYNC` | =1: wait for occlusion results synchronously (old behaviour, A/B) |
| `MNR_D3D_ZQLOG` | =<flip>: log occlusion queries from that flip |
| `MNR_FPC_STATS` | =1: fragment-program cache hits and misses |
| `MNR_FPC_VERIFY` | =1: compare each cached fragment program with a fresh decode |
| `MNR_FPKEY_VERIFY` | =1: check that the fragment-program key kept from the last draw matches one computed again |
| `MNR_FP_PREC` | =0: old fragment-shader translation without precision modifiers (tests) |
| `MNR_GLSL_DEMOTE` | =1: with `MNR_GLSL_TEST`, emit demote instead of discard |
| `MNR_GLSL_TEST_OPT` | =1: with `MNR_GLSL_TEST`, also run the SPIR-V optimizer |
| `MNR_GLSL_TEST` | =1: with the software renderer, translate and compile every distinct program to GLSL |
| `MNR_HLSL_TEST` | =1: with the software renderer, also translate and compile every distinct program to HLSL (`MNR_GLSL_TEST`: to GLSL) |
| `MNR_LAZY_LOG` | =1: who reads written-back surfaces |
| `MNR_LAZY_PAGE` | =<bytes>: a bigger page unit for lazy write-back (Vulkan; tests 16 KB pages on a 4 KB system) |
| `MNR_OSK_DUMP` | =1: save the text-entry panel as osk_panel.bmp every 2 s while it is open |
| `MNR_PERF_RACE` | =<delay s>,<length s>: one "[perf] race" line with the frame times of that part of the race |
| `MNR_PRESENT_LOG` | =1: keep logging where the shown pictures come from, every 300 flips (Vulkan; otherwise only the first 3000) |
| `MNR_RSX_CMDTRIG` | =<hex value of 0x08E4>: print the commands around the first use of that fragment program (after flip 3000) |
| `MNR_RSX_DRAW_FROM` | =<flip>: start drawing at that flip |
| `MNR_RSX_DRAW_HEAVY` | =<n>: drawing stays off until a frame issues at least n draws |
| `MNR_RSX_DUMPCMDS` | =1: with `MNR_RSX_DUMP`, every method of that frame |
| `MNR_RSX_DUMP_HEAVY` | =<k>: dump the frame k frames after the first one with 4500 or more draws |
| `MNR_RSX_DUMP_TARGET` | =<hex colour offset>: every draw into that render target |
| `MNR_RSX_DUMP` | =<flip>: print every draw of that frame with its programs and inputs |
| `MNR_RSX_FLIP_SLEEP` | =<ms>: sleep at each flip (a slower GPU) |
| `MNR_RSX_LOG` | =1: a summary of every 60th frame (draws, uploads, write-backs by cause) |
| `MNR_RSX_NODRAW` | =1: never draw |
| `MNR_RSX_REPORTLOG` | =1: log GPU report (query) requests |
| `MNR_RSX_REPORTVAL` | =<flip>: log the values reported for queries from that flip |
| `MNR_RSX_SCLOG` | =1: histogram of methods on the 2D subchannels, with the frame log |
| `MNR_RSX_TICKLOG` | =1: every 5 s, what the command processor did, flips or not (long loads) |
| `MNR_SHOT_EVERY` | =<k>: with `MNR_RSX_DRAW_HEAVY`, a screenshot of every k-th frame once drawing is on |
| `MNR_SURF_VERIFY` | =1: run the old and new surface write-back side by side and report differences |
| `MNR_TEX_LOG` | =1: what the renderer does with thumbnail-sized textures |
| `MNR_TEX_VERIFY` | =1: compare each fast texture decode with the per-texel one |
| `MNR_VK_DEPTH_COPY` | =1: write depth surfaces back through a copy instead of the compute path (A/B) |
| `MNR_VK_HUD_TEST` | =1: show the HUD's volume and microphone lines and a sample notice |
| `MNR_VK_LUT_CHECK` | =1: compare every 60th GPU colour lookup with the CPU path |
| `MNR_VK_NO_PRETOUCH` | =1: leave surface write-back before file reads to the fault handler (A/B) |
| `MNR_VK_OSK_TEST` | =<text>: show the text-entry panel with that text |
| `MNR_VK_STATS_SURF` | =1: with `MNR_VK_STATS`, list the live surfaces |
| `MNR_VK_STATS` | =1: renderer counters and GPU times every 300 frames |
| `MNR_VK_SYNC_PIPELINES` | =1: create pipelines in the draw instead of in the background |
| `MNR_VK_VALIDATE` | =1: the Khronos validation layer (when installed) |
| `MNR_VPCDUMP` | =<flip>: every vertex constant at the end of that frame |
| `MNR_VSTAT` | =1: per 300 flips, vertex bytes used: all, from RSX memory, unchanged for 2 or more scans; and copied, by reason |
| `MNR_WIDE_UI_STRETCH` | =1: with `MNR_ASPECT`, the menus and HUD stretched across |
| `MNR_WW_FULL` | =1: the write-watch scans all memory, not only the blocks used in the last 600 frames |
| `MNR_WW_LOG` | =1: what the write-watch scans, and how long it takes |
| `MNR_WW_MPROTECT` | =1: the write-watch uses mprotect even where the kernel has something faster (Linux) |
| `MNR_WW_SYNC` | =1: do the write-watch memory scan on the GPU thread instead of in the background |

### Audio and voice

| Variable | What it does |
|---|---|
| `MNR_AUDIO_PORTLOG` | =1: raw level per port, about once a second |
| `MNR_AUDIO_SILENT` | =1: drive the audio device with silence and report how often it ran dry (tests without sound) |
| `MNR_AUDIO_STALL_LOG` | =1: when the game's audio is late, log what every game thread is doing |
| `MNR_AUDIO_WAV` | =<file>: also write the mix to a 16-bit stereo WAV |
| `MNR_VOICE_NODECODE` | =1: skip voice decoding (silence; test) |
| `MNR_VOICE_TEST_WAV` | =<16 kHz mono 16-bit WAV>: the file, looped, is the microphone and is always sent |

### Network and online

| Variable | What it does |
|---|---|
| `MNR_NET_HEX` | =1: UDP datagrams in hex, and where the port number 3658 appears in them |

### SPU, jobs and native code

| Variable | What it does |
|---|---|
| `MNR_CPU_SETUP` | =0: leave power throttling and the choice of cores to Windows (default: throttling off for the game, and it stays off a laptop processor's low power cores) |
| `MNR_JOBCHAIN_HIGH_PRIO` | =1: the job-chain thread at the highest priority (experiment) |
| `MNR_JOBCHAIN_LOCKSTEP` | =0: opening a job chain's guard doesn't wait for the batch to run (tests; can freeze races) |
| `MNR_JOBCHAIN_LOG` | =1 or higher: log the SPURS job chains, and each job binary the first time |
| `MNR_JOB_DMALOG` | =1: log SPU job DMA transfers |
| `MNR_JOB_DMAWATCH` | =<hex addr>: every DMA write covering that word, with the value |
| `MNR_NATIVE_NOFMA` | =1: native maths without FMA instructions |
| `MNR_NATIVE_NOAVX2` | =1: native geometry one point or triangle at a time (as on CPUs without AVX2) |
| `MNR_NATIVE_OFF` | =1: use the recompiled originals of the native-replaced functions |
| `MNR_NATIVE_VERIFY` | =1: run native and original functions side by side and report differences |
| `MNR_OCC_RING` | =1: keep the last 6 occlusion maps and their inputs, saved when a frame goes dark |
| `MNR_REMIX_OFF` | =1: forbid remixing even with MNR_ALLOW_REMIX (tests) |
| `MNR_SPUFUNC_DMA_ENTRY` | =<hex>: with MNR_SPUFUNC_DMA, only that SPU function |
| `MNR_SPUFUNC_DMA_FROM` | =<flip>: with `MNR_SPUFUNC_DMA`, every call of the occlusion functions from that flip on |
| `MNR_SPUFUNC_DMA` | =1: each DMA of the SPU functions, with its first words |
| `MNR_SPUFUNC_LOG` | =1: log SPU function calls |
| `MNR_SPUFUNC_TIME` | =1: time per SPU function every 10 s (same as `MNR_SPU_TIME`) |
| `MNR_SPUNUM_LOG` | =1: log which SPU number each host thread plays |
| `MNR_SPU_DELAY_US` | =<us>[,<entry hex>]: sleep before that SPU function (default 0x5a10, CullBucket): timing test |
| `MNR_SPU_NOAOT` | =1: interpret even compiled programs (the step limit then catches hangs) |
| `MNR_SPU_SAMPLE` | =<s>: once the race began, sample the job-chain thread for that long |
| `MNR_SPU_SERIAL` | =1: one SPU function at a time |
| `MNR_SPU_TIME` | =1: time per SPU program every 10 s |
| `MNR_SPU_VERIFY` | =1: first interpret each compiled SPU program on a copy and compare (slow; =2, =3: see spu.c) |
| `MNR_SYNC_SPIN` | =<us>: spin that long before a blocking wait (experiment) |
| `MNR_TASK_DMA` | =<elf hex>: the DMA of that task's first 3 runs |

### Core, input, files and test automation

| Variable | What it does |
|---|---|
| `MNR_AI_DEBUG` | =1: with `MNR_AI_REPEAT`, log it |
| `MNR_AI_PLAYER` | the game's own debug option "AIControlsHumans", so the AI drives the player's kart: =1 from the start, =2 once a track file is opened, =3 once the race begins |
| `MNR_AI_REPEAT` | =<s>: apply `MNR_AI_PLAYER` again every s seconds, for karts made later (Hot Lap) |
| `MNR_AUTODRIFT` | =<flip>: from then on also drift left then right, to fill the boost gauge |
| `MNR_AUTODRIVE_AFTER` | =<file>:<s>: start auto-driving <s> seconds after that file is opened |
| `MNR_AUTODRIVE` | =<flip>: from then on hold R2 and tap Cross, no Start |
| `MNR_AUTOPRESS_NIS_HOLD` | =<s>: with MNR_AUTOPRESS_NOSKIP, how long presses pause for an in-engine cutscene (default 90) |
| `MNR_AUTOPRESS_NOSKIP` | =1: no automatic presses while a video or cutscene plays |
| `MNR_AUTOPRESS` | =1: tap Start, then Cross, every 3 s (headless test runs) |
| `MNR_BANNER_BMP` | =<file>: save the knock-out announcement as a picture |
| `MNR_BANNER_TEST` | =<name>,...: always show the knock-out announcement with those names |
| `MNR_BOOT_ATTR` | =<n>: override the boot attribute the game sees (tests) |
| `MNR_DUMPMEM` | =<flip>:<hex addr>:<hex len>[;...]: dump of guest memory at that flip |
| `MNR_DUMP_AFTER` | =<s>: a thread dump after that many seconds |
| `MNR_DUMP_ON_SIGUSR1` | =1: `kill -USR1 <pid>` writes a thread dump (Linux and macOS) |
| `MNR_DUMP_REPEAT` | =<s>: with `MNR_DUMP_AFTER`, again every so many seconds |
| `MNR_DXT_DUMP` | =1: save each texture-compression source as dxt_NNN_<addr>.bmp |
| `MNR_DXT_LOG` | =1: log texture-compression jobs |
| `MNR_EQ_WATCH` | =<queue id, hex>: log who connects to and sends to that event queue |
| `MNR_FLIP_HANDLER` | =1: call the game's flip handler from the vblank thread (experimental) |
| `MNR_FS_LOG` | =1: log every file the game opens |
| `MNR_FRAMELOG` | =<file>: during a race, a line per frame: time, draws, what the graphics thread worked on and waited for, processor time of each thread |
| `MNR_GAME_LOG_TIME` | =1: timestamp game log lines (seconds) |
| `MNR_GCM_CALLLOG` | =<from flip>: per flip, each command-buffer CALL with the draws inside it, for 300 flips |
| `MNR_HLE_TRACE` | =a,b: log system calls whose names contain a or b |
| `MNR_IMGENC_DUMP` | =1: save the picture the image encoder reads from memory |
| `MNR_IO_VERIFY` | =1: check the fast GPU address lookup against the plain scan |
| `MNR_LABEL_STATS` | =1: label 68 traffic per second |
| `MNR_LKS_LOG` | =1: log the Last Kart Standing state every few seconds |
| `MNR_LKS_OFF` | =1: Last Kart Standing with the game's own empty rules |
| `MNR_LKS_SHOW_OUT` | =1: knocked-out karts stay visible |
| `MNR_MATHPROBE` | =<hex fn>: once, call that guest float function for a few values and print the results |
| `MNR_MOVIE_WAIT` | =1: movies also wait for the 30 Hz frame lock (old behaviour) |
| `MNR_NO_SEM_ACQUIRE` | =1: ignore GPU semaphore waits (A/B) |
| `MNR_NP_LOG` | =1: log PSN (NP) friends/presence calls |
| `MNR_NP_TICKET` | =<file>: a sign-in ticket from a file instead (tests) |
| `MNR_OSK_AUTO` | text entry is answered at once with this text, or the game's suggested one when empty |
| `MNR_PAD2` | =1: the same as `MNR_PADS=2` |
| `MNR_PADS` | =<n>: plug in pads for players 2..n, driven by the pad script's p2..p4 steps |
| `MNR_PAD_SCRIPT_AFTER` | =<file>: the pad script's clock starts when the game first opens that file (default: the first pad read) |
| `MNR_PAD_SCRIPT` | ="<s>:<buttons>;<s>:<buttons>;...": press those buttons at those seconds (syntax: the comment above `pad_script` in host.c) |
| `MNR_PGO_EXIT_AFTER` | =<s>: a `build.py --pgo-gen` build writes re/mnr.profraw and exits after that long |
| `MNR_PROFILE_DELTA` | =1: each profile snapshot covers only its own interval |
| `MNR_PROFILE_GUEST` | =1: also write the game's own call stack of every sample in races to `mnr_guest_stacks.txt` (Windows) |
| `MNR_PROFILE_KEEP` | =1: one file per profile snapshot |
| `MNR_PROFILE_THREAD` | =<text>: sample only threads whose name contains this |
| `MNR_PROFILE_UNWIND` | =1: count samples outside the game under the game function that called out |
| `MNR_PROFILE_WALL` | =1: `MNR_PROFILE` samples by wall time instead of CPU time (Linux) |
| `MNR_PROFILE` | =<seconds>: sample every guest thread's position each millisecond and write a profile that often (Windows and Linux) |
| `MNR_QTASK_BIND` | =<names>: bind only those qTask SPU programs (=none: none; default all) |
| `MNR_QTASK_LOG` | =1: log qTask launches |
| `MNR_QTASK_SPU_ELFS` | =all or a list of names: which qTask SPU programs run; the rest use their PPU versions |
| `MNR_QTASK_SPU` | =0: run the qTasks' PPU versions instead of their SPU programs |
| `MNR_QTASK_STATS` | =1: how many qTasks ran (disc 1.00 build only) |
| `MNR_ROLLING_RESTART_FIX` | =0: restarting a rolling-start race (Hot Lap) goes wrong as before the fix (A/B) |
| `MNR_SCORE_BEST` | =0: Score Attack doesn't keep your best score |
| `MNR_SCORE_LOG` | =1: log the Score Attack players |
| `MNR_SPUJOB_LOG` | =1: every SPU job launch: caller, program, arguments |
| `MNR_SPU_2AB` | =1: keep the SPU version of a job the PC version runs on the PPU (test) |
| `MNR_SPU` | =0: turn off the SPU interpreter |
| `MNR_SYSCALL_LOG` | =1: log system calls |
| `MNR_THUG_FOCUS_OFF` | =1: Thug Race thugs pick targets as in the original game |
| `MNR_THUMB_LOG` | =1: where decoded pictures go |
| `MNR_GPU_REPEAT` | =<n>: Direct3D: every draw n more times, so the graphics card limits the speed (measuring) |
| `MNR_GPU_STATS` | =1: Direct3D: vertex and pixel shader runs per frame, every 300 frames |
| `MNR_TIMELINE` | =<s>[,<length s>]: from s seconds after the race began, record 3 s (or that long) of every blocking call over 50 us on every thread |
| `MNR_TROPHY_LOG` | =1: print the trophy pack as it is read |
| `MNR_TROPHY_TRP` | =<file>: a different trophy pack |
| `MNR_TT_GHOSTS_OFF` | =1: kart collisions stay on in Time Trial and Hot Lap |
| `MNR_TT_LIST_ALL` | =1: the Time Trial board lists every lap, as the game's own does |
| `MNR_USLEEP_LOG` | =1: the GPU labels polled with usleep(300), per 5 s |
| `MNR_VBLANK_HANDLER` | =1: call the game's own vblank handler (experimental, off) |
| `MNR_VOICE_LOG` | =1: each step of the voice-chat setup and its first calls |
| `MNR_WATCH_AT` | =<flip>: arm `MNR_WATCH` at that flip |
| `MNR_WATCH` | =<hex addr>[,<hex len>]: write watchpoint on guest memory (Windows and x64 Linux) |
