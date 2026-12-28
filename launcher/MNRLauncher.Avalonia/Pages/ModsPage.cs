using Avalonia.Controls;
using MNRLauncher.Core;
using MNRLauncher.Core.Platform;

namespace MNRLauncher.Pages;

/// <summary>Mods page: cards for the mods, on or off, dragged into the order they load in. A mod that changes how the game
/// plays is left out while Play online is on (ModManager.ForPlay); its card says so.</summary>
public class ModsPage : CardPage
{
    const string OnGroup = "On, in load order", OffGroup = "Off";
    const string Looks = "looks", Gameplay = "gameplay";
    /// <summary>A mod with what the page shows about it, worked out while reading.</summary>
    sealed record Entry(Mod Mod, string? Reason, List<(Mod other, bool wins, int files)> Shared, long Bytes, DateTime When);

    protected override string Title => "Mods";
    protected override (string kind, string label)[] Kinds => [(Looks, "Looks only"), (Gameplay, "Changes gameplay")];
    protected override string[] Groups => [OnGroup, OffGroup];
    protected override bool HasSort => false;   // (the order is the load order)
    protected override string[] Takes => ["*.mnrmod", "*.zip", "*.pkg"];
    protected override string Empty => "No mods yet.\nDrop a .mnrmod file here, or make one with “New mod…”.";
    protected override string Note(IReadOnlyList<Card> l) => l.Count == 0 ? "Mods replace game files and change its data. Share one as a .mnrmod file."
        : "Drag the ones that are on to change their order: when two replace the same file, the one before wins."
          + (S.OnlineEnabled && l.Any(c => c.Kind == Gameplay && Of(c).Mod.Enabled) ? " Mods that change gameplay are left out while Play online is on, to keep races and the Hot Lap boards fair." : "");
    protected override string GroupNote(IReadOnlyList<Card> g) => g.Count.ToString();
    static Entry Of(Card c) => (Entry)c.Item;

    protected override void OnInitialized()
    {
        base.OnInitialized();
        if (added) return; added = true;
        AddButton("Open mods folder", () => { Directory.CreateDirectory(Paths.ModsDir); Platform.Current.OpenFolder(Paths.ModsDir); return Task.CompletedTask; });
        AddButton("New mod…", New);
        AddButton("Import…", async () => { var f = await Dialogs.OpenFiles("Import", [("ModNation mods", ["*.mnrmod", "*.zip", "*.pkg"])], multiple: true); if (f.Count > 0) await Import(f); });
    }
    bool added;

    protected override List<Card> Load(bool bin)
    {
        var mods = bin ? ModManager.Deleted() : ModManager.Scan(S);
        var on = mods.Where(m => m.Enabled).ToList(); var over = ModManager.Overlaps(on);
        bool online = S.OnlineEnabled;
        return mods.Select(m =>
        {
            var reason = m.GameplayReason; var shared = over.GetValueOrDefault(m.Id) ?? new();
            long bytes = 0; foreach (var f in Directory.EnumerateFiles(m.Folder, "*", PathCase.Any(true))) bytes += new FileInfo(f).Length;
            var e = new Entry(m, reason, shared, bytes, bin ? ModManager.DeletedOn(m) : Directory.GetLastWriteTime(m.Folder));
            bool leftOut = online && m.Enabled && reason != null;
            return new Card
            {
                Item = e, Key = m.Folder, Name = bin && string.IsNullOrWhiteSpace(m.Info.Name) ? m.Id[(m.Id.IndexOf(' ') + 1)..] : m.DisplayName, Kind = reason != null ? Gameplay : Looks, Picture = m.Preview, Cover = true,
                Sub = m.KindLabel + (string.IsNullOrWhiteSpace(m.Info.Author) ? "" : " · by " + m.Info.Author), Search = m.Info.Description + " " + m.Id,
                Group = m.Enabled ? OnGroup : OffGroup, Off = !bin && (!m.Enabled || leftOut), Number = !bin && m.Enabled ? (on.IndexOf(m) + 1).ToString() : null,
                Badge = bin ? null : leftOut ? "Off online" : !m.Enabled ? "Off" : shared.Count > 0 ? "Same files" : null, Caution = !leftOut && shared.Count > 0, Bytes = bytes, When = e.When,
            };
        }).ToList();
    }

