<#
  Makes the key that signs DirDuo's Linux updates, on your own PC, and helps you hand it to GitHub.
  For whoever publishes DirDuo. Needs nothing installed; works in the PowerShell that comes with Windows.

  Whoever has this key can publish updates that Flatpak accepts as DirDuo. Lose it, and everyone has to
  install DirDuo again to get updates.
#>
param([string]$Folder = (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'DirDuo update key'), [switch]$NoGitHub)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Numerics
$file = Join-Path $Folder 'dirduo-update-key.gpg'

# Flatpak wants an OpenPGP key. This writes one: a public and secret RSA key, a name, and the key's own
# signature under that name (RFC 4880).
function U16([int]$n) { [byte[]](($n -shr 8), ($n -band 255)) }
function U32([long]$n) { [byte[]]((($n -shr 24) -band 255), (($n -shr 16) -band 255), (($n -shr 8) -band 255), ($n -band 255)) }
function Mpi([byte[]]$b) {
    $i = 0; while ($i -lt $b.Length - 1 -and $b[$i] -eq 0) { $i++ }
    $b = [byte[]]$b[$i..($b.Length - 1)]
    $bits = ($b.Length - 1) * 8; $top = [int]$b[0]; while ($top) { $bits++; $top = $top -shr 1 }
    [byte[]]((U16 $bits) + $b)
}
function Packet([int]$tag, [byte[]]$body) { [byte[]](@([byte](0xC0 -bor $tag), [byte]255) + (U32 $body.Length) + $body) }
function Sub([int]$type, [byte[]]$body) { [byte[]](@([byte]($body.Length + 1), [byte]$type) + $body) }
function ToBig([byte[]]$b) { $r = [byte[]]$b.Clone(); [Array]::Reverse($r); New-Object Numerics.BigInteger (, [byte[]]($r + [byte]0)) }
function FromBig($n) { $r = $n.ToByteArray(); [Array]::Reverse($r); $r }

if (Test-Path $file) {
    Write-Host "`nUsing the key you already have: $file" -ForegroundColor Yellow
    $key = [IO.File]::ReadAllBytes($file)
} else {
    New-Item -ItemType Directory -Force $Folder | Out-Null
    Write-Host "`nMaking the key. This takes a few seconds."
    $rsa = New-Object Security.Cryptography.RSACng 4096
    $k = $rsa.ExportParameters($true)
    $made = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    $public = [byte[]](@([byte]4) + (U32 $made) + [byte]1 + (Mpi $k.Modulus) + (Mpi $k.Exponent))
    # OpenPGP wants the smaller prime first, and that one's inverse.
    $p = ToBig $k.P; $q = ToBig $k.Q
    if ($p -gt $q) { $p, $q = $q, $p }
    $u = [Numerics.BigInteger]::ModPow($p, $q - 2, $q)
    $secret = [byte[]]((Mpi $k.D) + (Mpi (FromBig $p)) + (Mpi (FromBig $q)) + (Mpi (FromBig $u)))
    $sum = 0; foreach ($b in $secret) { $sum = ($sum + $b) -band 0xFFFF }
    $name = [Text.Encoding]::ASCII.GetBytes('DirDuo updates (MonroeWorld LLC)')

    $hashed = [byte[]]((@([byte]0x99) + (U16 $public.Length)) + $public)
    $print = [Security.Cryptography.SHA1]::Create().ComputeHash($hashed)
    $subs = [byte[]]((Sub 2 (U32 $made)) + (Sub 27 ([byte[]](, 3))) + (Sub 21 ([byte[]](10, 8))) + (Sub 33 ([byte[]](@([byte]4) + $print))))
    $head = [byte[]](@([byte]4, [byte]0x13, [byte]1, [byte]8) + (U16 $subs.Length) + $subs)
    $toSign = [byte[]]($hashed + [byte]0xB4 + (U32 $name.Length) + $name + $head + [byte]4 + [byte]255 + (U32 $head.Length))
    $digest = [Security.Cryptography.SHA256]::Create().ComputeHash($toSign)
    $sig = $rsa.SignHash($digest, [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $issuer = Sub 16 ([byte[]]$print[12..19])
    $signature = [byte[]]($head + (U16 $issuer.Length) + $issuer + $digest[0..1] + (Mpi $sig))

    $key = [byte[]]((Packet 5 ([byte[]]($public + [byte]0 + $secret + (U16 $sum)))) + (Packet 13 $name) + (Packet 2 $signature))
    [IO.File]::WriteAllBytes($file, $key)
    Write-Host "Saved in: $Folder" -ForegroundColor Green
}
if ($NoGitHub) { return }

Write-Host "`nStep 1 of 2: the key, as a GitHub secret" -ForegroundColor Cyan
Set-Clipboard 'DIRDUO_UPDATE_KEY'; Start-Process 'https://github.com/darkuni/dirduo/settings/secrets/actions/new'
Read-Host '  The NAME is on your clipboard. Paste it into Name, then press Enter here'
Set-Clipboard ([Convert]::ToBase64String($key))
Read-Host '  Now the SECRET is on your clipboard. Paste it into Secret, click Add secret, then press Enter here'
Set-Clipboard ' '

Write-Host "`nStep 2 of 2: the website updates come from" -ForegroundColor Cyan
Start-Process 'https://github.com/darkuni/dirduo/settings/pages'
Read-Host '  Under Build and deployment, set Source to GitHub Actions, then press Enter here'

Write-Host "`nDone. Now back up this folder in two other places, such as a USB stick and your password manager:" -ForegroundColor Green
Write-Host "  $Folder"
Start-Process explorer.exe "`"$Folder`""
