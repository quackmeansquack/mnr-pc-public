using System.Diagnostics;
using System.IO.Compression;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;
using Plat = MNRLauncher.Core.Platform.Platform;

namespace MNRLauncher.Core;

// Ported from the WPF Updater (PORTING_LAUNCHER.md 3.8). Platform-specific parts: the GitHub token through
// Platform.Current.Secrets, the config folder through Paths.ConfigDir, free space through FreeBytes, the "stay inside the
// install" check through the platform's path comparison; the manifest's "launchers" map and the packs' "platforms"; the
// Linux launcher is a .tar.gz whose binary replaces the running one; Restart without a UI framework.

/// <summary>
/// Installs and updates the whole build (game, native exe, launcher) from GitHub Releases of a private repository.
///
/// Each release carries manifest.json: the files of the install grouped into "packs" (zip assets of at most ~1.9 GB,
/// GitHub's limit is 2 GB), with every file's size and SHA-256, and the release each pack lives in (unchanged packs
/// stay in the release that first uploaded them). The launcher compares the manifest with the disk and downloads only
/// the packs holding missing or changed files, one at a time (temporary space: one pack). The launcher itself is the
/// "launchers" entry of this platform (older manifests: the "launcher" entry, Windows only): a newer one is swapped in
/// and restarted. On Linux the asset is a .tar.gz (launcher, .desktop file, icon); only its binary replaces the running one. Published by launcher/publish_public.py.
///
/// Access: a GitHub token with read access to the repository (fine-grained, "Contents: read-only"), kept with the
/// repository name in github.json in the launcher's config folder (Paths.ConfigDir: %APPDATA%\MNRLauncher, ~/.config/MNRLauncher),
/// encrypted by the platform's secret store (DPAPI on Windows, a key file on Linux).
/// </summary>
public static class Updater
{
    /// <summary>A single file entry in the manifest: path, size, and SHA-256 checksum.</summary>
    public sealed class FileEntry
    {
        [JsonPropertyName("path")] public string Path { get; set; } = "";
        [JsonPropertyName("size")] public long Size { get; set; }
        [JsonPropertyName("sha256")] public string Sha256 { get; set; } = "";
    }
    /// <summary>A pack (zip asset) in the manifest: contains files, references a GitHub release, and has its own integrity hash.</summary>
    public sealed class Pack
    {
        [JsonPropertyName("name")] public string Name { get; set; } = "";
        [JsonPropertyName("release")] public string Release { get; set; } = "";
        [JsonPropertyName("asset")] public string Asset { get; set; } = "";
        [JsonPropertyName("size")] public long Size { get; set; }
        [JsonPropertyName("sha256")] public string Sha256 { get; set; } = "";
        [JsonPropertyName("files")] public List<FileEntry> Files { get; set; } = new();
        /// <summary>Runtime identifiers this pack is for ("win-x64", "linux-x64"); absent or empty: every platform.</summary>
        [JsonPropertyName("platforms")] public List<string>? Platforms { get; set; }
        /// <summary>Whether this pack is installed on the platform with the given runtime identifier.</summary>
        public bool AppliesTo(string rid) => Platforms == null || Platforms.Count == 0 || Platforms.Contains(rid, StringComparer.OrdinalIgnoreCase);
    }
    /// <summary>The launcher self-update entry in the manifest: references a release, asset, size, and SHA-256.</summary>
    public sealed class LauncherEntry
    {
        [JsonPropertyName("release")] public string Release { get; set; } = "";
        [JsonPropertyName("asset")] public string Asset { get; set; } = "";
        [JsonPropertyName("size")] public long Size { get; set; }
        /// <summary>SHA-256 of the asset as downloaded (for a .tar.gz: of the archive).</summary>
        [JsonPropertyName("sha256")] public string Sha256 { get; set; } = "";
        /// <summary>SHA-256 of the launcher executable inside a .tar.gz asset; what the running launcher is compared with.
        /// Absent for a plain executable asset (then <see cref="Sha256"/> is the executable's).</summary>
        [JsonPropertyName("exeSha256")] public string ExeSha256 { get; set; } = "";
        /// <summary>The asset is a .tar.gz holding the launcher (Linux), not the executable itself.</summary>
        public bool IsArchive => Asset.EndsWith(".tar.gz", StringComparison.OrdinalIgnoreCase);
        /// <summary>SHA-256 of the executable this entry installs.</summary>
        public string BinarySha256 => ExeSha256.Length > 0 ? ExeSha256 : Sha256;
    }
    /// <summary>The full manifest: release version, release notes, packs, and the launcher self-update entries.</summary>
    public sealed class Manifest
    {
        [JsonPropertyName("version")] public string Version { get; set; } = "";
        /// <summary>The start of the notes as plain text: launchers up to 2026.12.23 show only this, and only a few lines fit.</summary>
        [JsonPropertyName("notes")] public string Notes { get; set; } = "";
        /// <summary>All of the notes, in Markdown (ReleaseNotes); absent in manifests from before it.</summary>
        [JsonPropertyName("notesFull")] public string NotesFull { get; set; } = "";
        [JsonIgnore] public string AllNotes => NotesFull.Length > 0 ? NotesFull : Notes;
        [JsonPropertyName("packs")] public List<Pack> Packs { get; set; } = new();
        /// <summary>The Windows launcher (the only entry older launchers read).</summary>
        [JsonPropertyName("launcher")] public LauncherEntry? Launcher { get; set; }
        /// <summary>The launcher per runtime identifier ("win-x64", "linux-x64"); absent in manifests from before the Linux port.</summary>
        [JsonPropertyName("launchers")] public Dictionary<string, LauncherEntry>? Launchers { get; set; }
        /// <summary>The launcher entry for a platform: the "launchers" map, else (Windows only) the old "launcher" entry.</summary>
        public LauncherEntry? LauncherFor(string rid)
        {
            if (Launchers != null)
                foreach (var kv in Launchers)
                    if (string.Equals(kv.Key, rid, StringComparison.OrdinalIgnoreCase)) return kv.Value;
            return rid == WindowsRid ? Launcher : null;
        }
        /// <summary>The packs this platform installs (those without a "platforms" list are for every platform).</summary>
        public IEnumerable<Pack> PacksFor(string rid) => Packs.Where(p => p.AppliesTo(rid));
    }
    const string WindowsRid = "win-x64";

