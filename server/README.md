# Running your own server

Everything here is for people who host an online server for the PC version (the address players pick under
**Settings > Online** in the launcher). If you only play, you don't need this folder.

**The launcher doesn't use this folder.** It only downloads releases (`runtime.zip` and the launcher itself), never
these files, and the publish scripts leave `server/` alone. Nothing here holds game files: the two lists the server
needs from the game are copied from your own copy by `patch_plgarage.py`.

## What the server is

Two open-source programs, plus the patch below:

| Program | What it does | Source | Tested at |
| --- | --- | --- | --- |
| PLGarage | The web side: sign-in, profiles, creations, leaderboards (TCP 10050) | [jackcaver/PLGarage](https://github.com/jackcaver/PLGarage) | `68a228b` |
| Bombd | Matchmaking and the race rooms (TCP 10412, 10501, 10505, 10510, 10513, 10514, 13452; UDP 50002) | [ennuo/Bombd](https://github.com/ennuo/Bombd) | `d7ab87c` |

PLGarage gets two added files and a few small changes to its own (listed at the top of `patch_plgarage.py`). Bombd gets a few small patches. The newest,
`bombd/roadtrip-tracks.patch`, does for Road Trip's own tracks, and for shared tracks with its landmarks, what the one before it does for its weapons:
only players who have added their own Road Trip files get into such a room, and a host can't pick such a track while someone in
the room lacks them. That one, `bombd/roadtrip-rooms.patch`, lets rooms race with ModNation Racers: Road Trip's weapons, for players who have added their
own Road Trip files in the launcher: it works like the Extreme rooms below, and a room with someone in it who doesn't have
them races with the game's own weapons. Before that, `bombd/extreme-rooms.patch`, lets rooms race in the PC version's fourth speed class, Extreme: the host's game marks its
race settings, Bombd shows the room only to games that know the class and lets nobody else in (it asks PLGarage,
`mnrpc/can`, whether that player's game said so with `mnrpc/hello`), and games without it see everything else as before.
The third,
`bombd/track-shuffle.patch`, is for Track Shuffle, the race setup's option to race random tracks from a pool: the
host's game sends the pool with its race settings, and Bombd makes the room a series of the pool's tracks, which
PLGarage deals (`mnrpc/shuffle`: all tracks, the host's hearted tracks, tracks by players the host hearted, or the
picked track's creator; no track repeats until the pool has run out). When the series is over, the next one is dealt.
Players download each track as for any series. Single-player Shuffle needs only PLGarage: the game asks
`mnrpc/shuffle/next` (public; `dlc=0` leaves out tracks with DLC parts) for one track at a time. The second,
`bombd/coming-attractions-booth.patch`, gives the Modspot's Coming Attractions booth (the game's DLC Demo booth) the
server's track of the day, which PLGarage picks (`mnrpc/booth`): an archive Top Track or a track uploaded to the server,
every other day. The Hot Lap booth gets an official track every day. The first, `bombd/extra-race-modes.patch`, is for
the extra race types the PC version offers:

- **Results:** ModNation sends its race type as its own number (0 Pure, 1 Action, 2 Last Kart Standing, 3 Time Trial,
  4 Hot Lap, 5 Thug Race, 6 Score Attack). Bombd read it as its karting race types, so Last Kart Standing results
  were filed as battles. With the patch each type is filed under ModNation's own game type.
- **Thug Race rooms:** the AI drivers Bombd adds to a room with AI on are all thugs (from its career list). Bombd already
  shares the AI out between the players in turn, so each player gets the same number of thugs.
- **Race ends:** in Last Kart Standing a knocked-out kart counts as finished, so the room waits up to 15 minutes for the
  last one instead of 35 seconds; in Hot Lap the players get 125 seconds to finish their lap.
- **Online times on the leaderboards:** Bombd's check of each player's results is commented out upstream, and it was
  the only thing that marked a player as finished. PLGarage saves times only for finished players, so no online time
  was ever saved. With the patch a player's own result decides it, and each kart is counted once even when every
  player reports every kart.

## The patch: `plgarage/MnrPcController.cs`

`patch_plgarage.py` copies it into PLGarage, with two lists taken from your game. It adds:

- **A guard for PLGarage's `/api/...` routes** (its moderation API: deleting users and creations, bans, moderator
  accounts): they answer only on the server itself, the local network (192.168.137.x) and Tailscale; from anywhere
  else they answer 404 and the attempt is logged (`[mnrpc guard] refused`). The game never uses them. It runs as an
  ASP.NET hosting startup in PLGarage's own assembly, so players' real addresses are kept. Also set
  `"CreateDefaultModerator": false` in PLGarage's `config.json`: with it on, PLGarage creates a moderator
  `admin` / `admin` whenever it has none.
- **The daily Hot Lap track** (the Modspot's Hot Lap booth): PLGarage only picks tracks with the track editor's
  "Auto Reset" setting, which archived tracks don't carry, so it only ever picked official tracks. A few minutes after
  its midnight pick the add-on replaces it, day by day in turn: an official track, one from the archive's "Top Tracks"
  pack, then one a player uploaded to the server (another Top Track while there are none), not repeating the last 60
  (`mnrpc.hotlap.json` beside the app). Online Hot Lap times on other tracks are moved to that track's Time Trial
  board, so the daily board only shows today's track; their ghost moves with them (from the `ONLINE_HOT_SEAT_RACE`
  ghost folder to `ONLINE_TIME_TRIAL_RACE`, where the game downloads Time Trial ghosts).
- **What a player's game knows** (`GET /mnrpc/hello?user=<name>&can=extreme,roadtrip,roadtrip2`): the PC version says at the ModSpot that
  it can race in Extreme rooms and in rooms with Road Trip's weapons; kept for a day, in memory. Games that say `roadtrip` without `roadtrip2` are older and get no Road Trip rooms: their weapons fly differently. `mnrpc/can` answers Bombd, from the server itself only.
- **What needs Road Trip** (`MnrPcRoadTrip.cs`): Road Trip's thirty tracks and shared tracks with its landmarks. `GET /mnrpc/needs?track=<id>` answers
  Bombd, from the server itself only; the catalogue marks them (`needs_road_trip`), and Track Shuffle, the Hot Lap and the booth leave them out.
- **A creation catalogue** for the launcher's Creations > Browse page: `GET /mnrpc/catalog` (search by name,
  creator or description, `type`, `sort` = newest, oldest, name or downloads, `pack`, `page`, `per_page`) and
  `GET /mnrpc/packs`; `GET /mnrpc/caps` answers `mnrpc catalog 1`. Players download from it the way the game does
  (the server's own `data.bin`), so the launcher shows exactly what the game can get. Creations players publish in
  the game are in it too; banned ones are not.
- **Archive import** (`POST /mnrpc/archive/import?dir=<folder>&pack=<name>[&owner=<account>]`, from the server
  itself only): adds a folder of creations as the game saves them (`<id>_<NAME>.CMD` with its `.SAV`/`.TRK` and
  `.PNG`, in any sub-folders, such as a PS3 `DOWNLOAD` folder or the community archive's packs) under their own ids,
  credited to their creators. Each file's checksums are checked as the game checks them; ids under 10000 (a
  player's unpublished creations) and ids already on the server are skipped. Each creator gets an account named
  after them, without a sign-in attached, which becomes theirs if they ever sign in with that name; `owner` credits
  everything to one account instead. Import into a fresh database (the import numbers accounts as PLGarage does),
  then give the server's own new creations ids above the archive's (step 8 below).
- **Creation tags and the chat filter.** The game downloads its keyword tags and chat filter from the server; stock
  PLGarage doesn't answer those (`tags.xml`, `profanity_filters.xml`), so the tag lists stay empty and the game logs
  "failed to download profanity filter". The patch answers with the game's own lists (`CREATIONKEYWORDTAGS.XML` and
  `PROFANITYFILTER.XML` from the game's DATA folder).
- **A status page** at `http://<server>:10050/mnrpc/status`, answered only on the server itself and your home
  network: who is online, creation counts by type, the archive's packs, accounts.
- **Logging** of friends' creation and leaderboard requests, to look into an empty Download list.

It also changes two of PLGarage's own files, so that a single-player Hot Lap's time is stored (the PC game sends it
at the race's end, with the lap's ghost when it is the player's best): the ghost file is optional in
`GameResources/MNR.single_player_game.create_finish_and_post_stats.xml`, and `GamesController`'s
`PostSinglePlayerGameStats` takes a score without one (no ghost saved; a player's existing ghost is kept). In the
same method, a Hot Lap on a track other than today's becomes a Time Trial before the player's score is looked up, so
a second lap on the same track updates that score instead of adding another row.

## Setting it up

Tested on Ubuntu 26.04 under WSL1 on Windows 10 (the PC that hosts runs it), and on Ubuntu 24.04 on a Google Cloud
e2-micro. The scripts assume a Linux user `mnr-server` with everything in `/home/mnr-server/srv`.

1. **Linux.** On Windows, turn on WSL and install Ubuntu (in an admin PowerShell:
   `wsl --install -d Ubuntu`, then restart). WSL1 shares Windows' network, which keeps port forwarding simple:
   `wsl --set-default-version 1` before installing, or `wsl --set-version Ubuntu 1` after.
2. **Packages and the user** (as root, `sudo -i`):
   ```bash
   apt update
   apt install -y git python3 curl build-essential perl mariadb-server dotnet-sdk-8.0
   useradd -m -s /bin/bash mnr-server
   ```
   A newer .NET SDK works too (the scripts set `DOTNET_ROLL_FORWARD=Major`).
3. **Sources** (as `mnr-server`: `su - mnr-server`):
   ```bash
   mkdir -p ~/srv && cd ~/srv
   git clone https://github.com/jackcaver/PLGarage.git
   git clone https://github.com/ennuo/Bombd.git
   ```
   Then copy this repository's `server` folder to `~/srv/mnr` (for example from
   `/mnt/c/Users/<you>/Downloads/...`), and its scripts to `~/srv/scripts`: `mkdir -p ~/srv/scripts && cp ~/srv/mnr/scripts/*.sh ~/srv/scripts/`.
4. **OpenSSL for Bombd:** `bash ~/srv/scripts/build_openssl.sh` (into `~/srv/openssl`).
5. **The patch, then build both programs:**
   ```bash
   python3 ~/srv/mnr/patch_plgarage.py /mnt/c/Users/<you>/Games/MNR/extracted/PS3_GAME/USRDIR/DATA
   cd ~/srv/PLGarage/GameServer && dotnet publish -c Release -o ~/srv/plgarage-app
   cd ~/srv/Bombd && git apply ~/srv/mnr/bombd/extra-race-modes.patch
   git apply ~/srv/mnr/bombd/coming-attractions-booth.patch
   git apply ~/srv/mnr/bombd/track-shuffle.patch
   git apply ~/srv/mnr/bombd/shuffle-series-fixes.patch
   git apply ~/srv/mnr/bombd/extreme-rooms.patch
   git apply ~/srv/mnr/bombd/roadtrip-rooms.patch
   git apply ~/srv/mnr/bombd/roadtrip-tracks.patch
   dotnet publish Bombd -c Release -o ~/srv/bombd-app
   ```
   The DATA folder is in your own game copy, where the launcher set the game up.
6. **Configure** (as root): `bash /home/mnr-server/srv/scripts/configure.sh <your public IP>`. It makes the
   database and its account, random keys in `~/srv/secrets.env`, Bombd's certificate, and both config files. Run it
   again with the new address if your public IP changes.
7. **Start** (as root): `bash /home/mnr-server/srv/scripts/start.sh`. It starts MariaDB, PLGarage, Bombd (restarted if
   it stops) and the nightly backups. `stop.sh` stops them. On Linux with systemd, install the units in `systemd/`
   instead (copy them to `/etc/systemd/system`, then `systemctl enable --now mnr-server mnr-dashboard`): the
   dashboard and the website run as their own services, so they keep running while the game server is stopped. On Windows, to start it at sign-in, put a
   file `mnr-server.vbs` in `shell:startup` with:
   ```vb
   CreateObject("WScript.Shell").Run "wsl.exe -d Ubuntu -u root -- bash /home/mnr-server/srv/scripts/start.sh", 0, False
   ```
8. **Once, after the first start** (PLGarage has made its tables): import any archive you have, as root, for example
   `curl -X POST "http://127.0.0.1:10050/mnrpc/archive/import?dir=/home/mnr-server/srv/community/packs/Kart%20pack%201&pack=Kart%20pack%201"`
   (the folder must be readable by `mnr-server`; it reports what it added and skipped), then give the server's own
   new creations ids above the archive's: `mariadb PLGarage -e "ALTER TABLE PlayerCreations AUTO_INCREMENT = 10000000"`.
9. **Open the ports.** Forward the ports in the table above from your router to this PC (and allow them in Windows
   Firewall), or open them in your cloud firewall. A DNS name pointing at your public IP is easier to hand out than
   the IP itself.
10. **Players** enter that name or IP under **Settings > Online > Other…** in the launcher.

## Day to day

- **Logs:** `~/srv/plgarage.log` (emptied each time PLGarage starts) and `~/srv/bombd.log`.
- **Dashboard** (`dashboard/`): `http://127.0.0.1:10090` on the server shows its health, players, races, creations
  and both logs, live. It only reads (the logs, the backups and the database), and listens on the server itself only.
  Copy `dashboard/` to `~/srv/dashboard`; `mnr-dashboard.service` runs it. Put `MNR_SERVER_NAME=<your address>` in
  `~/srv/dashboard/dashboard.env` to see where that address points. It keeps a dated copy of PLGarage's log in
  `dashboard/plgarage-history.log`, since PLGarage empties its own on every start.
- **Website** (`site/`, optional): a public site with the server's status, leaderboards and every creation to
  browse and download, behind nginx with HTTPS (`site/nginx.conf`, then `certbot --nginx`). Copy `site/` to
  `~/srv/site` and enable `mnr-site.service`. `site.env` (from `site.env.example`, mode 600) sets its address and a
  Discord webhook for server down / back up alerts.
- **Admin panel** (`/admin` on the website): start, stop and restart the game server, services and ports, players
  online, the logs, bans, hiding creations, a notice across the top of the site, announcements to Discord, and a log
  of every admin action. Set its password once, as root:
  `sudo -u mnr-server python3 ~mnr-server/srv/site/site.py --set-password`, then `systemctl restart mnr-site`.
  Only a salted scrypt hash is kept (`site/admin.json`). Copy `systemd/mnr-site.rules` to
  `/etc/polkit-1/rules.d/50-mnr-site.rules`: it lets the website's account start, stop and restart
  `mnr-server.service` and nothing else. Sessions last 12 hours; 5 wrong passwords lock sign-in for 10 minutes.
- **Backups:** every night at 4:00 into `~/srv/backups/<date>` (the database and the uploaded creations), newest 7
  kept. Run `scripts/backup.sh` (as root) for one now.
- **Updating PLGarage:** `git pull` in `~/srv/PLGarage`, run step 5 again, then `stop.sh` and `start.sh`.

## The current ModSpot

Launchers ask `https://mnr.quackcraft.net/modspot/current.json` before the game starts online and get the ModSpot named there
if it is newer than theirs. These are two plain files in the website's `www/modspot`; no server code is involved, and without
them everyone has the ModSpot in their launcher. `scripts/publish_modspot.py` makes them from a ModSpot of the launcher's
editor and signs them. It runs on the owner's PC: the key stays there and never goes on the server. For a server of your own,
change the address and the key in `launcher/MNRLauncher.Core/Core/ModSpotServer.cs`.

## Never share

`~/srv/secrets.env`, `~/srv/site/site.env`, `~/srv/site/admin.json`, `~/srv/plgarage-app/config.json`, `~/srv/bombd-run/bombd.json` and `bombd.pfx` hold your keys
and passwords. Don't commit them or post them with logs.
