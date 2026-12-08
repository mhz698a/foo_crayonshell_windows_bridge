param(
    [Parameter(Mandatory = $true)]
    [string]$OutputPath
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
$messageSource = Join-Path $repoRoot "src\shared\event_messages.mc"
if (-not (Test-Path -LiteralPath $messageSource -PathType Leaf)) {
    throw "Event message source is missing: $messageSource"
}

$programFilesX86 = [Environment]::GetEnvironmentVariable("ProgramFiles(x86)")
$windowsKits = Join-Path $programFilesX86 "Windows Kits\10\bin"
$mcCandidate = Get-ChildItem -Path (Join-Path $windowsKits "*\x64\mc.exe") -File |
    Sort-Object FullName -Descending | Select-Object -First 1
if (-not $mcCandidate) { throw "mc.exe was not found in the Windows 10 SDK." }
$rcPath = Join-Path $mcCandidate.DirectoryName "rc.exe"
if (-not (Test-Path -LiteralPath $rcPath -PathType Leaf)) { throw "rc.exe was not found beside mc.exe: $rcPath" }

$vswhere = Join-Path $programFilesX86 "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) { throw "vswhere.exe was not found." }
$vsInstall = & $vswhere -latest -products "*" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $vsInstall) { throw "Visual Studio C++ x64 build tools were not found." }
$linkCandidates = Get-ChildItem -Path (Join-Path $vsInstall "VC\Tools\MSVC\*\bin\Hostx64\x64\link.exe") -File
$linkCandidate = $linkCandidates | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $linkCandidate) { throw "link.exe was not found in the Visual Studio C++ toolset." }

$resolvedOutput = [System.IO.Path]::GetFullPath((Join-Path $repoRoot $OutputPath))
$outputDirectory = Split-Path -Parent $resolvedOutput
New-Item -ItemType Directory -Force -Path $outputDirectory | Out-Null
$workDirectory = Join-Path $repoRoot "bin\event-messages"
if (Test-Path -LiteralPath $workDirectory) { Remove-Item -LiteralPath $workDirectory -Recurse -Force }
New-Item -ItemType Directory -Force -Path $workDirectory | Out-Null

Push-Location $workDirectory
try {
    & $mcCandidate.FullName -U -h $workDirectory -r $workDirectory $messageSource
    if ($LASTEXITCODE -ne 0) { throw "mc.exe failed with exit code $LASTEXITCODE" }
    $resourceScript = Join-Path $workDirectory "event_messages.rc"
    if (-not (Test-Path -LiteralPath $resourceScript -PathType Leaf)) { throw "mc.exe did not produce event_messages.rc" }
    $resourceFile = Join-Path $workDirectory "event_messages.res"
    & $rcPath /nologo /fo $resourceFile $resourceScript
    if ($LASTEXITCODE -ne 0) { throw "rc.exe failed with exit code $LASTEXITCODE" }
    & $linkCandidate.FullName /nologo /DLL /NOENTRY /MACHINE:X64 "/OUT:$resolvedOutput" $resourceFile
    if ($LASTEXITCODE -ne 0) { throw "link.exe failed with exit code $LASTEXITCODE" }
}
finally { Pop-Location }

if (-not (Test-Path -LiteralPath $resolvedOutput -PathType Leaf)) {
    throw "Event message resource DLL was not created: $resolvedOutput"
}
Write-Host "Event message resource: $resolvedOutput"
