# Creates the keys the update manifests are signed with (scripts/sign_update.py). The public halves go
# to rust_libs/updater/release_keys.txt; the first private key goes to publish.yml as UPDATE_SIGNING_KEY
# in the "signing" environment, the spare one never leaves the folder. Needs gh, signed in, and Git.
#
# Installed versions accept only these two keys. Back the folder up and keep it private. Run again, it
# uploads the key it finds.
param(
    [string]$Folder = (Join-Path $HOME 'jietuba-update-signing'),
    [string]$Repository = '1003129155/jietuba',
    [string]$PublicKeys = (Join-Path $PSScriptRoot '..\..\rust_libs\updater\release_keys.txt'),
    [switch]$NoUpload
)

$ErrorActionPreference = 'Stop'
# Git for Windows brings openssl, but not on PATH.
$openssl = (Get-Command openssl -ErrorAction SilentlyContinue).Source
if (-not $openssl) {
    $gitCore = git --exec-path
    if ($LASTEXITCODE) { throw 'Install Git for Windows first.' }
    $openssl = Join-Path $gitCore '..\..\bin\openssl.exe'
    if (-not (Test-Path -LiteralPath $openssl)) { throw "openssl is missing from $gitCore\..\..\bin" }
}

$keys = @('update-key.pem', 'spare-key.pem' | ForEach-Object { Join-Path $Folder $_ })
$missing = @($keys | Where-Object { -not (Test-Path -LiteralPath $_) })
$published = @([IO.File]::ReadAllLines((Resolve-Path -LiteralPath $PublicKeys).Path) | Where-Object { $_ -match '^[0-9a-f]{64}$' })
if ($missing) {
    if ($missing.Count -ne $keys.Count) { throw "$missing is missing. Restore the backup of $Folder." }
    if ($published) { throw "$PublicKeys already names keys. Restore the backup of $Folder; installed versions accept no others." }
    New-Item -ItemType Directory -Force -Path $Folder | Out-Null
    foreach ($key in $keys) {
        & $openssl genpkey -algorithm ed25519 -out $key
        if ($LASTEXITCODE) { throw "openssl could not create $key" }
        Write-Host "Created $key"
    }
}

# The raw public key is the end of its DER form.
$der = [IO.Path]::GetTempFileName()
try {
    $public = @(foreach ($key in $keys) {
        & $openssl pkey -in $key -pubout -outform DER -out $der
        if ($LASTEXITCODE) { throw "openssl could not read $key" }
        $bytes = [IO.File]::ReadAllBytes($der)
        [BitConverter]::ToString($bytes, $bytes.Length - 32).Replace('-', '').ToLowerInvariant()
    })
} finally {
    Remove-Item -LiteralPath $der
}
if (-not $published) {
    [IO.File]::AppendAllText((Resolve-Path -LiteralPath $PublicKeys).Path, ($public -join "`n") + "`n")
    Write-Host "Wrote the public keys to $PublicKeys"
} elseif (Compare-Object $published $public) {
    throw "$PublicKeys names other keys than $Folder. Nothing was uploaded."
}

if ($NoUpload) { return }
$OutputEncoding = [Text.Encoding]::ASCII
[IO.File]::ReadAllText($keys[0]) | gh secret set UPDATE_SIGNING_KEY --env signing -R $Repository
if ($LASTEXITCODE) { throw 'The key was not uploaded; run the script again.' }
Write-Host "Uploaded. Back up $Folder now: whoever has it can publish updates as jietuba, and without it installed versions stop updating."
