using Avalonia.Controls;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Pages;

/// <summary>What the two pages of creations share: cards for characters, karts and tracks.</summary>
public abstract class CreationCards : CardPage
{
    protected override (string kind, string label)[] Kinds => [("Character", "Characters"), ("Kart", "Karts"), ("Track", "Tracks")];
    protected static LibraryItem Item(Card c) => (LibraryItem)c.Item;
    protected static List<LibraryItem> Items(IEnumerable<Card> l) => l.Select(Item).ToList();

    protected static Card Make(LibraryItem c, string group) => new()
    {
        Item = c, Key = (c.Bin ?? "") + c.Key, Name = c.Name, Kind = c.Kind, Group = group, Picture = c.Picture, Cover = c.Kind == "Track", Off = !c.On && c.Bin == null,
        Sub = c.Kind + (c.Creator.Length > 0 && !c.Mine ? " · by " + c.Creator : c.Shared ? " · shared" : ""), Search = c.Creator + " " + c.Description,
        Badge = c.Bin != null ? null : c.Problems.Count > 0 ? "Problem" : c.On ? null : "Off", Bad = c.Problems.Count > 0, Bytes = c.Bytes, When = c.Bin != null ? c.Deleted : c.Modified,
    };

    protected override string About(Card c) => Item(c).Description;
    protected override IEnumerable<(string label, string value)> Facts(Card card)
    {
        var c = Item(card);
        if (c.Bin != null) yield return ("Deleted", c.Deleted.ToString("yyyy-MM-dd HH:mm"));
        yield return (c.Area == "CACHE" ? "Downloaded" : "Changed", c.Modified.ToString("yyyy-MM-dd"));
        yield return ("Size", SizeText(c.Bytes));
    }

    protected static Task Online(Card c) { MainWindow.Current?.FindOnline(c.Name); return Task.CompletedTask; }
}

/// <summary>Creations &gt; My creations: what the player made and what they installed, on or off.</summary>
public class CreationsPage(Action<int, int>? counted = null) : CreationCards
{
    const string ByMe = "Made by me", Installed = "Installed by me";
    bool deep; int racing;
    Button? check;

    protected override string Title => "My creations";
    protected override string[] Groups => [ByMe, Installed];
    protected override string[] Takes => ["*.mnrcreation"];
    protected override string Empty => "Nothing here yet.\nMake something in the Creation Station, or drop a .mnrcreation file here.";
    protected override (string label, Func<Card, bool> test)[] Shows => [("On and off", _ => true), ("Only on", c => !c.Off), ("Only off", c => c.Off), ("With problems", c => c.Bad)];
    protected override string GroupNote(IReadOnlyList<Card> g) { int off = g.Count(c => c.Off); return $"{g.Count - off} on" + (off > 0 ? $", {off} off" : ""); }

    protected override void OnInitialized()
    {
        base.OnInitialized();
        if (check != null) return;
        check = AddButton("Check for problems", Check);
        AddButton("Import…", async () => { var f = await Dialogs.OpenFiles("Import", [("ModNation creations", ["*.mnrcreation"])], multiple: true); if (f.Count > 0) await Import(f); });
        AddButton("Import Vita tracks\u2026", ImportVita);
    }

    /// <summary>The names the player's own creations carry.</summary>
    static List<string> Me() => S.Accounts.SelectMany(a => new[] { a.RpcnUser, a.PlayerName }).Append(S.PlayerName).Where(n => n.Trim().Length > 0).Distinct(StringComparer.OrdinalIgnoreCase).ToList();

    protected override List<Card> Load(bool bin)
    {
        if (bin) return CreationLibrary.Deleted().Select(c => Make(c, "")).ToList();
        var l = CreationLibrary.Scan(Me());
        if (deep) CreationLibrary.CheckContents(l);
        racing = CreationLibrary.FromRacing().Count;
        return l.Select(c => Make(c, c.Mine ? ByMe : Installed)).ToList();
    }
    protected override void Read_() { if (!Bin) counted?.Invoke(All.Count, racing); }

