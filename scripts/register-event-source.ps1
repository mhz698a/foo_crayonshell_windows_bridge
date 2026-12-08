param(
    [switch]$Unregister
)

#Requires -RunAsAdministrator
$ErrorActionPreference = "Stop"
$sourceName = "CrayonShell.WindowsBridge"
$registryPath = "HKLM:\SYSTEM\CurrentControlSet\Services\EventLog\Application\$sourceName"
$installDirectory = Join-Path $env:ProgramData "CrayonShell\WindowsBridge\EventMessages"
$messageFile = Join-Path $installDirectory "CrayonShell.WindowsEvents.dll"

if ($Unregister) {
    if (Test-Path -LiteralPath $registryPath) { Remove-Item -LiteralPath $registryPath -Recurse -Force }
    if (Test-Path -LiteralPath $messageFile) { Remove-Item -LiteralPath $messageFile -Force }
    if (Test-Path -LiteralPath $installDirectory) { Remove-Item -LiteralPath $installDirectory -Force -ErrorAction SilentlyContinue }
    Write-Host "Removed the CrayonShell Windows Bridge Event Log source."
    exit 0
}

$packageMessageFile = Join-Path $PSScriptRoot "CrayonShell.WindowsEvents.dll"
if (-not (Test-Path -LiteralPath $packageMessageFile -PathType Leaf)) {
    throw "Event message resource is missing: $packageMessageFile"
}
New-Item -ItemType Directory -Force -Path $installDirectory | Out-Null
Copy-Item -LiteralPath $packageMessageFile -Destination $messageFile -Force
New-Item -Path $registryPath -Force | Out-Null
New-ItemProperty -Path $registryPath -Name "EventMessageFile" -PropertyType ExpandString -Value $messageFile -Force | Out-Null
New-ItemProperty -Path $registryPath -Name "TypesSupported" -PropertyType DWord -Value 7 -Force | Out-Null
Write-Host "Registered '$sourceName' in Windows Logs > Application."
Write-Host "Event message resource: $messageFile"
