# Creates the certificate the macOS packages are signed with and hands it to macos_package.yml as the
# repository secrets MACOS_CERTIFICATE_P12 and MACOS_CERTIFICATE_PASSWORD. Needs gh, signed in.
#
# macOS ties the permissions a user grants to this certificate: every version has to be signed with
# the same one. Back the folder up and keep it private. Run again, it uploads the certificate it finds.
param(
    [string]$Folder = (Join-Path $HOME 'jietuba-macos-signing'),
    [string]$Repository = '1003129155/jietuba',
    [switch]$NoUpload
)

$ErrorActionPreference = 'Stop'
$p12 = Join-Path $Folder 'certificate.p12'
$passwordFile = Join-Path $Folder 'password.txt'

if (-not (Test-Path -LiteralPath $p12)) {
    if (-not $NoUpload) {
        $secrets = gh secret list -R $Repository
        if ($LASTEXITCODE) { throw 'gh cannot read the secrets of the repository.' }
        if ($secrets -match '^MACOS_CERTIFICATE_P12\s') {
            throw "$Repository already has a certificate. Restore the backup of $Folder; a new certificate takes the permissions away from every user."
        }
    }
    $key = [Security.Cryptography.RSA]::Create(3072)
    $request = New-Object Security.Cryptography.X509Certificates.CertificateRequest 'CN=jietuba macOS', $key, ([Security.Cryptography.HashAlgorithmName]::SHA256), ([Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $request.CertificateExtensions.Add((New-Object Security.Cryptography.X509Certificates.X509BasicConstraintsExtension $false, $false, 0, $true))
    $request.CertificateExtensions.Add((New-Object Security.Cryptography.X509Certificates.X509KeyUsageExtension 'DigitalSignature', $true))
    $codeSigning = New-Object Security.Cryptography.OidCollection
    [void]$codeSigning.Add((New-Object Security.Cryptography.Oid '1.3.6.1.5.5.7.3.3'))
    $request.CertificateExtensions.Add((New-Object Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension $codeSigning, $true))
    $now = [DateTimeOffset]::UtcNow
    $certificate = $request.CreateSelfSigned($now.AddDays(-1), $now.AddYears(20))

    $random = New-Object byte[] 24
    [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($random)
    $password = [BitConverter]::ToString($random).Replace('-', '').ToLowerInvariant()
    New-Item -ItemType Directory -Force -Path $Folder | Out-Null
    [IO.File]::WriteAllText($passwordFile, $password)
    [IO.File]::WriteAllBytes($p12, $certificate.Export('Pkcs12', $password))
    Write-Host "Created $p12"
    Write-Host "SHA-1 $($certificate.Thumbprint), valid until $($certificate.NotAfter.ToString('yyyy-MM-dd'))"
}

if ($NoUpload) { return }
$OutputEncoding = [Text.Encoding]::ASCII
[Convert]::ToBase64String([IO.File]::ReadAllBytes($p12)) | gh secret set MACOS_CERTIFICATE_P12 -R $Repository
if ($LASTEXITCODE) { throw 'The certificate was not uploaded; run the script again.' }
[IO.File]::ReadAllText($passwordFile).Trim() | gh secret set MACOS_CERTIFICATE_PASSWORD -R $Repository
if ($LASTEXITCODE) { throw 'The password was not uploaded; run the script again.' }
Write-Host "Uploaded. Back up $Folder now: whoever has it can sign as jietuba, and without it users have to grant every permission again."
