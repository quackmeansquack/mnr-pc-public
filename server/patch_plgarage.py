"""Adds the MNR PC patch to a PLGarage source tree. Run it inside Linux/WSL, then rebuild PLGarage:

    python3 patch_plgarage.py <your game's DATA folder> [PLGarage source folder]

<your game's DATA folder> is DATA in your own copy of the game, where the launcher put it, for example
/mnt/c/Users/<you>/Games/MNR/extracted/PS3_GAME/USRDIR/DATA (the C: drive is /mnt/c inside WSL).
The PLGarage source folder defaults to ~/srv/PLGarage.

Stock PLGarage (github.com/jackcaver/PLGarage) gets new files only; nothing of its own is changed:
  GameServer/Controllers/MnrPc/MnrPcController.cs   (plgarage/MnrPcController.cs here) see README.md
  GameServer/Controllers/MnrPc/MnrPcRoadTrip.cs     (plgarage/MnrPcRoadTrip.cs here) what needs a player's own Road Trip files
  GameServer/GameResources/mnrpc.tags.xml           the game's creation keyword tags (DATA/CREATIONKEYWORDTAGS.XML)
  GameServer/GameResources/mnrpc.profanity.xml      the game's chat filter (DATA/PROFANITYFILTER.XML)
The two XML files come from your own game copy: this repository holds no game files.
Four stock files get small changes. Two so that a single-player Hot Lap's time (which has no ghost) is stored:
  GameServer/GameResources/MNR.single_player_game.create_finish_and_post_stats.xml
      the ghost file (game_player_stats[ghost_car_data]) is optional: the game sends nothing for a parameter its
      request description marks required
  GameServer/Controllers/Common/GamesController.cs
      PostSinglePlayerGameStats takes a score without a ghost: none is saved, and a player's existing ghost is left;
      and a Hot Lap on a track other than today's is turned into a Time Trial before the player's score is looked up
      (stock PLGarage did it only for a new score, so a second such Hot Lap added a second score)
One so that the ghosts of such a Hot Lap (the Community Hot Laps booth) are found:
  GameServer/Controllers/Player/LeaderBoardController.cs
      a Hot Lap ghost that isn't there is looked up as a Time Trial's, which is how it was stored
Three so that Hot Laps in the PC version's fourth speed class (Extreme) get a board of their own, for today's track only:
  GameServer/Models/GameBrowser/GameType.cs
      HOT_LAP_EXTREME, which the PC version sends when mnrpc/caps says "extreme" (scores: sub group 750)
  GameServer/GameResources/MNR.single_player_game.create_finish_and_post_stats.xml
      the same name in the request's list of game types
  GameServer/Controllers/Common/GamesController.cs
      such a lap on a track other than today's Hot Lap is refused
And one so that signing in doesn't fail with a server error:
  GameServer/Implementation/Common/Session.cs
      a new player's id is above every id in use (stock PLGarage counts the players, so after one was deleted the next
      new player got an id that was taken, and couldn't sign in), and a missing or damaged ticket is refused
And three for ModNation Racers: Road Trip's thirty race tracks and its landmarks (players add them from their own copy):
  GameServer/Utils/UserGeneratedContentUtils.cs
      the thirty tracks count as official tracks, so races on them get a leaderboard
  GameServer/Implementation/Player_Creation/PlayerCreations.cs
      copies of them are refused, and an uploaded track is looked at for the landmarks
  GameServer/Implementation/Common/ContentUpdates.cs
      tracks that need Road Trip are left out of the Top Tracks
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def put(src, dst):
    data = open(src, 'rb').read()
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.exists(dst) and open(dst, 'rb').read() == data:
        print('already there', dst)
    else:
        open(dst, 'wb').write(data)
        print('wrote', dst)


def find(folder, name):
    """The file in folder whatever its case (the disc's names are upper case, a copy's may not be)."""
    for f in os.listdir(folder):
        if f.lower() == name.lower():
            return os.path.join(folder, f)
    sys.exit(f'{name} is not in {folder}: is that the game\'s DATA folder (PS3_GAME/USRDIR/DATA)?')


def ghost_optional(game):
    path = os.path.join(game, 'GameResources', 'MNR.single_player_game.create_finish_and_post_stats.xml')
    if not os.path.isfile(path):
        print('not there (skipped)', path)
        return
    text = open(path, encoding='utf-8').read()
    old = '<param name="game_player_stats[ghost_car_data]" type="file" required="true" />'
    if old in text:
        open(path, 'w', encoding='utf-8', newline='').write(text.replace(old, old.replace('"true"', '"false"')))
        print('changed', path)
    else:
        print('ghost file not marked required (left as it is)', path)


def no_ghost_scores(game):
    path = os.path.join(game, 'Controllers', 'Common', 'GamesController.cs')
    raw = open(path, 'rb').read()
    nl = '\r\n' if b'\r\n' in raw else '\n'
    text = raw.decode('utf-8')
    if 'HasGhost' in text:
        print('already changed', path)
        return
    L = nl.join
    reps = [
        (L(['            if (session.IsMNR)',
            '            {',
            '                game_player_stats.ghost_car_data.OpenReadStream().CopyTo(GhostData);']),
         L(['            bool HasGhost = game_player_stats.ghost_car_data != null;   // (MNR PC: a single-player Hot Lap sends no ghost)',
            '            if (session.IsMNR && HasGhost)',
            '            {',
            '                game_player_stats.ghost_car_data.OpenReadStream().CopyTo(GhostData);'])),
        (L(['                if (SaveGhost)',
            '                    score.GhostCarDataMD5 = GhostDataMD5;']),
         L(['                if (SaveGhost && (HasGhost || !session.IsMNR))   // (no ghost sent: the player\'s ghost is left as it is)',
            '                    score.GhostCarDataMD5 = GhostDataMD5;'])),
        ('                    GhostCarDataMD5 = GhostDataMD5,',
         '                    GhostCarDataMD5 = session.IsMNR && !HasGhost ? null : GhostDataMD5,'),
        (L(['            if (session.IsMNR && SaveGhost)',
            '            {',
            '                GhostData.Position = 0;']),
         L(['            if (session.IsMNR && SaveGhost && HasGhost)',
            '            {',
            '                GhostData.Position = 0;'])),
    ]
    for old, new in reps:
        if text.count(old) != 1:
            sys.exit(f'{path}: a text to change is not there exactly once (a different PLGarage version?):\n{old}')
    for old, new in reps:
        text = text.replace(old, new)
    open(path, 'wb').write(text.encode('utf-8'))
    print('changed', path)


def hotlap_lookup(game):
    """A single-player Hot Lap on a track other than today's is stored as a Time Trial: that's decided before the
    player's score is looked up (stock PLGarage decides it only when adding a new score, so a second Hot Lap on that
    track looked on the Hot Lap board, found nothing, and added another Time Trial score for the same player)."""
    path = os.path.join(game, 'Controllers', 'Common', 'GamesController.cs')
    raw = open(path, 'rb').read()
    nl = '\r\n' if b'\r\n' in raw else '\n'
    text = raw.decode('utf-8')
    if 'before the score is looked up' in text:
        print('already changed (Hot Lap lookup)', path)
        return
    L = nl.join
    conv = L(['                if (session.IsMNR && game.game_type == GameType.ONLINE_HOT_SEAT_RACE && game.track_idx != hotlap.TrackId)',
              '                    game.game_type = GameType.ONLINE_TIME_TRIAL_RACE;', '', ''])
    at = L(['            if (!session.IsMNR)',
            '            {',
            '                score = database.Scores.FirstOrDefault(match => match.PlayerId == game.host_player_id'])
    new = L(['            // (MNR PC) a Hot Lap on a track other than today\'s is a Time Trial: before the score is looked up',
             '            if (session.IsMNR && game.game_type == GameType.ONLINE_HOT_SEAT_RACE && game.track_idx != hotlap.TrackId)',
             '                game.game_type = GameType.ONLINE_TIME_TRIAL_RACE;', at])
    for old in (conv, at):
        if text.count(old) != 1:
            sys.exit(f'{path}: a text to change is not there exactly once (a different PLGarage version?):\n{old}')
    text = text.replace(conv, '').replace(at, new)
    open(path, 'wb').write(text.encode('utf-8'))
    print('changed (Hot Lap lookup)', path)


def change(path, done, what, pairs):
    """Replaces each (old, new) text in path, each there exactly once; nothing if the text done is already in it."""
    raw = open(path, 'rb').read()
    nl = '\r\n' if b'\r\n' in raw else '\n'
    text = raw.decode('utf-8')
    if done in text:
        print(f'already changed ({what})', path)
        return
    for old, new in pairs:
        old, new = nl.join(old), nl.join(new)
        if text.count(old) != 1:
            sys.exit(f'{path}: a text to change is not there exactly once (a different PLGarage version?):\n{old}')
        text = text.replace(old, new)
    open(path, 'wb').write(text.encode('utf-8'))
    print(f'changed ({what})', path)


def hotlap_ghosts(game):
    """The ghost of a Hot Lap on a track other than today's: hotlap_lookup stores that lap as a Time Trial, ghost included."""
    load = '            var data = storage.LoadGhostCarData(gameType, Platform.PS3, track_id, player_id);'
    change(os.path.join(game, 'Controllers', 'Player', 'LeaderBoardController.cs'), 'its ghost too', 'Hot Lap ghosts', [
        ([load],
         [load,
          "            // (MNR PC) a Hot Lap on a track other than today's (the Community Hot Laps booth) is kept as a Time Trial, its ghost too",
          '            if (data == null && gameType == GameType.ONLINE_HOT_SEAT_RACE)',
          '                data = storage.LoadGhostCarData(GameType.ONLINE_TIME_TRIAL_RACE, Platform.PS3, track_id, player_id);'])])