    protected override (bool on, string text, Func<Task> flip)? Switch(Card c)
    {
        var e = Of(c);
        return (e.Mod.Enabled, !e.Mod.Enabled ? "Off: the game doesn't load it" : e.Reason != null && S.OnlineEnabled ? "On, but left out while Play online is on" : "On: loads with the game", () => Turn([c], !e.Mod.Enabled));
    }

    protected override string About(Card c) => Of(c).Mod.Info.Description;
    protected override IEnumerable<string> Warnings(Card c) => Bin ? [] : Of(c).Shared.Select(s => $"{(s.files == 1 ? "1 file is" : $"{s.files} files are")} also in “{s.other.DisplayName}”. {(s.wins ? "This mod's" : "Its")} {(s.files == 1 ? "version is" : "versions are")} used, as {(s.wins ? "this one" : "it")} comes first.");
    protected override IEnumerable<(string label, string value)> Facts(Card c)
    {
        var (m, reason, _, bytes, when) = Of(c);
        yield return ("Changes", reason == null ? "looks and sound only" : reason == "patches.txt" ? "gameplay (it patches the game's data)" : $"gameplay ({reason})");
        yield return ("Version", m.Info.Version);
        yield return ("Files", $"{m.FileCount} ({SizeText(bytes)})");
        if (Bin) yield return ("Deleted", when.ToString("yyyy-MM-dd HH:mm"));
    }

    protected override IEnumerable<CardAction> Actions(IReadOnlyList<Card> l)
    {
        if (Bin)
        {
            yield return new("Restore", async () => { await Do(() => { foreach (var c in l) ModManager.Restore(Of(c).Mod); }); Say($"{Named(l, "mods")} restored, turned off"); Refresh(); }, Main: true);
            yield return new("Delete for good", () => Forever(l), Danger: true);
            yield break;
        }
        if (l.Any(c => !Of(c).Mod.Enabled)) yield return new("Turn on", () => Turn(l, true));
        if (l.Any(c => Of(c).Mod.Enabled)) yield return new("Turn off", () => Turn(l, false));
        if (l.Count == 1 && Of(l[0]).Mod is { Enabled: true } m)
        {
            int i = S.EnabledMods.IndexOf(m.Id);
            if (i > 0) yield return new("Load earlier", () => Place(m.Id, i - 1), MenuOnly: true);
            if (i >= 0 && i < S.EnabledMods.Count - 1) yield return new("Load later", () => Place(m.Id, i + 1), MenuOnly: true);
        }
        yield return new("Export…", () => Export(l));
        if (l.Count == 1) yield return new("Show files", () => { Platform.Current.OpenFolder(Of(l[0]).Mod.Folder); return Task.CompletedTask; });
        yield return new("Delete", () => Delete(l), Danger: true);
    }

    static void SaveOrder(IEnumerable<string> ids) { S.EnabledMods = ids.ToList(); S.Save(); }

    Task Turn(IReadOnlyList<Card> l, bool on)
    {
        var before = S.EnabledMods.ToList();
        var ids = l.Select(c => Of(c).Mod.Id).ToList();
        SaveOrder(on ? before.Concat(ids.Except(before)) : before.Except(ids));   // (newly on ones load last)
        Say($"{Named(l, "mods")} turned {(on ? "on" : "off")}" + (GameRunner.IsRunning ? ", from the next start of the game" : ""), () => SaveOrder(before));
        Refresh(); return Task.CompletedTask;
    }

    Task Place(string id, int at) { var o = S.EnabledMods.Where(x => x != id).ToList(); o.Insert(Math.Clamp(at, 0, o.Count), id); SaveOrder(o); Refresh(); return Task.CompletedTask; }
    protected override bool CanMove(Card c) => !Bin && Of(c).Mod.Enabled;
    protected override void Moved(Card c, Card to, bool after)
    {
        var id = Of(c).Mod.Id; var o = S.EnabledMods.Where(x => x != id).ToList(); int i = o.IndexOf(Of(to).Mod.Id);
        if (i < 0) return;
        var before = S.EnabledMods.ToList();
        o.Insert(after ? i + 1 : i, id);
        if (o.SequenceEqual(before)) return;
        SaveOrder(o); Say($"{c.Name} now loads {(after ? "after" : "before")} {to.Name}", () => SaveOrder(before)); Refresh();
    }

    async Task Delete(IReadOnlyList<Card> l)
    {
        if (!await GameClosed()) return;
        var before = S.EnabledMods.ToList(); var ids = l.Select(c => Of(c).Mod.Id).ToList();
        try { await Do(() => { foreach (var c in l) ModManager.Delete(Of(c).Mod, S); }); } finally { S.Save(); }
        Say($"{Named(l, "mods")} moved to Recently deleted", () =>
        {
            foreach (var m in ModManager.Deleted().DistinctBy(m => m.Id[(m.Id.IndexOf(' ') + 1)..]).Where(m => ids.Contains(m.Id[(m.Id.IndexOf(' ') + 1)..]))) ModManager.Restore(m);
            SaveOrder(before);
        });
        Refresh();
    }

    async Task Forever(IReadOnlyList<Card> l)
    {
        if (!await Dialogs.ConfirmDanger($"Delete {(l.Count == 1 ? $"“{l[0].Name}”" : $"these {l.Count} mods")} for good? This can't be undone.", "Mods", "Delete for good")) return;
        await Do(() => { foreach (var c in l) ModManager.DeleteForGood(Of(c).Mod); });
        Say($"{Named(l, "mods")} deleted for good"); Refresh();
    }

    async Task Export(IReadOnlyList<Card> l)
    {
        if (l.Count == 1)
        {
            var file = await Dialogs.SaveFile("Export", ModManager.SafeName(l[0].Name) + ".mnrmod", [("ModNation mod", ["*.mnrmod"])]);
            if (file == null) return;
            await Do(() => ModManager.Export(Of(l[0]).Mod, file)); Say($"Saved {Path.GetFileName(file)}");
            return;
        }
        var dir = await Dialogs.OpenFolder($"Folder for {l.Count} .mnrmod files");
        if (dir == null) return;
        await Do(() => { foreach (var c in l) { var to = Path.Combine(dir, ModManager.SafeName(c.Name)); var f = to + ".mnrmod"; for (int i = 2; File.Exists(f); i++) f = $"{to} ({i}).mnrmod"; ModManager.Export(Of(c).Mod, f); } });
        Say($"Saved {l.Count} files in {Path.GetFileName(dir)}");
    }

    async Task New()
    {
        var name = await Dialogs.Ask("New mod", "Name of the mod:", "My mod");
        if (string.IsNullOrWhiteSpace(name)) return;
        var dir = ModManager.CreateEmpty(name, Accounts.ExportName(S));
        Refresh(); Platform.Current.OpenFolder(dir);
    }

    /// <summary>Imports .mnrmod and .zip files, and PS3 packages of game files (their USRDIR becomes the mod's files). They start turned off.</summary>
    protected override async Task Import(IReadOnlyList<string> files)
    {
        var done = new List<string>(); var notes = new List<string>(); bool failed = false;
        foreach (var f in files)
            try
            {
                if (!f.EndsWith(".pkg", StringComparison.OrdinalIgnoreCase)) { done.Add(Path.GetFileName(await Task.Run(() => ModManager.Import(f)))); continue; }
                var r = await Task.Run(() => PkgInstaller.ExtractMod(f, Paths.ModsDir)); done.Add(r.Name);
                if (r.Skipped.Count > 0) notes.Add($"{r.Name}: {r.Files} files imported. Left out:\n" + string.Join("\n", r.Skipped.Take(12)) + (r.Skipped.Count > 12 ? $"\n…and {r.Skipped.Count - 12} more" : ""));
            }
            catch (Exception ex) { failed = true; notes.Add($"{Path.GetFileName(f)}: {ex.Message}"); }
        if (done.Count > 0) Say($"{(done.Count == 1 ? done[0] : done.Count + " mods")} imported. Turn {(done.Count == 1 ? "it" : "them")} on to use {(done.Count == 1 ? "it" : "them")}.");
        Refresh();
        if (notes.Count > 0) await Dialogs.Message(string.Join("\n\n", notes), failed ? "Import failed" : "Imported", failed ? DialogIcon.Error : DialogIcon.Information);
    }
}
