# Builds SizeTiles.exe (64-bit) and SizeTiles-x86.exe (32-bit), and runs the tests of both.
$ErrorActionPreference = 'Stop'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio Build Tools with the C++ workload are required' }
Set-Location $PSScriptRoot
foreach ($t in @(@('vcvars64', 'build\x64', 'SizeTiles.exe'), @('vcvarsamd64_x86', 'build\x86', 'SizeTiles-x86.exe'))) {
    $vars, $dir, $exe = $t
    cmd /c "`"$vs\VC\Auxiliary\Build\$vars.bat`" >nul && cmake -S . -B $dir -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build $dir"
    if ($LASTEXITCODE) { throw "Build failed: $exe" }
    & ".\$dir\dvtests.exe"
    if ($LASTEXITCODE) { throw "Tests failed: $exe" }
    # A running exe cannot be overwritten, but it can be renamed.
    if (Test-Path $exe) { Move-Item $exe ".\build\prev-$(Get-Date -Format HHmmss)-$exe" -Force }
    Copy-Item ".\$dir\SizeTiles.exe" $exe
    '{0}: {1:N0} KB' -f $exe, ((Get-Item $exe).Length / 1KB)
}