def extreme_board(game):
    """Extreme Hot Laps: their own game type (see the top)."""
    change(os.path.join(game, 'Models', 'GameBrowser', 'GameType.cs'), 'HOT_LAP_EXTREME', 'Extreme Hot Laps', [
        (['        OVERALL_RACE', '    }'],
         ['        OVERALL_RACE,', '        HOT_LAP_EXTREME = 760   // (MNR PC) a Hot Lap in the PC version\'s fourth speed class', '    }'])])
    change(os.path.join(game, 'GameResources', 'MNR.single_player_game.create_finish_and_post_stats.xml'), 'HOT_LAP_EXTREME', 'Extreme Hot Laps', [
        (['options="OVERALL,RACE,BATTLE,BUBBLE_CHASE,'], ['options="OVERALL,HOT_LAP_EXTREME,RACE,BATTLE,BUBBLE_CHASE,'])])
    change(os.path.join(game, 'Controllers', 'Common', 'GamesController.cs'), 'HOT_LAP_EXTREME', 'Extreme Hot Laps', [
        (['            if (Track == null || user == null)', '            {', '                var errorResp = new Response<EmptyResponse>',
          '                {', '                    status = new ResponseStatus { id = -620, message = "No player creation exists for the given ID" },'],
         ['            if (Track == null || user == null',
          "                || (game.game_type == GameType.HOT_LAP_EXTREME && (!session.IsMNR || game.track_idx != hotlap?.TrackId)))   // (MNR PC) today's track only",
          '            {', '                var errorResp = new Response<EmptyResponse>',
          '                {', '                    status = new ResponseStatus { id = -620, message = "No player creation exists for the given ID" },'])])