    protected override (bool on, string text, Func<Task> flip)? Switch(Card c) =>
        (Item(c).On, Item(c).On ? "On: shows in the game" : "Off: kept here, hidden in the game", () => Turn([c], !Item(c).On));
    protected override IEnumerable<string> Warnings(Card c) => Bin ? [] : Item(c).Problems;

    protected override IEnumerable<CardAction> Actions(IReadOnlyList<Card> l)
    {
        if (Bin)
        {
            yield return new("Restore", () => Restore(l), Main: true);
            yield return new("Delete for good", () => Forever(l), Danger: true);
            yield break;
        }
        var one = l.Count == 1 ? Item(l[0]) : null;
        if (one?.EditorTrack is { } track) yield return new(one.Area == "LOCAL" ? "Edit track" : "Edit a copy", () => { MainWindow.Current?.OpenTrackEditor(track); return Task.CompletedTask; }, Main: true);
        if (l.Any(c => c.Off)) yield return new("Turn on", () => Turn(l, true));
        if (l.Any(c => !c.Off)) yield return new("Turn off", () => Turn(l, false));
        yield return new("Export…", () => Export(l));
        if (one != null)
        {
            yield return new("Show files", () => { Platform.Current.RevealFile(one.Files[0]); return Task.CompletedTask; });
            if (one.Area == "DOWNLOAD") yield return new("Find online", () => Online(l[0]));
        }
        if (l.All(c => Item(c).Area == "LOCAL"))
        {
            bool mine = l.All(c => Item(c).Mine);
            yield return new(mine ? "Move to Installed by me" : "Move to Made by me", () => { CreationLibrary.SetMine(Items(l), !mine); Refresh(); return Task.CompletedTask; }, MenuOnly: true);
        }
        yield return new("Delete", () => Delete(l), Danger: true);
    }

    async Task Turn(IReadOnlyList<Card> l, bool on)
    {
        if (!await GameClosed()) return;
        var todo = Items(l).Where(c => c.On != on).ToList(); var keys = todo.Select(c => c.Key).ToHashSet();
        await Do(() => { foreach (var c in todo) CreationLibrary.SetOn(c, on); });
        Say($"{(todo.Count == 1 ? todo[0].Name : todo.Count + " creations")} turned {(on ? "on" : "off")}", () => { foreach (var c in CreationLibrary.Scan([]).Where(c => keys.Contains(c.Key))) CreationLibrary.SetOn(c, !on); });
        Refresh();
    }

    async Task Delete(IReadOnlyList<Card> l)
    {
        if (!await GameClosed()) return;
        var todo = Items(l); var keys = todo.ToDictionary(c => c.Key, c => c.On);
        await Do(() => { foreach (var c in todo) CreationLibrary.Delete(c); });
        Say($"{Named(l, "creations")} moved to Recently deleted", () =>
        {
            foreach (var c in CreationLibrary.Deleted().DistinctBy(c => c.Key).Where(c => keys.ContainsKey(c.Key))) CreationLibrary.Restore(c);
            foreach (var c in CreationLibrary.Scan([]).Where(c => keys.TryGetValue(c.Key, out var on) && !on)) CreationLibrary.SetOn(c, false);
        });
        Refresh();
    }

    async Task Restore(IReadOnlyList<Card> l)
    {
        if (!await GameClosed()) return;
        await Do(() => { foreach (var c in Items(l)) CreationLibrary.Restore(c); });
        Say($"{Named(l, "creations")} restored"); Refresh();
    }

    async Task Forever(IReadOnlyList<Card> l)
    {
        if (!await Dialogs.ConfirmDanger($"Delete {(l.Count == 1 ? $"“{l[0].Name}”" : $"these {l.Count} creations")} for good? This can't be undone.", "My creations", "Delete for good")) return;
        await Do(() => { foreach (var c in Items(l)) CreationLibrary.DeleteForGood(c); });
        Say($"{Named(l, "creations")} deleted for good"); Refresh();
    }

