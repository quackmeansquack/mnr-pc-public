# Modding ModNation Racers PC

Mods change the game by **replacing its data files** (textures, models, XML, Lua scripts, sounds…) and by **patching
values in the game's data**. They're managed on the launcher's **Mods** page and need no rebuild: the game picks them up
the next time it starts.

## Using mods

1. Open the launcher's **Mods** page.
2. **Import…** adds a mod (or drop the file on the page). It takes:
   - `.mnrmod` files (the PC mod format, below);
   - `.zip` files with the same layout;
   - PS3 mod packages (`.pkg`, debug or retail). Their `USRDIR` becomes the mod's files, and the package's title and
     version become the mod's name and version. Program code (`EBOOT.BIN`, `.self`, `.sprx`) and encrypted
     `.edat`/`.sdat` files can't be used on PC; they're left out, and the launcher lists them.
3. Turn a mod on with its switch, and drag the ones that are on to set the load order. They load in the order shown:
   when two mods replace the same file, the **earlier one wins**. Such mods are marked "Same files", and when you press
   Play the launcher warns you and lists them.
4. Start the game.

Other buttons: **Export…** saves a mod as a `.mnrmod` file to share, **Show files** opens its folder, **Delete**
moves it to Recently deleted, and **Open mods folder** opens `MNR\mods`.

The launcher marks each mod "Looks only" or "Changes gameplay", from the files in it. While Play online is on, mods that
change gameplay are left out, so races and the Hot Lap boards stay fair. They load again once Play online is off.
Pictures, menus, the game's texts, videos and sounds are looks only; anything else, and a `patches.txt` with patches, is gameplay.

Mods change only your own game. Online, other players don't see your replaced files; their game uses its own.

## Making a mod

**New mod…** on the Mods page makes an empty mod to start from. A mod is a folder in `MNR\mods`:

```
My Mod\
  mod.json       name, version, author, description
  files\         replacement game files, laid out like the game's USRDIR
  patches.txt    optional: data patches
  preview.png    optional: the picture the launcher shows
```

A `.mnrmod` file is the same folder zipped. (If everything in the zip is inside one top folder, the launcher strips
it.)

### mod.json

```json
{
  "Name": "My Mod",
  "Version": "1.0",
  "Author": "you",
  "Description": "What it changes."
}
```

### files\ — replacing game files

`files\` mirrors the game's `USRDIR` folder. A file at `files\DATA\WORLD\THEMEDEFS.XML` replaces
`USRDIR\DATA\WORLD\THEMEDEFS.XML`, whether the game reads it from the disc copy or the 1.11 update. Only the files you
add are replaced; everything else comes from the game as usual.

- **Where the originals are:** your game's files are in the MNR folder, under `extracted\PS3_GAME\USRDIR\` (the
  disc) and `hdd0\game\BCUS98167\USRDIR\` (the 1.11 update). Copy the file you want to change into
  your mod's `files\` at the same path, and edit the copy. Never edit the originals.
- **Names:** case doesn't matter (`files\data\world\themedefs.xml` works too).
- **Formats:** files must be in the formats the PS3 game reads. The game is the PS3 game, so tools and mods made for
  the PS3 or RPCS3 versions work the same way.
- **Only reads are redirected:** the game can't write into a mod.
- **Saves and creations aren't game files:** your saves, karts, characters and tracks live under `hdd0\home` and
  `hdd0\game\BCUS98167_UCC`, not `USRDIR`, so mods don't replace them.

### patches.txt — data patches

Each line changes a value in the game's data when it starts. The format is the same as `MNR\patches\patches_v111.txt`,
the PC version's own patches:

```
# comment
<byte|be16|be32|bef32> <hex address> <value>
```

| Type | Writes |
|---|---|
| `byte` | 1 byte |
| `be16` | a 16-bit number, big-endian |
| `be32` | a 32-bit number, big-endian |
| `bef32` | a 32-bit float, big-endian |

Example, from `patches_v111.txt`: the game always renders at 1280x720.

```
be16 0x0137e642 1280
be16 0x0137e646 720
```

- **Addresses** are memory addresses in the **1.11** game (BCUS98167 01.11), as used by RPCS3 patches for that version.
  Values can be decimal or hex (`0x…`); for `bef32`, a decimal float (`1.5`).
- **Data only, not code:** the PC version's code is compiled ahead of time from the PS3 code, so patches to code
  (addresses below `0x00D53B78`) are skipped, and the log says so. Most RPCS3 patches that change values (resolution,
  timers, limits) work; patches that change instructions don't.
- Patches load after the PC version's own patches, in mod load order, so a later mod's patch to the same address
  wins.

### Sharing

Select the mod and press **Export…** to get a `.mnrmod` file. Others import it with **Import .mnrmod…**. Include only
files you made or changed, not whole folders of the game's own files: they're Sony's, and everyone has their own copy.

## Checking that a mod loads

Start the game, then open `MNR\logs\last_run.txt`. It shows:

- `[mods] <folder>`: each enabled mod;
- `[mods] <game path> -> <your file>`: each file a mod replaced, as the game reads it;
- `[patch] N patches from <file>`: patches applied (and any skipped code patches).

If a file isn't replaced, check that its path under `files\` matches the game's path under `USRDIR`.

## For tools and scripts

The launcher passes the enabled mods to the game in two environment variables. You can set them yourself (for example
under Settings > Advanced > Extra environment switches) when testing without the Mods page:

| Variable | Value |
|---|---|
| `MNR_MODS` | mod folders, `;`-separated, in load order (the first one with a file wins) |
| `MNR_MOD_PATCHES` | patch files, `;`-separated, applied in this order |
| `MNR_PATCHES` | a different base patch file instead of `patches\patches_v111.txt` |

Every other switch the game reads is listed in [ENV_FLAGS.md](ENV_FLAGS.md).
