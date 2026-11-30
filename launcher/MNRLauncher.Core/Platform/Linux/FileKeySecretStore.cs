using System.Runtime.Versioning;
using System.Security.Cryptography;
using System.Text;

namespace MNRLauncher.Core.Platform.Linux;

/// <summary>Linux secrets: AES-256-GCM with a random key kept in &lt;config dir&gt;/secret.key, readable by the user
/// only (0600). Stored values are "lx1:" + base64(nonce[12] | tag[16] | ciphertext).
///
/// What it protects against: the password showing in settings.json when the MNR folder (or a bug report, or a backup)
/// is shared or copied - the key stays in ~/.config. What it doesn't: another program running as the same user, which
/// could read the key (as it could ask DPAPI on Windows). A desktop keyring (libsecret) would add a login-password
/// lock but needs a running Secret Service, which not every Linux desktop (or a Steam Deck in game mode) has; this
/// store works everywhere, and a libsecret one can be added behind ISecretStore later.</summary>
[UnsupportedOSPlatform("windows")]
public sealed class FileKeySecretStore(Func<string> configDir) : ISecretStore
{
    const string Prefix = "lx1:";
    byte[]? key;
    readonly object gate = new();

    string KeyFile => Path.Combine(configDir(), "secret.key");

    public string Protect(string? plain)
    {
        if (string.IsNullOrEmpty(plain)) return "";
        var k = Key(create: true)!;
        var data = Encoding.UTF8.GetBytes(plain);
        var blob = new byte[12 + 16 + data.Length];
        var nonce = blob.AsSpan(0, 12); var tag = blob.AsSpan(12, 16); var ct = blob.AsSpan(28);
        RandomNumberGenerator.Fill(nonce);
        using (var aes = new AesGcm(k, 16)) aes.Encrypt(nonce, data, ct, tag);
        return Prefix + Convert.ToBase64String(blob);
    }

    public string Unprotect(string? stored)
    {
        if (string.IsNullOrEmpty(stored) || !stored.StartsWith(Prefix, StringComparison.Ordinal)) return "";   // (a Windows DPAPI value: can't be opened here)
        try
        {
            var blob = Convert.FromBase64String(stored[Prefix.Length..]);
            if (blob.Length < 28) return "";
            var k = Key(create: false);
            if (k == null) return "";
            var plain = new byte[blob.Length - 28];
            using (var aes = new AesGcm(k, 16)) aes.Decrypt(blob.AsSpan(0, 12), blob.AsSpan(28), blob.AsSpan(12, 16), plain);
            return Encoding.UTF8.GetString(plain);
        }
        catch (Exception e) when (e is FormatException or CryptographicException or IOException or UnauthorizedAccessException) { return ""; }
    }

    /// <summary>The key: read from the file, or (create) made and written with mode 0600 from the start.</summary>
    byte[]? Key(bool create)
    {
        lock (gate)
        {
            if (key != null) return key;
            var file = KeyFile;
            for (int attempt = 0; attempt < 2; attempt++)
            {
                if (File.Exists(file))
                {
                    var b = File.ReadAllBytes(file);
                    if (b.Length == 32) return key = b;
                    if (!create) return null;
                    File.Delete(file);   // damaged: the secrets made with it are lost either way
                }
                if (!create) return null;
                Directory.CreateDirectory(Path.GetDirectoryName(file)!);
                var fresh = RandomNumberGenerator.GetBytes(32);
                try
                {
                    using var fs = new FileStream(file, new FileStreamOptions
                    {
                        Mode = FileMode.CreateNew, Access = FileAccess.Write, Share = FileShare.None,
                        UnixCreateMode = UnixFileMode.UserRead | UnixFileMode.UserWrite,
                    });
                    fs.Write(fresh); fs.Flush(true);
                    return key = fresh;
                }
                catch (IOException) when (File.Exists(file)) { /* another launcher made it this instant: read that one */ }
            }
            throw new IOException($"Couldn't create the launcher's key file {file}.");
        }
    }
}