    /// <summary>One creation to a file, several into a folder.</summary>
    async Task Export(IReadOnlyList<Card> l)
    {
        var by = Accounts.ExportName(S);
        if (l.Count == 1)
        {
            var file = await Dialogs.SaveFile("Export", ModManager.SafeName(l[0].Name) + ".mnrcreation", [("ModNation creation", ["*.mnrcreation"])]);
            if (file == null) return;
            await Do(() => CreationLibrary.Export(Item(l[0]), file, by, Item(l[0]).Description));
            Say($"Saved {Path.GetFileName(file)}. Anyone can import it in their launcher.");
            return;
        }
        var dir = await Dialogs.OpenFolder($"Folder for {l.Count} .mnrcreation files");
        if (dir == null) return;
        await Do(() => { foreach (var c in Items(l)) { var to = Path.Combine(dir, ModManager.SafeName(c.Name)); var f = to + ".mnrcreation"; for (int i = 2; File.Exists(f); i++) f = $"{to} ({i}).mnrcreation"; CreationLibrary.Export(c, f, by, c.Description); } });
        Say($"Saved {l.Count} files in {Path.GetFileName(dir)}.");
    }

    /// <summary>Imports .mnrcreation files: the launcher's own, and those from the website.</summary>
    protected override async Task Import(IReadOnlyList<string> files)
    {
        if (!await GameClosed()) return;
        var done = new List<string>(); var failed = new List<string>();
        foreach (var f in files)
        {
            var name = Path.GetFileName(f);
            try
            {
                if (CreationDownload.IsWebFile(f)) { done.Add(await Task.Run(() => CreationDownload.InstallFile(f).name)); continue; }
                if (CreationStore.Collisions(f).Count > 0 && !await Dialogs.ConfirmDanger($"You already have the creation in {name}. Replace it with the one from the file?", "Import", "Replace")) continue;
                await Task.Run(() => CreationStore.Import(f));
                done.Add(Path.GetFileNameWithoutExtension(f));
            }
            catch (Exception ex) { failed.Add($"{name}: {ex.Message}"); }
        }
        if (done.Count > 0) Say(done.Count == 1 ? $"{done[0]} imported" : $"{done.Count} creations imported");
        Refresh();
        if (failed.Count > 0) await Dialogs.Message(string.Join("\n\n", failed.Take(8)) + (failed.Count > 8 ? $"\n\n…and {failed.Count - 8} more." : ""), "Import failed", DialogIcon.Error);
    }

    /// <summary>Adds the tracks the player made in Road Trip on the PS Vita, from a zip or a folder of its decrypted save.</summary>
    async Task ImportVita()
    {
        const string Title = "Import Vita tracks";
        if (!await GameClosed()) return;
        var zip = await Dialogs.OpenFiles("Your Road Trip save (zip)", [("Road Trip save (zip)", ["*.zip"])]);
        string? path = zip.Count > 0 ? zip[0] : null;
        if (path == null)
        {
            if (!await Dialogs.Confirm("No zip picked. Pick a folder instead? It can be the decrypted Road Trip save, or a folder with its .TRK and .CMD files.", Title)) return;
            path = await Dialogs.OpenFolder("The Road Trip save's folder");
        }
        if (string.IsNullOrEmpty(path)) return;
        VitaImport.Result r;
        try { var me = Accounts.ExportName(S); r = await Task.Run(() => VitaImport.Import(path, me)); }
        catch (Exception ex) when (ex is InvalidDataException or IOException or UnauthorizedAccessException) { await Dialogs.Message("Nothing was imported.\n\n" + ex.Message, Title, DialogIcon.Warning); return; }
        if (r.Added.Count > 0) Say(r.Added.Count == 1 ? $"{r.Added[0]} imported" : $"{r.Added.Count} tracks imported");
        Refresh();
        var more = new List<string>();
        if (r.Had.Count > 0) more.Add(r.Had.Count == 1 ? $"You already have {r.Had[0]}." : $"You already have {r.Had.Count} of these tracks.");
        if (r.Others > 0) more.Add($"{(r.Others == 1 ? "One track was" : r.Others + " tracks were")} made by other players and left out. Only your own can be imported.");
        if (r.Failed.Count > 0) more.Add("Not imported:\n" + string.Join("\n", r.Failed.Take(8)) + (r.Failed.Count > 8 ? $"\nand {r.Failed.Count - 8} more." : ""));
        if (more.Count > 0) await Dialogs.Message(string.Join("\n\n", more), Title, r.Failed.Count > 0 ? DialogIcon.Warning : DialogIcon.Information);
    }
    async Task Check()
    {
        check!.IsEnabled = false;
        try
        {
            deep = true;
            int fixedUp = await Task.Run(() => CreationInstaller.FixCutNames() + CreationInstaller.FixSmallThumbnails());
            Refresh(); await Reloaded;
            int bad = All.Count(c => c.Bad);
            Say($"Checked {All.Count} creations: " + (bad == 0 ? "everything is in order" : $"{bad} {(bad == 1 ? "has a problem" : "have problems")}") + (fixedUp > 0 ? $" ({fixedUp} repaired)" : ""));
            if (bad > 0) ShowOnly(3);
        }
        finally { check.IsEnabled = true; }
    }
}

