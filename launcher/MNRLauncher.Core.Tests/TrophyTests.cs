using System.Buffers.Binary;
using System.Text;
using MNRLauncher.Core;

/// <summary>
/// Trophies (Core/Trophies.cs): a TRP pack built here (no game files needed), the trophies.json the game writes, and the
/// Achievements page's rows. MNR_TEST_TRP=&lt;TROPHY.TRP&gt; also reads a real pack (the player's own; never committed).
/// </summary>
sealed class TrophyTests(string tmp)
{
    public int Passed, Failed;
    void Check(bool ok, string what) { if (ok) Passed++; else { Failed++; Console.WriteLine("FAIL " + what); } }
    void Eq<T>(T got, T want, string what) => Check(EqualityComparer<T>.Default.Equals(got, want), $"{what}: got «{got}», want «{want}»");

    const string Sfm =
        "<!--Sce-Np-Trophy-Signature: 00-->\n<trophyconf version=\"1.1\">\n <npcommid>NPWR99999_00</npcommid>\n" +
        " <title-name>Test Racers™</title-name>\n <title-detail>Race &amp; Create</title-detail>\n" +
        " <trophy id=\"000\" hidden=\"no\" ttype=\"P\" pid=\"-1\">\n  <name>Legend</name>\n  <detail>Earn them all</detail>\n </trophy>\n" +
        " <trophy id=\"001\" hidden=\"no\" ttype=\"B\" pid=\"000\">\n  <name>Newcomer</name>\n  <detail>Finish a race</detail>\n </trophy>\n" +
        " <trophy id=\"002\" hidden=\"yes\" ttype=\"S\" pid=\"000\">\n  <name>Tour &lt;Winner&gt;</name>\n  <detail>Win the tour</detail>\n </trophy>\n" +
        " <trophy id=\"003\" hidden=\"no\" ttype=\"G\" pid=\"000\">\n  <name>Fill'er Up</name>\n  <detail>Fill your boost</detail>\n </trophy>\n" +
        "</trophyconf>\n";
    static readonly byte[] Png1 = [0x89, (byte)'P', (byte)'N', (byte)'G', 13, 10, 26, 10, 1, 2, 3];

    /// <summary>A TRP archive: header, 64-byte entries, files (each padded to 16 bytes).</summary>
    public static byte[] MakeTrp(params (string Name, byte[] Data)[] files)
    {
        int at = 0x40 + 64 * files.Length; at = (at + 15) & ~15;
        var offs = new List<int>();
        foreach (var f in files) { offs.Add(at); at = (at + f.Data.Length + 15) & ~15; }
        var b = new byte[at];
        BinaryPrimitives.WriteUInt32BigEndian(b, TrophyPack.Magic);
        BinaryPrimitives.WriteUInt32BigEndian(b.AsSpan(4), 1);
        BinaryPrimitives.WriteUInt64BigEndian(b.AsSpan(8), (ulong)b.Length);
        BinaryPrimitives.WriteUInt32BigEndian(b.AsSpan(16), (uint)files.Length);
        BinaryPrimitives.WriteUInt32BigEndian(b.AsSpan(20), 64);
        for (int i = 0; i < files.Length; i++)
        {
            var e = b.AsSpan(0x40 + 64 * i, 64);
            Encoding.ASCII.GetBytes(files[i].Name).CopyTo(e);
            BinaryPrimitives.WriteUInt64BigEndian(e[32..], (ulong)offs[i]);
            BinaryPrimitives.WriteUInt64BigEndian(e[40..], (ulong)files[i].Data.Length);
            files[i].Data.CopyTo(b.AsSpan(offs[i]));
        }
        return b;
    }

    public void RunAll()
    {
        PackTests();
        StateTests();
        RowTests();
        FindTests();
        RealPack();
    }

    TrophyPack TestPack() => TrophyPack.Parse(MakeTrp(("TROPCONF.SFM", Encoding.UTF8.GetBytes(Sfm)), ("TROP.SFM", Encoding.UTF8.GetBytes(Sfm)),
                                                       ("ICON0.PNG", Png1), ("TROP001.PNG", Png1)));

    void PackTests()
    {
        var p = TestPack();
        Eq(p.NpCommId, "NPWR99999_00", "trp: npcommid");
        Eq(p.Title, "Test Racers™", "trp: title in UTF-8");
        Eq(p.TitleDetail, "Race & Create", "trp: entities decoded");
        Eq(p.Trophies.Count, 4, "trp: trophy count");
        Eq(p.Trophies[0].Grade, 'P', "trp: platinum");
        Eq(p.Trophies[0].ParentId, -1, "trp: platinum has no parent");
        Eq(p.Trophies[1].Name, "Newcomer", "trp: name");
        Eq(p.Trophies[1].Detail, "Finish a race", "trp: detail");
        Eq(p.Trophies[2].Hidden, true, "trp: hidden");
        Eq(p.Trophies[2].Name, "Tour <Winner>", "trp: name entities");
        Eq(p.Trophies[2].GradeName, "Silver", "trp: grade name");
        Eq(p.Trophies[3].Name, "Fill'er Up", "trp: apostrophe kept");
        Check(p.Icon(1)?.SequenceEqual(Png1) == true, "trp: icon bytes");
        Eq(p.Icon(2), null, "trp: missing icon");
        Check(p.GameIcon != null, "trp: game icon");
        Eq(p.Entry("trop.sfm") != null, true, "trp: names case-insensitive");

        // only TROPCONF.SFM (no texts): ids and grades, placeholder names
        var conf = Sfm.Replace("<name>Newcomer</name>", "").Replace("<detail>Finish a race</detail>", "");
        var p2 = TrophyPack.Parse(MakeTrp(("TROPCONF.SFM", Encoding.UTF8.GetBytes(conf))));
        Eq(p2.Trophies.Count, 4, "trp: TROPCONF only");
        Eq(p2.Trophies[1].Name, "Trophy 1", "trp: placeholder name");
        var selfClosing = "<trophyconf><trophy id=\"000\" hidden=\"no\" ttype=\"P\" pid=\"-1\"/><trophy id=\"001\" hidden=\"no\" ttype=\"B\" pid=\"000\"/></trophyconf>";
        Eq(TrophyPack.Parse(MakeTrp(("TROPCONF.SFM", Encoding.UTF8.GetBytes(selfClosing)))).Trophies.Count, 2, "trp: self-closing entries");

        // not a pack / damaged entries
        bool threw = false; try { TrophyPack.Parse(new byte[100]); } catch (InvalidDataException) { threw = true; }
        Check(threw, "trp: bad magic throws");
        var bad = MakeTrp(("TROP.SFM", Encoding.UTF8.GetBytes(Sfm)));
        BinaryPrimitives.WriteUInt64BigEndian(bad.AsSpan(0x40 + 40), 1UL << 40);   // size past the end
        Eq(TrophyPack.Parse(bad).Trophies.Count, 0, "trp: an entry past the end is skipped");
    }

