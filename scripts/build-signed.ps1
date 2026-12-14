[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)]
    [ValidatePattern('^[a-fA-F0-9]{40}$')]
    [string]$Thumbprint
)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $project 'bin/LanStream.exe'
$cert = Get-Item -LiteralPath "Cert:/CurrentUser/My/$Thumbprint"
if (!$cert.HasPrivateKey) { throw 'Signing key unavailable' }
& (Join-Path $PSScriptRoot 'build.bat')
if ($LASTEXITCODE -ne 0) { throw 'LanStream build failed' }
$result = Set-AuthenticodeSignature -FilePath $exe -Certificate $cert -HashAlgorithm SHA256
if ($result.Status -ne 'Valid') { throw $result.StatusMessage }
Get-FileHash -LiteralPath $exe -Algorithm SHA256