    // ---------------------------------------------------------------- account (per Windows user)
    /// <summary>GitHub repository access credentials: repository name, DPAPI-encrypted token, and readiness check.</summary>
    public sealed class Account
    {
        public string Repo { get; set; } = "";              // owner/name
        public string TokenProtected { get; set; } = "";    // ISecretStore: DPAPI base64 on Windows (as the WPF launcher wrote it), "lx1:..." on Linux
        [JsonIgnore] public string Token
        {
            get => Settings.Unprotect(TokenProtected);
            set => TokenProtected = Settings.Protect(value);
        }
#if PUBLIC_EDITION
        public bool Ready => Repo.Contains('/');   // (a public repository needs no token; one is used while it is private)
#else
        public bool Ready => Repo.Contains('/') && TokenProtected.Length > 0;
#endif
    }
    /// <summary>The per-user config directory for this launcher edition's GitHub account config (its own for the public edition:
    /// the private launcher on the same PC keeps its repository, token and folder): Paths.ConfigDir.</summary>
    public static string AppDataDir => Paths.ConfigDir;
    static string AccountFile => System.IO.Path.Combine(AppDataDir, "github.json");
    /// <summary>(public edition) the repository its releases come from: the PC runtime's source and the launcher.</summary>
    public const string PublicRepo = "quackmeansquack/mnr-pc-public";
    /// <summary>Loads the GitHub account config from disk, falling back to a blank Account if the file is missing or corrupt.</summary>
    public static Account LoadAccount()
    {
        Account a;
        try { a = File.Exists(AccountFile) ? JsonSerializer.Deserialize<Account>(File.ReadAllText(AccountFile)) ?? new Account() : new Account(); }
        catch (Exception) { a = new Account(); }
#if PUBLIC_EDITION
        a.Repo = PublicRepo;
#endif
        return a;
    }
    /// <summary>Saves the GitHub account config to disk with formatted JSON.</summary>
    public static void SaveAccount(Account a)
    {
        Directory.CreateDirectory(AppDataDir);
        File.WriteAllText(AccountFile, JsonSerializer.Serialize(a, new JsonSerializerOptions { WriteIndented = true }));
    }

