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

foreach ($requiredFile in @($x86Dll, $x64Dll, $agentExe)) {
    if (-not (Test-Path $requiredFile)) {
        throw "Required build output is missing: $requiredFile"
    }
}

$dist = Join-Path $repoRoot "dist"
$stage = Join-Path $dist "stage"
if (Test-Path $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
$x64Stage = Join-Path $stage "x64"
$toolsStage = Join-Path $stage "tools"
New-Item -ItemType Directory -Force -Path $x64Stage, $toolsStage | Out-Null

# foobar2000 package convention: x86 DLL at the root, x64 DLL under x64/.
# The independent x64 agent is included as a payload for later controlled extraction.
Copy-Item -LiteralPath $x86Dll -Destination (Join-Path $stage "foo_crayonshell_windows_bridge.dll") -Force
Copy-Item -LiteralPath $x64Dll -Destination (Join-Path $x64Stage "foo_crayonshell_windows_bridge.dll") -Force
Copy-Item -LiteralPath $agentExe -Destination (Join-Path $toolsStage "CrayonShell.WindowsAgent.exe") -Force

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$packageName = "foo_crayonshell_windows_bridge-$version-x86-x64.fb2k-component"
$packagePath = Join-Path $dist $packageName
if (Test-Path $packagePath) {
    Remove-Item -LiteralPath $packagePath -Force
}
$zip = [System.IO.Compression.ZipFile]::Open(
    $packagePath,
    [System.IO.Compression.ZipArchiveMode]::Create
)
try {
    foreach ($entry in @(
        @{ Source = (Join-Path $stage "foo_crayonshell_windows_bridge.dll"); Name = "foo_crayonshell_windows_bridge.dll" },
        @{ Source = (Join-Path $x64Stage "foo_crayonshell_windows_bridge.dll"); Name = "x64/foo_crayonshell_windows_bridge.dll" },
        @{ Source = (Join-Path $toolsStage "CrayonShell.WindowsAgent.exe"); Name = "tools/CrayonShell.WindowsAgent.exe" }
    )) {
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

Write-Host "x86 DLL:  $x86Dll"
Write-Host "x64 DLL:  $x64Dll"
Write-Host "Agent:    $agentExe"
Write-Host "Package:  $packagePath"
Write-Host "SHA256:   $hash"
