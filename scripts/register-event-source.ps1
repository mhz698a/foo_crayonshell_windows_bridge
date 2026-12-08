param(
    [switch]$Unregister
)

#Requires -RunAsAdministrator
$ErrorActionPreference = "Stop"
$sourceName = "CrayonShell.WindowsBridge"
$registryPath = "HKLM:\SYSTEM\CurrentControlSet\Services\EventLog\Application\$sourceName"
$installDirectory = Join-Path $env:ProgramData "CrayonShell.WindowsBridge.EventMessages"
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

# EventLog runs as LocalSystem and Event Viewer users need read access. Keep the
# message resource non-writable by standard users so its registered path cannot
# be replaced with an untrusted DLL.
$systemSid = [System.Security.Principal.SecurityIdentifier]::new("S-1-5-18")
$administratorsSid = [System.Security.Principal.SecurityIdentifier]::new("S-1-5-32-544")
$usersSid = [System.Security.Principal.SecurityIdentifier]::new("S-1-5-32-545")
$inheritance = [System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit
$allow = [System.Security.AccessControl.AccessControlType]::Allow
$directoryAcl = [System.Security.AccessControl.DirectorySecurity]::new()
$directoryAcl.SetAccessRuleProtection($true, $false)
$directoryAcl.SetOwner($administratorsSid)
$directoryAcl.AddAccessRule([System.Security.AccessControl.FileSystemAccessRule]::new(
    $systemSid, [System.Security.AccessControl.FileSystemRights]::FullControl,
    $inheritance, [System.Security.AccessControl.PropagationFlags]::None, $allow))
$directoryAcl.AddAccessRule([System.Security.AccessControl.FileSystemAccessRule]::new(
    $administratorsSid, [System.Security.AccessControl.FileSystemRights]::FullControl,
    $inheritance, [System.Security.AccessControl.PropagationFlags]::None, $allow))
$directoryAcl.AddAccessRule([System.Security.AccessControl.FileSystemAccessRule]::new(
    $usersSid, [System.Security.AccessControl.FileSystemRights]::ReadAndExecute,
    $inheritance, [System.Security.AccessControl.PropagationFlags]::None, $allow))
Set-Acl -LiteralPath $installDirectory -AclObject $directoryAcl

Copy-Item -LiteralPath $packageMessageFile -Destination $messageFile -Force
New-Item -Path $registryPath -Force | Out-Null
New-ItemProperty -Path $registryPath -Name "EventMessageFile" -PropertyType ExpandString -Value $messageFile -Force | Out-Null
New-ItemProperty -Path $registryPath -Name "TypesSupported" -PropertyType DWord -Value 7 -Force | Out-Null
Write-Host "Registered '$sourceName' in Windows Logs > Application."
Write-Host "Event message resource: $messageFile"
