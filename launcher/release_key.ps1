# The key that signs releases (manifest.sig). The public launcher installs only what a signed manifest names (Updater.cs
# ReleaseKey), so whoever gets into the GitHub account still can't send players an update.
#   -New                 make the key (refuses when there is one)
#   -Public              print the public half, for Updater.cs
#   -Sign <file>         write <file>'s signature to <the same folder>\manifest.sig
#   -Backup <folder>     copy the key, readable, to a USB stick: WITHOUT IT NO LAUNCHER CAN EVER BE UPDATED AGAIN if this
#                        PC or its Windows account is lost. Keep the stick offline.
#   -Restore <file>      take the key from a backup
# The key file is encrypted for this Windows account (DPAPI) and stays outside the repository. Nothing here prints it.
param([switch]$New, [switch]$Public, [string]$Sign, [string]$Backup, [string]$Restore)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Security
$dir = Join-Path $env:USERPROFILE 'mnr-release-key'; $file = Join-Path $dir 'release.key'
function Save-Key([string]$xml) {
    New-Item -ItemType Directory -Force $dir | Out-Null
    [IO.File]::WriteAllBytes($file, [Security.Cryptography.ProtectedData]::Protect([Text.Encoding]::UTF8.GetBytes($xml), $null, 'CurrentUser'))
}
function Read-Key {
    if (-not (Test-Path $file)) { throw "There is no release key ($file). Restore it from the backup; only make a new one if no launcher checks signatures yet." }
    $r = New-Object Security.Cryptography.RSACng
    $r.FromXmlString([Text.Encoding]::UTF8.GetString([Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($file), $null, 'CurrentUser')))
    $r
}
if ($New) {
    if (Test-Path $file) { throw "There already is a release key: $file" }
    Save-Key (New-Object Security.Cryptography.RSACng 3072).ToXmlString($true); "made $file"
}
if ($Restore) {
    if (Test-Path $file) { throw "There already is a release key: $file" }
    $x = [IO.File]::ReadAllText($Restore); (New-Object Security.Cryptography.RSACng).FromXmlString($x); Save-Key $x; 'restored'
}
if ($Public) { [Convert]::ToBase64String((Read-Key).ExportParameters($false).Modulus) }
if ($Sign) {
    $s = (Read-Key).SignData([IO.File]::ReadAllBytes($Sign), [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pkcs1)
    [IO.File]::WriteAllText((Join-Path (Split-Path -Parent (Resolve-Path $Sign)) 'manifest.sig'), [Convert]::ToBase64String($s))
}
if ($Backup) {
    $t = Join-Path $Backup 'mnr-release-key-backup.xml'
    if (Test-Path $t) { throw "$t exists already" }
    [IO.File]::WriteAllText($t, (Read-Key).ToXmlString($true))
    [IO.File]::WriteAllText((Join-Path $dir 'backed_up.txt'), (Get-Date -Format o)); "wrote $t - keep it offline, and don't copy it anywhere else"
}