    void StateTests()
    {
        var j = "{\n  \"npcommid\": \"NPWR00300_00\",\n  \"unlocked\": [\n    {\"id\": 2, \"time\": 1765623600},\n    {\"id\": 11, \"time\": 1765627200}\n  ]\n}\n";
        var s = TrophyState.Parse(j);
        Eq(s.Count, 2, "json: two unlocks");
        Eq(s[2], DateTimeOffset.FromUnixTimeSeconds(1765623600), "json: time");
        Eq(TrophyState.Parse("{\"npcommid\": \"x\", \"unlocked\": []}").Count, 0, "json: none");
        Eq(TrophyState.Parse("not json").Count, 0, "json: garbage");
        Eq(TrophyState.Parse("{\"unlocked\": [{\"id\": 5}, {\"time\": 3}, 7]}").Count, 1, "json: missing time ok, missing id skipped");
        var dir = Path.Combine(tmp, "trophy-profile"); Directory.CreateDirectory(dir);
        var prof = new Profile { Name = "t", Folder = dir };
        Eq(TrophyState.PathFor(prof), Path.Combine(dir, "trophies.json"), "json: in the profile folder");
        Eq(TrophyState.Read(TrophyState.PathFor(prof)).Count, 0, "json: missing file");
        File.WriteAllText(TrophyState.PathFor(prof), j);
        Eq(TrophyState.Read(TrophyState.PathFor(prof)).Count, 2, "json: read file");
    }

    void RowTests()
    {
        var p = TestPack();
        var un = new Dictionary<int, DateTimeOffset> { [1] = DateTimeOffset.FromUnixTimeSeconds(100), [3] = DateTimeOffset.FromUnixTimeSeconds(200) };
        var rows = TrophyRow.Build(p, un);
        Eq(string.Join(",", rows.Select(r => r.Info.Id)), "3,1,0,2", "rows: unlocked newest first, then locked by id");
        var hidden = rows.First(r => r.Info.Id == 2);
        Eq(hidden.Name, "Hidden trophy", "rows: hidden and locked shows no name");
        Check(!hidden.Detail.Contains("tour"), "rows: hidden and locked shows no detail");
        Check(rows.First(r => r.Info.Id == 1).Status.StartsWith("Bronze  ·  unlocked "), "rows: status");
        Eq(TrophyRow.Summary(p, un), "2 of 4 trophies  ·  33%", "rows: summary (bronze 15 + gold 90 of 315)");
        un[2] = DateTimeOffset.FromUnixTimeSeconds(300);
        Eq(TrophyRow.Build(p, un).First(r => r.Info.Id == 2).Name, "Tour <Winner>", "rows: hidden shows once unlocked");
    }

    void FindTests()
    {
        var game = Path.Combine(tmp, "trophy-game", "PS3_GAME");
        Eq(TrophyPack.Find(game), null, "find: no TROPDIR");
        var f = Path.Combine(game, "TROPDIR", "NPWR99999_00", "TROPHY.TRP");
        Directory.CreateDirectory(Path.GetDirectoryName(f)!);
        File.WriteAllBytes(f, MakeTrp(("TROP.SFM", Encoding.UTF8.GetBytes(Sfm))));
        Check(TrophyPack.Find(game) is { } found && found.EndsWith("TROPHY.TRP"), "find: TROPDIR/<id>/TROPHY.TRP");
        Eq(TrophyPack.Load(TrophyPack.Find(game))?.Trophies.Count, 4, "find: load");
        File.WriteAllBytes(f, [1, 2, 3]);
        Eq(TrophyPack.Load(f), null, "find: a broken pack loads as null");
    }

    void RealPack()
    {
        var real = Environment.GetEnvironmentVariable("MNR_TEST_TRP");
        if (string.IsNullOrEmpty(real)) return;
        var p = TrophyPack.Load(real);
        Check(p != null && p.Trophies.Count > 0, $"real pack {real}: trophies");
        if (p == null) return;
        Check(p.Trophies.Count(t => t.Grade == 'P') <= 1, "real pack: at most one platinum");
        Check(p.Trophies.All(t => p.Icon(t.Id) != null), "real pack: every trophy has an icon");
        Console.WriteLine($"real pack: {p.NpCommId} {p.Title}, {p.Trophies.Count} trophies");
    }
}
