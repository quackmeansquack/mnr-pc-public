using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using System.Text;

namespace MNRLauncher.Core.Platform.Windows;

/// <summary>DPAPI (CurrentUser), base64: the same bytes ProtectedData.Protect(data, null, CurrentUser) gives, which is
/// what the WPF launcher stored in settings.json and github.json - so existing passwords and tokens keep working.
/// Called through crypt32 directly so Core needs no package (System.Security.Cryptography.ProtectedData would do the
/// same and is an alternative if this ever misbehaves).</summary>
[SupportedOSPlatform("windows")]
public sealed partial class DpapiSecretStore : ISecretStore
{
    [StructLayout(LayoutKind.Sequential)]
    struct DataBlob { public int cbData; public nint pbData; }

    const int CRYPTPROTECT_UI_FORBIDDEN = 0x1;

    [LibraryImport("crypt32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool CryptProtectData(ref DataBlob pDataIn, nint szDataDescr, nint pOptionalEntropy, nint pvReserved, nint pPromptStruct, int dwFlags, out DataBlob pDataOut);

    [LibraryImport("crypt32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool CryptUnprotectData(ref DataBlob pDataIn, nint ppszDataDescr, nint pOptionalEntropy, nint pvReserved, nint pPromptStruct, int dwFlags, out DataBlob pDataOut);

    [LibraryImport("kernel32.dll")]
    private static partial nint LocalFree(nint hMem);

    public string Protect(string? plain) => string.IsNullOrEmpty(plain) ? "" : Convert.ToBase64String(Run(Encoding.UTF8.GetBytes(plain), protect: true) ?? throw new InvalidOperationException("Windows couldn't encrypt the secret (DPAPI)."));

    public string Unprotect(string? stored)
    {
        if (string.IsNullOrEmpty(stored)) return "";
        try { return Run(Convert.FromBase64String(stored), protect: false) is byte[] b ? Encoding.UTF8.GetString(b) : ""; }
        catch (FormatException) { return ""; }   // (a Linux "lx1:" value, or damaged)
    }

    static unsafe byte[]? Run(byte[] data, bool protect)
    {
        fixed (byte* p = data)
        {
            var input = new DataBlob { cbData = data.Length, pbData = (nint)p };
            bool ok = protect
                ? CryptProtectData(ref input, 0, 0, 0, 0, CRYPTPROTECT_UI_FORBIDDEN, out var output)
                : CryptUnprotectData(ref input, 0, 0, 0, 0, CRYPTPROTECT_UI_FORBIDDEN, out output);
            if (!ok) return null;
            try
            {
                var result = new byte[output.cbData];
                Marshal.Copy(output.pbData, result, 0, output.cbData);
                return result;
            }
            finally { LocalFree(output.pbData); }
        }
    }
}