/// <summary>Creations &gt; From racing online: what the game downloaded by itself, apart from what the player chose.</summary>
public class RacingPage(Action<int, int>? counted = null) : CreationCards
{
    const string Tracks = "Tracks from online races and Track Shuffle", Racers = "Other racers' karts and characters";
    int mine;
    Button? all;

    protected override string Title => "From racing online";
    protected override string[] Groups => [Tracks, Racers];
    protected override bool HasBin => false;
    protected override string DeleteLabel => "Clear";
    protected override string Empty => "Nothing here.\nWhat the game downloads by itself while you race online shows up here.";
    protected override string Note(IReadOnlyList<Card> l) => l.Count == 0 ? "" : $"The game saved these by itself while racing ({SizeText(l.Sum(c => c.Bytes))}). Clearing them is safe: it downloads them again when it needs them.";
    protected override string GroupNote(IReadOnlyList<Card> g) => g.Count.ToString();
    protected override string About(Card c) => "Keep installs it from the server and moves it to My creations, so you can use it yourself.";

    protected override void OnInitialized() { base.OnInitialized(); all ??= AddButton("Clear all", ClearAll, danger: true); }

    protected override List<Card> Load(bool bin) { mine = CreationLibrary.Scan([]).Count; return CreationLibrary.FromRacing().Select(c => Make(c, c.Kind == "Track" ? Tracks : Racers)).ToList(); }
    protected override void Read_() { all!.IsEnabled = All.Count > 0; counted?.Invoke(mine, All.Count); }

    protected override IEnumerable<CardAction> Actions(IReadOnlyList<Card> l)
    {
        yield return new("Keep", () => Keep(l), Main: true);
        yield return new("Clear", () => Clear(l), Danger: true);
        if (l.Count == 1) yield return new("Find online", () => Online(l[0]));
    }

    async Task Keep(IReadOnlyList<Card> l)
    {
        if (!await GameClosed()) return;
        var kept = new List<Card>(); var failed = new List<string>();
        foreach (var c in l)
            try { Say(l.Count == 1 ? $"Downloading {c.Name}…" : $"Downloading {kept.Count + failed.Count + 1} of {l.Count}…"); await CreationDownload.Install(S, (int)Item(c).Id); kept.Add(c); }
            catch (Exception ex) { failed.Add($"{c.Name}: {ex.Message}"); }
        if (kept.Count > 0)
        {   // it's one of the player's now; the game reads that copy
            await Do(() => { CreationLibrary.Clear(Items(kept)); CreationLibrary.ForgetCleared(); });
            Say($"{Named(kept, "creations")} kept: now in My creations, under Installed by me");
        }
        Refresh();
        if (failed.Count > 0) await Dialogs.Message("Couldn't keep:\n\n" + string.Join("\n", failed.Take(8)) + (failed.Count > 8 ? $"\n…and {failed.Count - 8} more." : ""), "From racing online", DialogIcon.Warning);
    }

    async Task Clear(IReadOnlyList<Card> l)
    {
        if (!await GameClosed()) return;
        await Do(() => CreationLibrary.Clear(Items(l)));
        Say($"{Named(l, "creations")} cleared", CreationLibrary.UndoClear); Refresh();
    }
    Task ClearAll() => All.Count == 0 ? Task.CompletedTask : Clear(All);
}
