<#
.SYNOPSIS
Signs DesktopWarp.exe with a local, self-signed certificate so Windows grants it UIAccess, or removes that certificate.

.DESCRIPTION
-Sign <exe>
  Removes a previous DesktopWarp certificate, creates a new code signing certificate, trusts it on this computer
  ("Trusted Root Certification Authorities" and "Trusted Publishers"), signs the exe and deletes the private key, so
  nothing else can ever be signed with this certificate.
-Remove
  Removes the DesktopWarp certificate from all stores.

Used by the setup (installer\DesktopWarp.iss) and tools\Install-UIAccess.ps1. Requires administrator rights.
Exit code 0 = success.
#>
[CmdletBinding(DefaultParameterSetName = 'Sign')]
param(
	[Parameter(Mandatory, ParameterSetName = 'Sign')][string]$Sign,
	[Parameter(Mandatory, ParameterSetName = 'Remove')][switch]$Remove
)

$ErrorActionPreference = 'Stop'
$subject = 'CN=DesktopWarp UIAccess (local self-signed)'

function Remove-DesktopWarpCertificates {
	foreach ($store in 'Root', 'TrustedPublisher', 'My') {
		Get-ChildItem "Cert:\LocalMachine\$store" | Where-Object { $_.Subject -eq $subject } | ForEach-Object {
			Write-Host "Removing certificate $($_.Thumbprint) from LocalMachine\$store"
			if ($store -eq 'My') { Remove-Item $_.PSPath -DeleteKey } else { Remove-Item $_.PSPath }
		}
	}
}

try {
	Remove-DesktopWarpCertificates
	if ($Remove) {
		exit 0
	}

	$cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $subject -CertStoreLocation 'Cert:\LocalMachine\My' `
		-KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 -NotAfter (Get-Date).AddYears(20)
	try {
		$cer = Join-Path $env:TEMP "DesktopWarp-$($cert.Thumbprint).cer"
		Export-Certificate -Cert $cert -FilePath $cer | Out-Null
		try {
			Import-Certificate -FilePath $cer -CertStoreLocation 'Cert:\LocalMachine\Root' | Out-Null
			Import-Certificate -FilePath $cer -CertStoreLocation 'Cert:\LocalMachine\TrustedPublisher' | Out-Null
		}
		finally {
			Remove-Item $cer
		}
		Set-AuthenticodeSignature -FilePath $Sign -Certificate $cert -HashAlgorithm SHA256 | Out-Null
	}
	finally {
		Remove-Item $cert.PSPath -DeleteKey
	}

	$signature = Get-AuthenticodeSignature $Sign
	if ($signature.Status -ne 'Valid') {
		throw "Signature check failed: $($signature.Status) $($signature.StatusMessage)"
	}
	Write-Host "Signed: $Sign"
	exit 0
}
catch {
	Write-Error $_ -ErrorAction Continue
	exit 1
}