    // ---------------------------------------------------------------- GitHub
    /// <summary>Creates an HttpClient configured for GitHub API access with the given token.</summary>
    static HttpClient Client(string token)
    {
        var h = new HttpClient(new HttpClientHandler { AllowAutoRedirect = true }) { Timeout = Timeout.InfiniteTimeSpan };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("MNRLauncher/1.0");
        if (token.Length > 0) h.DefaultRequestHeaders.Authorization = new AuthenticationHeaderValue("Bearer", token);
        h.DefaultRequestHeaders.Add("X-GitHub-Api-Version", "2022-11-28");
        return h;
    }

    /// <summary>A GitHub release asset (JSON DTO).</summary>
    sealed class GhAsset { [JsonPropertyName("id")] public long Id { get; set; } [JsonPropertyName("name")] public string Name { get; set; } = ""; [JsonPropertyName("size")] public long Size { get; set; } }
    /// <summary>A GitHub release with its assets (JSON DTO).</summary>
    sealed class GhRelease { [JsonPropertyName("tag_name")] public string Tag { get; set; } = ""; [JsonPropertyName("assets")] public List<GhAsset> Assets { get; set; } = new(); }

    /// <summary>Fetches a GitHub release by tag (or latest if tag is null) and parses it.</summary>
    static async Task<GhRelease> Release(HttpClient h, string repo, string? tag, CancellationToken ct)
    {
        var url = tag == null ? $"https://api.github.com/repos/{repo}/releases/latest" : $"https://api.github.com/repos/{repo}/releases/tags/{Uri.EscapeDataString(tag)}";
        using var r = await h.GetAsync(url, ct);
        if (r.StatusCode == System.Net.HttpStatusCode.NotFound)
            throw new IOException(tag == null ? $"No release found in {repo} (or the token can't see that repository)." : $"Release {tag} is missing from {repo}.");
        if (r.StatusCode == System.Net.HttpStatusCode.Unauthorized) throw new IOException("GitHub refused the token (expired or mistyped?).");
        r.EnsureSuccessStatusCode();
        return JsonSerializer.Deserialize<GhRelease>(await r.Content.ReadAsStringAsync(ct)) ?? throw new IOException("GitHub sent an empty release.");
    }