def login(game):
    """New players' ids and missing or damaged tickets (see the top)."""
    parse = "            byte[] ticketData = Convert.FromBase64String(ticket.Trim('\\n').Trim('\\0'));"
    read = ['            try', '            {', '                NPTicket = Ticket.ReadFromBytes(ticketData);']
    change(os.path.join(game, 'Implementation', 'Common', 'Session.cs'), 'a missing or damaged ticket', 'sign-in', [
        ([parse],
         ['            byte[] ticketData;   // (MNR PC) read below: a missing or damaged ticket is refused like one that can\'t be parsed']),
        (read,
         read[:2] + ["                ticketData = Convert.FromBase64String((ticket ?? \"\").Trim('\\n').Trim('\\0'));"] + read[2:]),
        (['                    UserId = database.Users.Count(match => match.Username != "ufg") + 11,'],
         ['                    // (MNR PC) above every id in use: the count alone gives a taken one once a player was deleted',
          '                    UserId = Math.Max(database.Users.Count(match => match.Username != "ufg") + 11, (database.Users.Max(match => (int?)match.UserId) ?? 0) + 1),'])])


def road_trip(game):
    """Road Trip's tracks and landmarks (see the top)."""
    common = os.path.join(game, 'Implementation')
    change(os.path.join(common, 'Common', 'ContentUpdates.cs'), 'MnrPcRoadTrip', "Road Trip's tracks", [
        (['                .Where(match => match.Type == PlayerCreationType.TRACK && match.IsMNR && match.Platform == Platform.PS3)', '                .Take(5)'],
         ['                .Where(match => match.Type == PlayerCreationType.TRACK && match.IsMNR && match.Platform == Platform.PS3)', '                .Take(40)',
          '                .ToList().Where(match => !GameServer.Controllers.MnrPc.MnrPcRoadTrip.Needs(match.PlayerCreationId)).Take(5)   // MNR PC'])])
    looked = '            if (session.IsMNR && Creation.%s == PlayerCreationType.TRACK) MnrPcRoadTrip.Uploaded(%s.OpenReadStream());   // MNR PC'
    saved = '                storage.SavePlayerCreation(Creation.PlayerCreationId, PlayerCreation.data.OpenReadStream());'
    create = ['        public static string CreatePlayerCreation(Database database, IUGCStorage storage, SessionData session, PlayerCreation Creation)', '        {',
              '            var user = session.User;']
    change(os.path.join(common, 'Player_Creation', 'PlayerCreations.cs'), 'MnrPcRoadTrip', "Road Trip's tracks", [
        (['using GameServer.Models;'], ['using GameServer.Controllers.MnrPc;', 'using GameServer.Models;']),
        ([saved], [saved, looked % ('Type', 'Creation.PlayerCreationId, PlayerCreation.data')]),
        (create + ['            '],
         create + ['', "            // MNR PC: Road Trip's own tracks, and copies of them, are not shared",
          '            if (session.IsMNR && Creation.player_creation_type == PlayerCreationType.TRACK && MnrPcRoadTrip.IsTrack(Creation.parent_creation_id))',
          '                return new Response<EmptyResponse> { status = new ResponseStatus { id = -130, message = "The player doesn\'t exist" }, '
          'response = new EmptyResponse { } }.Serialize();', '']),
        (['                storage.SavePlayerCreation(id, data, preview);'],
         ['                storage.SavePlayerCreation(id, data, preview);', looked % ('player_creation_type', 'id, Creation.data')])])
    levels = '        private static readonly Dictionary<int, StoryLevelData> StoryLevels = new()'
    change(os.path.join(game, 'Utils', 'UserGeneratedContentUtils.cs'), 'static UserGeneratedContentUtils()', "Road Trip's tracks", [
        ([levels],
         ["        // MNR PC: Road Trip's thirty race tracks, for players who added their own Road Trip files: races there count like on the game's own tracks "
          "(the list has nine of them as the PS Vita's, and three of their numbers as LittleBigPlanet Karting levels)",
          '        static UserGeneratedContentUtils()', '        {', '            for (int id = 0x200; id <= 0x21D; id++)',
          '                StoryLevels[id] = new StoryLevelData { Name = $"Tour{(id - 0x200) / 5 + 1}Race{(id - 0x200) % 5 + 1}", RaceType = RaceType.RACE, '
          'ScoreboardMode = 1, Platform = Platform.PS3, IsMNR = true };', '        }', levels])])


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    data = sys.argv[1]
    src = sys.argv[2] if len(sys.argv) > 2 else os.path.expanduser('~/srv/PLGarage')
    game = os.path.join(src, 'GameServer')
    if not os.path.isdir(data):
        sys.exit(f'No folder {data}')
    if not os.path.isfile(os.path.join(game, 'GameServer.csproj')):
        sys.exit(f'{src} is not a PLGarage source folder (no GameServer/GameServer.csproj)')
    put(os.path.join(HERE, 'plgarage', 'MnrPcController.cs'), os.path.join(game, 'Controllers', 'MnrPc', 'MnrPcController.cs'))
    put(os.path.join(HERE, 'plgarage', 'MnrPcRoadTrip.cs'), os.path.join(game, 'Controllers', 'MnrPc', 'MnrPcRoadTrip.cs'))
    put(find(data, 'CREATIONKEYWORDTAGS.XML'), os.path.join(game, 'GameResources', 'mnrpc.tags.xml'))
    put(find(data, 'PROFANITYFILTER.XML'), os.path.join(game, 'GameResources', 'mnrpc.profanity.xml'))
    ghost_optional(game)
    no_ghost_scores(game)
    hotlap_lookup(game)
    hotlap_ghosts(game)
    extreme_board(game)
    login(game)
    road_trip(game)
    print('Done. Now rebuild PLGarage (see README.md, step 5).')


if __name__ == '__main__':
    main()
