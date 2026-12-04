namespace MNRLauncher.Core.Platform;

/// <summary>Encrypts the secrets kept in the launcher's JSON files (settings.json RpcnPasswordProtected and each saved
/// account's password; github.json TokenProtected). The stored form is a string so the JSON files keep their format.
///
/// Windows: DPAPI (CurrentUser), base64 - byte-for-byte what the WPF launcher wrote, so existing settings keep working.
/// Linux: AES-256-GCM with a random key in &lt;UserConfigDir&gt;/secret.key (mode 0600), stored as "lx1:" + base64.
/// Either way a value only opens for the same user on the same machine; one copied from the other OS (or another PC,
/// or a bug report) opens as "" and the player signs in again.</summary>
public interface ISecretStore
{
    /// <summary>The stored form of <paramref name="plain"/>; "" for null or "".</summary>
    string Protect(string? plain);

    /// <summary>The plain text of a stored value; "" for "", or when it can't be opened here (another user, PC or OS).</summary>
    string Unprotect(string? stored);
}