    /// <summary>Downloads a GitHub release asset to a file, verifying size if provided.</summary>
    static async Task Download(HttpClient h, string repo, long assetId, string to, long size, Action<long>? progress, CancellationToken ct)
    {
        var req = new HttpRequestMessage(HttpMethod.Get, $"https://api.github.com/repos/{repo}/releases/assets/{assetId}");
        req.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("application/octet-stream"));
        using var r = await h.SendAsync(req, HttpCompletionOption.ResponseHeadersRead, ct);
        r.EnsureSuccessStatusCode();
        await using var src = await r.Content.ReadAsStreamAsync(ct);
        await using var dst = File.Create(to);
        var buf = new byte[1 << 20]; long got = 0; int n;
        while ((n = await src.ReadAsync(buf, ct)) > 0) { await dst.WriteAsync(buf.AsMemory(0, n), ct); got += n; progress?.Invoke(got); }
        if (size > 0 && got != size) throw new IOException($"Download incomplete ({got} of {size} bytes).");
    }

    /// <summary>
    /// Fetches and parses the manifest.json from the latest release (or a specific tag) of the configured repository.
    /// Downloads the manifest asset to a temp file, parses it, then cleans up.
    /// </summary>
    public static async Task<Manifest> FetchManifest(Account a, CancellationToken ct = default)
    {
        using var h = Client(a.Token);
        var rel = await Release(h, a.Repo, null, ct);
        var asset = rel.Assets.FirstOrDefault(x => x.Name == "manifest.json") ?? throw new IOException($"Release {rel.Tag} has no manifest.json.");
        var tmp = System.IO.Path.GetTempFileName();
        try
        {
            await Download(h, a.Repo, asset.Id, tmp, asset.Size, null, ct);
            return JsonSerializer.Deserialize<Manifest>(await File.ReadAllTextAsync(tmp, ct)) ?? throw new IOException("Empty manifest.");
        }
        finally { File.Delete(tmp); }
    }

    // ---------------------------------------------------------------- comparing with the disk
    /// <summary>
    /// Caches file hashes keyed by path, size, and write time to avoid re-hashing large files on every update check.
    /// Persisted to disk as install_hashes.json in the launcher data directory.
    /// </summary>
    sealed class HashCache { public Dictionary<string, string> Entries { get; set; } = new(); }
    static string CacheFile(string root) => System.IO.Path.Combine(root, "launcher", "data", "install_hashes.json");
    static HashCache LoadCache(string root)
    {
        try { var f = CacheFile(root); if (File.Exists(f)) return JsonSerializer.Deserialize<HashCache>(File.ReadAllText(f)) ?? new(); } catch (Exception) { }
        return new HashCache();
    }
    static void SaveCache(string root, HashCache c)
    {
        Directory.CreateDirectory(System.IO.Path.GetDirectoryName(CacheFile(root))!);
        File.WriteAllText(CacheFile(root), JsonSerializer.Serialize(c));
    }
    /// <summary>Computes the SHA-256 hash of a file on disk.</summary>
    static string Sha256Of(string file)
    {
        using var s = File.OpenRead(file);
        return Convert.ToHexString(SHA256.HashData(s)).ToLowerInvariant();
    }
    /// <summary>
    /// Checks whether a file on disk matches the manifest entry, using the hash cache to avoid re-hashing.
    /// Returns false if the file is missing, has a different size, or has a different hash.
    /// </summary>
    static bool Matches(string root, FileEntry e, HashCache cache)
    {
        var full = System.IO.Path.Combine(root, e.Path.Replace('/', System.IO.Path.DirectorySeparatorChar));
        if (!PathCase.IsInside(full, root)) return false;   // (a manifest path outside the install: never read, never "matches")
        var fi = new FileInfo(full);
        if (!fi.Exists || fi.Length != e.Size) return false;
        var key = $"{e.Path}|{fi.Length}|{fi.LastWriteTimeUtc.Ticks}";
        if (!cache.Entries.TryGetValue(key, out var sha)) { sha = Sha256Of(full); cache.Entries[key] = sha; }
        return sha == e.Sha256;
    }

    /// <summary>
    /// Path to the file storing the last fully installed release version.
    /// The update notice at start compares releases, not files: files the game itself changes while playing aren't an update.
    /// </summary>
    static string InstalledFile(string root) => System.IO.Path.Combine(root, "launcher", "data", "installed_release.txt");
    /// <summary>Returns the version string of the last fully installed release, or null if none is recorded.</summary>
    public static string? InstalledRelease(string root)
    {
        try { var f = InstalledFile(root); return File.Exists(f) ? File.ReadAllText(f).Trim() : null; } catch (Exception) { return null; }
    }
    static void SetInstalledRelease(string root, string version)
    {
        try { Directory.CreateDirectory(System.IO.Path.GetDirectoryName(InstalledFile(root))!); File.WriteAllText(InstalledFile(root), version); } catch (Exception) { }
    }
    /// <summary>The running launcher can replace itself: it runs as the launcher's own file (not as "dotnet MNRLauncher.dll",
    /// whose process is dotnet itself, nor from the test project).</summary>
    static bool CanSelfUpdate =>
        Environment.ProcessPath is { } exe && string.Equals(System.IO.Path.GetFileName(exe), Plat.Current.LauncherFileName, StringComparison.OrdinalIgnoreCase);
    /// <summary>The running launcher differs from the release's launcher for this platform.</summary>
    public static bool LauncherOutdated(Manifest m) =>
        CanSelfUpdate && m.LauncherFor(Plat.Current.Rid) is { } l && l.BinarySha256.Length > 0 && LauncherOutdated(l, Sha256Of(Environment.ProcessPath!));
    /// <summary>Whether a launcher whose executable has the given SHA-256 is older than the manifest's entry.</summary>
    public static bool LauncherOutdated(LauncherEntry l, string runningSha256) =>
        l.BinarySha256.Length > 0 && !string.Equals(runningSha256, l.BinarySha256, StringComparison.OrdinalIgnoreCase);

    /// <summary>
    /// Represents the update plan: what packs need downloading and whether the launcher itself needs updating.
    /// </summary>
    public sealed record Plan(Manifest Manifest, List<Pack> Packs, bool LauncherUpdate)
    {
        /// <summary>Total bytes that need to be downloaded.</summary>
        public long DownloadBytes => Packs.Sum(p => p.Size);
        /// <summary>The launcher entry to install, or null when the launcher is current (or the release has none for this platform).</summary>
        public LauncherEntry? Launcher => LauncherUpdate ? Manifest.LauncherFor(Plat.Current.Rid) : null;
        /// <summary>Bytes of the launcher download (0 when the launcher is current): the pages add it to <see cref="DownloadBytes"/>.</summary>
        public long LauncherBytes => Launcher?.Size ?? 0;
        /// <summary>True if nothing needs to be downloaded and the launcher is not outdated.</summary>
        public bool UpToDate => Packs.Count == 0 && !LauncherUpdate;
    }

    /// <summary>
    /// Compares the manifest against the installed files to determine which packs need downloading
    /// (<paramref name="rid"/>: the platform to compare for, default this one).
    /// Uses the hash cache to speed up file verification. Returns an update plan with the packs to download.
    /// </summary>
    public static Plan Compare(string root, Manifest m, Action<string>? status = null, string? rid = null)
    {
        var cache = LoadCache(root);
        var need = new List<Pack>();
        var mine = m.PacksFor(rid ?? Plat.Current.Rid).ToList();   // (packs for another OS are neither checked nor downloaded)
        int i = 0;
        foreach (var p in mine)
        {
            status?.Invoke($"Checking installed files ({++i}/{mine.Count}: {p.Name})...");
            if (p.Files.Any(f => !Matches(root, f, cache))) need.Add(p);
        }
        SaveCache(root, cache);
        if (need.Count == 0) SetInstalledRelease(root, m.Version);
        return new Plan(m, need, LauncherOutdated(m));
    }

    /// <summary>
    /// Downloads and unpacks the packs listed in <paramref name="plan"/>, updating the launcher if needed.
    /// Verifies each downloaded pack's SHA-256 hash before unpacking. Progress callback reports (bytes done, bytes total, status text).
    /// </summary>
    public static async Task Apply(string root, Account a, Plan plan, Action<long, long, string> progress, CancellationToken ct = default)
    {
        using var h = Client(a.Token);
        var releases = new Dictionary<string, GhRelease>();
        async Task<GhAsset> AssetOf(string tag, string name)
        {
            if (!releases.TryGetValue(tag, out var rel)) releases[tag] = rel = await Release(h, a.Repo, tag, ct);
            return rel.Assets.FirstOrDefault(x => x.Name == name) ?? throw new IOException($"{name} is missing from release {tag}.");
        }
        var lentry = plan.Launcher;
        long total = plan.DownloadBytes + plan.LauncherBytes, done = 0;
        var tmpDir = System.IO.Path.Combine(root, "launcher", "data", "update_tmp");
        Directory.CreateDirectory(tmpDir);
        var free = Plat.Current.FreeBytes(root);
        long needSpace = plan.Packs.Sum(p => p.Files.Sum(f => f.Size)) + (plan.Packs.Count > 0 ? plan.Packs.Max(p => p.Size) : 0);
        if (free < needSpace) throw new IOException($"Not enough free space for {root}: {needSpace / 1e9:0.0} GB needed, {free / 1e9:0.0} GB free.");
        var cache = LoadCache(root);
        foreach (var p in plan.Packs)
        {
            var asset = await AssetOf(p.Release, p.Asset);
            var zip = System.IO.Path.Combine(tmpDir, SafeAssetName(p.Asset));
            long start = done;
            await Download(h, a.Repo, asset.Id, zip, p.Size, got => progress(start + got, total, $"Downloading {p.Name} ({got / 1e6:0} / {p.Size / 1e6:0} MB)"), ct);
            progress(start + p.Size, total, $"Checking {p.Name}...");
            if (!string.Equals(Sha256Of(zip), p.Sha256, StringComparison.OrdinalIgnoreCase)) { File.Delete(zip); throw new IOException($"{p.Asset} arrived damaged (checksum mismatch); try again."); }   // (a pack without a checksum isn't installed)
            progress(start + p.Size, total, $"Unpacking {p.Name}...");
            using (var za = ZipFile.OpenRead(zip))
                foreach (var e in za.Entries)
                {
                    if (e.FullName.EndsWith("/")) continue;
                    var dest = System.IO.Path.GetFullPath(System.IO.Path.Combine(root, e.FullName.Replace('/', System.IO.Path.DirectorySeparatorChar)));
                    if (!PathCase.IsInside(dest, root)) continue;   // stay inside the install
                    Directory.CreateDirectory(System.IO.Path.GetDirectoryName(dest)!);
                    e.ExtractToFile(dest, true);
                    var fe = p.Files.FirstOrDefault(f => f.Path == e.FullName);
                    if (fe != null) { var fi = new FileInfo(dest); cache.Entries[$"{fe.Path}|{fi.Length}|{fi.LastWriteTimeUtc.Ticks}"] = fe.Sha256; }
                }
            File.Delete(zip);
            SaveCache(root, cache);
            done = start + p.Size;
        }
        if (lentry != null)
        {
            var l = lentry;
            var asset = await AssetOf(l.Release, l.Asset);
            var exe = Environment.ProcessPath!;
            var fresh = exe + ".new";
            long start = done;
            string Label(long got) => $"Downloading the new launcher ({got / 1e6:0} / {l.Size / 1e6:0} MB)";
            try
            {
                if (l.IsArchive)
                {
                    // Linux: the tarball holds the launcher beside its .desktop file and icon; only the binary is taken from it
                    var tar = System.IO.Path.Combine(tmpDir, SafeAssetName(l.Asset));
                    await Download(h, a.Repo, asset.Id, tar, l.Size, got => progress(start + got, total, Label(got)), ct);
                    if (!string.Equals(Sha256Of(tar), l.Sha256, StringComparison.OrdinalIgnoreCase)) throw new IOException("The new launcher arrived damaged; try again.");
                    progress(start + l.Size, total, "Unpacking the new launcher...");
                    await ExtractLauncher(tar, Plat.Current.LauncherFileName, fresh, ct);
                }
                else await Download(h, a.Repo, asset.Id, fresh, l.Size, got => progress(start + got, total, Label(got)), ct);
                if (!string.Equals(Sha256Of(fresh), l.BinarySha256, StringComparison.OrdinalIgnoreCase)) throw new IOException("The new launcher arrived damaged; try again.");
            }
            catch (Exception) { try { File.Delete(fresh); } catch (Exception) { } throw; }
            Plat.Current.MakeExecutable(fresh);   // (Linux: a downloaded or extracted file isn't)
            launcherReady = true;   // put in place by Restart
        }
        try { Directory.Delete(tmpDir, true); } catch (Exception) { }
        SetInstalledRelease(root, plan.Manifest.Version);
        progress(total, total, "Up to date.");
    }

    /// <summary>A release asset's name as a file name in the download folder: the manifest names assets, and a name
    /// with a folder in it ("../x") would put the download (and its later delete) outside that folder.</summary>
    public static string SafeAssetName(string asset)
    {
        var n = asset.Replace('\\', '/');
        if (n.Length == 0 || n.Contains('/') || n is "." or ".." || n.IndexOfAny(System.IO.Path.GetInvalidFileNameChars()) >= 0)
            throw new IOException($"The release names an asset that isn't a plain file name: {asset}");
        return n;
    }

    /// <summary>
    /// Takes the launcher executable out of a .tar.gz (the entry named <paramref name="fileName"/>, at the top or inside one
    /// folder, or macOS's &lt;name&gt;.app/Contents/MacOS/&lt;fileName&gt;) and writes it to <paramref name="dest"/>. The archive's other files (.desktop file, icon, README) are left alone.
    /// </summary>
    public static async Task ExtractLauncher(string tarGz, string fileName, string dest, CancellationToken ct = default)
    {
        await using var fs = File.OpenRead(tarGz);
        await using var gz = new GZipStream(fs, CompressionMode.Decompress);
        await using var tar = new System.Formats.Tar.TarReader(gz);
        while (await tar.GetNextEntryAsync(copyData: false, ct) is { } e)
        {
            if (e.EntryType is not (System.Formats.Tar.TarEntryType.RegularFile or System.Formats.Tar.TarEntryType.V7RegularFile)) continue;
            var name = e.Name.Replace('\\', '/');
            if (name.StartsWith("./")) name = name[2..];
            if (name != fileName && !(name.EndsWith("/" + fileName, StringComparison.Ordinal) && name.Count(c => c == '/') == 1)
                && !name.EndsWith(".app/Contents/MacOS/" + fileName, StringComparison.Ordinal)) continue;   // (macOS: the executable inside MNRLauncher.app)
            if (e.DataStream == null) continue;
            await using (var o = File.Create(dest)) await e.DataStream.CopyToAsync(o, ct);
            return;
        }
        throw new IOException($"The launcher archive has no {fileName}.");
    }

    /// <summary>
    /// Puts <paramref name="fresh"/> in place of the launcher <paramref name="exe"/>, which moves aside to .old (deleted at
    /// the next start). <paramref name="fresh"/> itself stays: it is the running program (FinishUpdate). Needs write access to
    /// the launcher's folder only: no root. When it fails, the old launcher is back in its place.
    /// </summary>
    public static void SwapLauncher(string exe, string fresh)
    {
        var old = exe + ".old";
        if (File.Exists(old)) File.Delete(old);
        File.Move(exe, old);
        try { File.Copy(fresh, exe, true); Plat.Current.MakeExecutable(exe); }
        catch (Exception) { try { File.Move(old, exe, true); } catch (Exception) { } throw; }
    }

    /// <summary>The command line of a downloaded launcher that puts itself in place: --finish-update &lt;launcher file&gt; &lt;process id&gt;.</summary>
    public const string FinishArg = "--finish-update";
    /// <summary>Apply downloaded a new launcher (&lt;exe&gt;.new), which Restart puts in place.</summary>
    static bool launcherReady;

    /// <summary>
    /// Starts a new instance of the launcher. The app then shuts itself down (Avalonia:
    /// IClassicDesktopStyleApplicationLifetime.Shutdown()): Core has no UI to close. After a launcher update the downloaded
    /// one is started: it waits for this one to close, takes its place and starts from there (FinishUpdate). The running
    /// launcher must not replace its own file: .NET loads the parts of a single-file program from that file when they are first
    /// used, so everything not loaded yet would fail, and the launcher could close without starting again.
    /// </summary>
    public static void Restart()
    {
        var exe = Environment.ProcessPath!; var fresh = exe + ".new";
        if (launcherReady && File.Exists(fresh)) Launch(fresh, FinishArg, exe, Environment.ProcessId.ToString());
        else Launch(exe);
    }

    /// <summary>Starts a launcher file in its own folder.</summary>
    static void Launch(string file, params string[] args)
    {
        var psi = new ProcessStartInfo(file) { UseShellExecute = false, WorkingDirectory = System.IO.Path.GetDirectoryName(file)! };
        foreach (var a in args) psi.ArgumentList.Add(a);
        Process.Start(psi)?.Dispose();
    }

    /// <summary>--finish-update, in the downloaded launcher: waits for the old one to close, takes its place and starts from
    /// there. When its file can't be replaced (a virus scanner may hold it for a moment: tried for 20 seconds), the old launcher is
    /// started again, and offers the update again. (tests) MNR_FINISH_ARGS: arguments for the launcher started.</summary>
    public static int FinishUpdate(string exe, string oldProcess)
    {
        try { if (int.TryParse(oldProcess, out var pid)) using (var p = Process.GetProcessById(pid)) p.WaitForExit(30000); }
        catch (Exception) { }   // (closed already)
        int code = 1;
        for (int i = 0; i < 40 && code != 0; i++)
            try { SwapLauncher(exe, Environment.ProcessPath!); code = 0; }
            catch (Exception) { System.Threading.Thread.Sleep(500); }
        Launch(exe, (Environment.GetEnvironmentVariable("MNR_FINISH_ARGS") ?? "").Split(' ', StringSplitOptions.RemoveEmptyEntries));
        return code;
    }

    /// <summary>
    /// Deletes the launcher files left beside this one by an update (&lt;current exe&gt;.old, and .new, which may still be
    /// closing: tried for 10 seconds). Called on launcher start.
    /// </summary>
    public static void CleanUpOldLauncher()
    {
        var files = new[] { ".old", ".new" }.Select(s => Environment.ProcessPath + s).Where(File.Exists).ToList();
        if (files.Count == 0) return;
        System.Threading.Tasks.Task.Run(async () =>
        {
            for (int i = 0; i < 20 && files.Count > 0; i++)
            {
                if (i > 0) await System.Threading.Tasks.Task.Delay(500);
                files.RemoveAll(f => { try { File.Delete(f); return true; } catch (Exception) { return false; } });
            }
        });
    }
}
