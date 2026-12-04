# Builds a release download: dist\FrameGenEnhance-<version>-win64.zip (portable: unzip and run).
#   .\package.ps1
# Includes NVIDIA VFG when its runtime is in third_party\nvvfx\runtime (see docs/VFG.md) and AMD FSR
# when its DLLs are in third_party\fidelityfx\bin (tools\get_fidelityfx.ps1); without them the
# download has FrameGen's own engines only.
param([switch]$NoBuild)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
if (-not $NoBuild) { & "$root\build.ps1" }
$version = [regex]::Match((Get-Content -Raw "$root\CMakeLists.txt"), 'project\(FrameGenEnhance VERSION ([0-9.]+)').Groups[1].Value
$name = "FrameGenEnhance-$version"
$stage = "$root\dist\$name"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item "$root\build\FrameGenEnhance.exe", "$root\build\framegen-enhance-cli.exe" $stage
Copy-Item "$root\LICENSE" "$stage\LICENSE.txt"
Copy-Item "$root\THIRD_PARTY_NOTICES.txt" $stage
Copy-Item "$root\installer\README.txt" $stage

$parts = @()
$vfx = "$root\third_party\nvvfx\runtime"
if (Test-Path "$vfx\NVVideoEffects.dll") {
    Copy-Item -Recurse $vfx "$stage\nvidia-vfx"
    # NVIDIA's DLLs need the Visual C++ runtime; ship it app-local so no redistributable install is needed.
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $crt = Get-ChildItem "$vs\VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT" -Directory | Sort-Object FullName -Descending | Select-Object -First 1
    if (-not $crt) { throw 'Visual C++ runtime (VC\Redist) not found: NVIDIA VFG needs it.' }
    foreach ($f in 'msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll') { Copy-Item "$($crt.FullName)\$f" "$stage\nvidia-vfx\" }
    $parts += 'NVIDIA VFG'
}
$ffx = "$root\third_party\fidelityfx"
if (Test-Path "$ffx\bin\amd_fidelityfx_framegeneration_dx12.dll") {
    New-Item -ItemType Directory -Force "$stage\amd-fsr\licenses" | Out-Null
    Copy-Item "$ffx\bin\amd_fidelityfx_loader_dx12.dll", "$ffx\bin\amd_fidelityfx_framegeneration_dx12.dll" "$stage\amd-fsr\"
    Copy-Item "$ffx\license.md" "$stage\amd-fsr\licenses\AMD-FidelityFX-license.md"
    $parts += 'AMD FSR'
}

$zip = "$root\dist\$name-win64.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path $stage -DestinationPath $zip -CompressionLevel Optimal
$size = (Get-Item $zip).Length / 1MB
Write-Host ("Release: dist\{0}-win64.zip ({1:N0} MB), includes {2}" -f $name, $size, $(if ($parts) { $parts -join ' and ' } else { "FrameGen's own engines only" }))
