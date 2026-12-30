<#
.SYNOPSIS
    Registers the .sluga file association in Windows 11 Explorer (current user, no admin required)
    so double-clicking any .sluga project opens it directly in Sluga DAW.
.EXAMPLE
    .\scripts\register-sluga-filetype.ps1 -ExePath ".\build-win\Sluga_artefacts\Release\Sluga.exe"
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$ExePath
)

$ErrorActionPreference = "Stop"
$resolvedExe = (Resolve-Path $ExePath).Path
$base = "HKCU:\Software\Classes"

New-Item -Path "$base\.sluga" -Force | Out-Null
Set-ItemProperty -Path "$base\.sluga" -Name "(Default)" -Value "SlugaDAW.Project"

New-Item -Path "$base\SlugaDAW.Project" -Force | Out-Null
Set-ItemProperty -Path "$base\SlugaDAW.Project" -Name "(Default)" -Value "Sluga DAW Project"

New-Item -Path "$base\SlugaDAW.Project\DefaultIcon" -Force | Out-Null
Set-ItemProperty -Path "$base\SlugaDAW.Project\DefaultIcon" -Name "(Default)" -Value "`"$resolvedExe`",0"

New-Item -Path "$base\SlugaDAW.Project\shell\open\command" -Force | Out-Null
Set-ItemProperty -Path "$base\SlugaDAW.Project\shell\open\command" -Name "(Default)" -Value "`"$resolvedExe`" `"%1`""

Write-Host "Registered .sluga file association for Windows 11 Explorer -> $resolvedExe" -ForegroundColor Green
