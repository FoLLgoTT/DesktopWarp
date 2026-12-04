<#
.SYNOPSIS
Installs DesktopWarp with UIAccess, so the warp also covers the Start menu, search and the taskbar while the
Start menu is open.

.DESCRIPTION
Windows puts the Start menu, search and (while the Start menu is open) the taskbar into window bands above all
normal "always on top" windows. Only programs with UIAccess can create windows above them, and Windows only grants
UIAccess to programs that are
  1. signed with a certificate the computer trusts and
  2. located in a secure folder such as "C:\Program Files".

This script
  - creates a self-signed code signing certificate,
  - adds its public part to "Trusted Root Certification Authorities" and "Trusted Publishers" of the computer,
  - copies DesktopWarpUIA.exe as DesktopWarp.exe (plus the INI as template) to "C:\Program Files\DesktopWarp",
  - signs it, then deletes the private key, so nothing else can ever be signed with this certificate,
  - creates a Start menu shortcut.
A previous DesktopWarp certificate is replaced. Run the script again after every rebuild.

The installed copy reads and writes %APPDATA%\DesktopWarp\DesktopWarp.ini (Program Files is read-only); it is
created from the template on first start.

Requires administrator rights.

.PARAMETER Source
The UIAccess build (default: ..\build\DesktopWarpUIA.exe relative to this script).

.PARAMETER Destination
Installation folder, must be a secure folder (default: C:\Program Files\DesktopWarp).

.PARAMETER Uninstall
Removes the installation, the shortcut, the certificate and a "Start with Windows" entry pointing to the installed
copy. %APPDATA%\DesktopWarp is kept.
#>
#Requires -RunAsAdministrator
[CmdletBinding()]
param(
	[string]$Source,
	[string]$Destination,
	[switch]$Uninstall
)

$ErrorActionPreference = 'Stop'
# Windows PowerShell 5.1 leaves $PSScriptRoot empty in parameter defaults, so resolve the defaults here.
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Definition
if (-not $Source) { $Source = Join-Path $scriptDir '..\build\DesktopWarpUIA.exe' }
if (-not $Destination) { $Destination = Join-Path $env:ProgramFiles 'DesktopWarp' }
$certScript = Join-Path $scriptDir 'UIAccessCert.ps1'
$shortcut = Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\DesktopWarp.lnk'
$target = Join-Path $Destination 'DesktopWarp.exe'

function Assert-NotRunning {
	$running = Get-Process -Name DesktopWarp, DesktopWarpUIA -ErrorAction SilentlyContinue
	if ($running) {
		throw 'DesktopWarp is running. Quit it first (tray icon > Quit or Ctrl+Alt+Shift+Q).'
	}
}

function Invoke-CertScript {
	& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $certScript @args
	if ($LASTEXITCODE -ne 0) {
		throw "UIAccessCert.ps1 failed (exit code $LASTEXITCODE)."
	}
}

Assert-NotRunning

if ($Uninstall) {
	if (Test-Path $shortcut) { Remove-Item $shortcut }
	$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
	$entry = (Get-ItemProperty $run -Name DesktopWarp -ErrorAction SilentlyContinue).DesktopWarp
	if ($entry -and $entry -like "*$target*") {
		Remove-ItemProperty $run -Name DesktopWarp
		Write-Host 'Removed "Start with Windows" entry.'
	}
	if (Test-Path $Destination) { Remove-Item $Destination -Recurse }
	Invoke-CertScript -Remove
	Write-Host 'DesktopWarp (UIAccess) uninstalled.'
	return
}

if (-not (Test-Path $Source)) {
	throw "$Source not found. Build the project first (target DesktopWarpUIA)."
}
$Source = (Resolve-Path $Source).Path

New-Item -ItemType Directory -Force -Path $Destination | Out-Null
Copy-Item $Source $target -Force
$ini = Join-Path (Split-Path $Source) 'DesktopWarp.ini'
if (Test-Path $ini) {
	Copy-Item $ini (Join-Path $Destination 'DesktopWarp.ini') -Force
}

Invoke-CertScript -Sign $target

$shell = New-Object -ComObject WScript.Shell
$link = $shell.CreateShortcut($shortcut)
$link.TargetPath = $target
$link.WorkingDirectory = $Destination
$link.Description = 'Warps the desktop for curved screens'
$link.Save()

Write-Host "Installed and signed: $target"
Write-Host "Configuration: $env:APPDATA\DesktopWarp\DesktopWarp.ini (created on first start)"
Write-Host 'Start it via the Start menu shortcut, Explorer or ShellExecute; CreateProcess cannot start UIAccess programs.'
Write-Host 'To start it with Windows, tick "Start with Windows" in its tray menu.'
