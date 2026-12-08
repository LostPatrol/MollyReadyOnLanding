# Author, cook, and verify the standalone Molly Ready on Landing Pak.
#Requires -Version 7.4
[CmdletBinding()]
param(
    [string]$EngineRoot = (Join-Path $env:ProgramFiles 'Epic Games/UE_4.27'),
    [string]$BuildRoot
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$root = Split-Path -Parent $PSScriptRoot
if (!$BuildRoot) { $BuildRoot = Join-Path $root 'agent/codex/Build' }
$source = Join-Path $root 'engine/FSD'
$engine = Join-Path $EngineRoot 'Engine'
$editor = Join-Path $engine 'Binaries/Win64/UE4Editor-Cmd.exe'
$unrealPak = Join-Path $engine 'Binaries/Win64/UnrealPak.exe'
$project = Join-Path $BuildRoot 'FSD.uproject'
$run = Join-Path $BuildRoot ('evidence-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$cooked = Join-Path $run 'Cooked'
$dist = Join-Path $root 'dist'
$null = New-Item -ItemType Directory -Path $BuildRoot,$run,$dist -Force
Copy-Item -LiteralPath (Join-Path $source 'FSD.uproject'),(Join-Path $source 'Source') -Destination $BuildRoot -Recurse -Force
Write-Host "Build evidence: $run"

# Preserve each commandlet log and surface the end of any failed stage.
function Invoke-BuildStage([string]$Tool, [string]$Name, [string[]]$Arguments) {
    $log = Join-Path $run "$Name.log"
    & $Tool @Arguments *> $log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $log -Tail 45 | Write-Host
        throw "$Name failed. See $log."
    }
}

Invoke-BuildStage (Join-Path $engine 'Build/BatchFiles/Build.bat') 'build' @(
    'FSDEditor', 'Win64', 'Development', "-Project=$project", '-WaitMutex', '-NoHotReloadFromIDE')
$common = @($project, '-unattended', '-nullrhi', '-nosplash', '-nosound', '-nocrashreports')
$authorLog = Join-Path $run 'author-editor.log'
Invoke-BuildStage $editor 'author' ($common + @('-run=MollyLandingAuthor', "-abslog=$authorLog"))
if (!(Select-String -LiteralPath $authorLog -SimpleMatch 'MOLLY_LANDING_GENERATED' -Quiet)) {
    throw "InitCave authoring did not finish. See $authorLog."
}

$cookLog = Join-Path $run 'cook-editor.log'
Invoke-BuildStage $editor 'cook' ($common + @('-run=Cook', '-TargetPlatform=WindowsNoEditor',
    "-CookDir=$BuildRoot/Content/MollyReadyOnLanding", "-OutputDir=$cooked", '-NoDefaultMaps',
    '-NoGameAlwaysCook', '-unversioned', "-abslog=$cookLog"))
$registry = Join-Path $run 'AssetRegistry.bin'
Invoke-BuildStage $editor 'registry' ($common + @('-run=MollyLandingAuthor',
    "-RegistryInput=$cooked/FSD/AssetRegistry.bin", "-RegistryOutput=$registry", "-abslog=$run/registry-editor.log"))

# Stage only InitCave and its registry. The game supplies every stock class.
$files = [ordered]@{'AssetRegistry.bin' = $registry}
foreach ($extension in 'uasset','uexp') {
    $entry = "Content/MollyReadyOnLanding/InitCave.$extension"
    $files[$entry] = Join-Path $cooked "FSD/$entry"
}
$response = Join-Path $run 'pak-response.txt'
$files.GetEnumerator() | ForEach-Object {
    if (!(Test-Path -LiteralPath $_.Value -PathType Leaf)) { throw "Missing cooked output $($_.Value)" }
    '"{0}" "../../../FSD/{1}"' -f $_.Value, $_.Key
} | Set-Content -LiteralPath $response -Encoding utf8NoBOM

$candidate = Join-Path $run 'MollyReadyOnLanding_P.pak'
Invoke-BuildStage $unrealPak 'pack' @($candidate, "-Create=$response", '-abslog=NUL')
Invoke-BuildStage $unrealPak 'verify' @($candidate, '-Verify', '-abslog=NUL')
Invoke-BuildStage $unrealPak 'list' @($candidate, '-List', '-abslog=NUL')
$listing = Get-Content -LiteralPath (Join-Path $run 'list.log') -Raw
$entries = @([regex]::Matches($listing, '"([^"\r\n]+)" offset: \d+, size: \d+ bytes') |
    ForEach-Object { $_.Groups[1].Value })
if ($listing -notmatch '(?m)\bMount point \.\./\.\./\.\./FSD/\r?$' -or
    (Compare-Object @($files.Keys) $entries -CaseSensitive) -or
    !(Select-String -LiteralPath (Join-Path $run 'verify.log') -SimpleMatch "healthy, $($files.Count) files checked." -Quiet)) {
    throw "Pak mount, entries, or integrity did not match the build. See $run."
}

Copy-Item -LiteralPath $candidate -Destination $dist -Force
Get-FileHash -LiteralPath (Join-Path $dist 'MollyReadyOnLanding_P.pak') -Algorithm SHA256
