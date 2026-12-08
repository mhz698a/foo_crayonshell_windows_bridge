param(
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$version = (Get-Content (Join-Path $repoRoot "VERSION") -Raw).Trim()
if ($version -notmatch '^\d+\.\d+\.\d+$') {
    throw "VERSION must use semantic versioning (x.y.z). Found: $version"
}

$x86Dll = Join-Path $repoRoot "bin\$($Configuration)_Win32\foo_crayonshell_windows_bridge.dll"
$x64Dll = Join-Path $repoRoot "bin\$($Configuration)_x64\foo_crayonshell_windows_bridge.dll"
$agentExe = Join-Path $repoRoot "bin\agent\$($Configuration)_x64\CrayonShell.WindowsAgent.exe"
$tapDll = Join-Path $repoRoot "bin\agent\$($Configuration)_x64\CrayonShell.ExplorerTAP.dll"
$eventMessagesDll = Join-Path $repoRoot "bin\agent\$($Configuration)_x64\CrayonShell.WindowsEvents.dll"
$registerEventSourceScript = Join-Path $repoRoot "scripts\register-event-source.ps1"
$thirdParty = Join-Path $repoRoot "third_party\TranslucentTB-2026.4"
$tapLicense = Join-Path $thirdParty "LICENSE.md"
$tapNotice = Join-Path $thirdParty "NOTICE.md"

foreach ($requiredFile in @($x86Dll, $x64Dll, $agentExe, $tapDll, $eventMessagesDll, $registerEventSourceScript, $tapLicense, $tapNotice)) {
    if (-not (Test-Path -LiteralPath $requiredFile -PathType Leaf)) {
        throw "Required build output or third-party notice is missing: $requiredFile"
    }
}

$dist = Join-Path $repoRoot "dist"
$stage = Join-Path $dist "stage"
if (Test-Path -LiteralPath $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}

$x64Stage = Join-Path $stage "x64"
$toolsStage = Join-Path $stage "tools"
$x64ToolsStage = Join-Path $x64Stage "tools"
New-Item -ItemType Directory -Force -Path $x64Stage, $toolsStage, $x64ToolsStage | Out-Null

# foobar2000 resolves each component's adjacent tools/ directory independently.
# Duplicate the same x64 helper/TAP payload beside the root x86 and x64 DLLs.
Copy-Item -LiteralPath $x86Dll -Destination (Join-Path $stage "foo_crayonshell_windows_bridge.dll") -Force
Copy-Item -LiteralPath $x64Dll -Destination (Join-Path $x64Stage "foo_crayonshell_windows_bridge.dll") -Force

foreach ($toolsDirectory in @($toolsStage, $x64ToolsStage)) {
    Copy-Item -LiteralPath $agentExe -Destination (Join-Path $toolsDirectory "CrayonShell.WindowsAgent.exe") -Force
    Copy-Item -LiteralPath $tapDll -Destination (Join-Path $toolsDirectory "CrayonShell.ExplorerTAP.dll") -Force
    Copy-Item -LiteralPath $eventMessagesDll -Destination (Join-Path $toolsDirectory "CrayonShell.WindowsEvents.dll") -Force
    Copy-Item -LiteralPath $registerEventSourceScript -Destination (Join-Path $toolsDirectory "register-event-source.ps1") -Force
    Copy-Item -LiteralPath $tapLicense -Destination (Join-Path $toolsDirectory "TranslucentTB-2026.4-LICENSE.md") -Force
    Copy-Item -LiteralPath $tapNotice -Destination (Join-Path $toolsDirectory "TranslucentTB-2026.4-NOTICE.md") -Force
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$packageName = "foo_crayonshell_windows_bridge-$version-x86-x64.fb2k-component"
$packagePath = Join-Path $dist $packageName
if (Test-Path -LiteralPath $packagePath) {
    Remove-Item -LiteralPath $packagePath -Force
}

$zip = [System.IO.Compression.ZipFile]::Open(
    $packagePath,
    [System.IO.Compression.ZipArchiveMode]::Create
)

try {
    $entries = @(
        @{ Source = (Join-Path $stage "foo_crayonshell_windows_bridge.dll"); Name = "foo_crayonshell_windows_bridge.dll" },
        @{ Source = (Join-Path $x64Stage "foo_crayonshell_windows_bridge.dll"); Name = "x64/foo_crayonshell_windows_bridge.dll" },
        @{ Source = (Join-Path $toolsStage "CrayonShell.WindowsAgent.exe"); Name = "tools/CrayonShell.WindowsAgent.exe" },
        @{ Source = (Join-Path $toolsStage "CrayonShell.ExplorerTAP.dll"); Name = "tools/CrayonShell.ExplorerTAP.dll" },
        @{ Source = (Join-Path $toolsStage "CrayonShell.WindowsEvents.dll"); Name = "tools/CrayonShell.WindowsEvents.dll" },
        @{ Source = (Join-Path $toolsStage "register-event-source.ps1"); Name = "tools/register-event-source.ps1" },
        @{ Source = (Join-Path $toolsStage "TranslucentTB-2026.4-LICENSE.md"); Name = "tools/TranslucentTB-2026.4-LICENSE.md" },
        @{ Source = (Join-Path $toolsStage "TranslucentTB-2026.4-NOTICE.md"); Name = "tools/TranslucentTB-2026.4-NOTICE.md" },
        @{ Source = (Join-Path $x64ToolsStage "CrayonShell.WindowsAgent.exe"); Name = "x64/tools/CrayonShell.WindowsAgent.exe" },
        @{ Source = (Join-Path $x64ToolsStage "CrayonShell.ExplorerTAP.dll"); Name = "x64/tools/CrayonShell.ExplorerTAP.dll" },
        @{ Source = (Join-Path $x64ToolsStage "CrayonShell.WindowsEvents.dll"); Name = "x64/tools/CrayonShell.WindowsEvents.dll" },
        @{ Source = (Join-Path $x64ToolsStage "register-event-source.ps1"); Name = "x64/tools/register-event-source.ps1" },
        @{ Source = (Join-Path $x64ToolsStage "TranslucentTB-2026.4-LICENSE.md"); Name = "x64/tools/TranslucentTB-2026.4-LICENSE.md" },
        @{ Source = (Join-Path $x64ToolsStage "TranslucentTB-2026.4-NOTICE.md"); Name = "x64/tools/TranslucentTB-2026.4-NOTICE.md" }
    )

    foreach ($entry in $entries) {
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zip,
            $entry.Source,
            $entry.Name,
            [System.IO.Compression.CompressionLevel]::Optimal
        ) | Out-Null
    }
}
finally {
    $zip.Dispose()
}

$hash = (Get-FileHash -LiteralPath $packagePath -Algorithm SHA256).Hash.ToLowerInvariant()
$hashPath = "$packagePath.sha256"
"$hash  $packageName" | Set-Content -LiteralPath $hashPath -Encoding ascii

Write-Host "x86 DLL:    $x86Dll"
Write-Host "x64 DLL:    $x64Dll"
Write-Host "Agent:      $agentExe"
Write-Host "Explorer TAP: $tapDll"
Write-Host "Event messages: $eventMessagesDll"
Write-Host "Package:    $packagePath"
Write-Host "SHA256:     $hash"
