[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$VcpkgRoot,
    [Parameter(Mandatory)][string]$BuildDirectory,
    [string]$PythonExecutable = 'python'
)
$ErrorActionPreference = 'Stop'
$src = Join-Path (Split-Path -Parent $PSScriptRoot) 'RiviveShieldWorkspace'
$baseline = (Get-Content -LiteralPath (Join-Path $src 'vcpkg.json') -Raw | ConvertFrom-Json).'builtin-baseline'
$actual = (& git -C $VcpkgRoot rev-parse HEAD)
if ($LASTEXITCODE -ne 0 -or $actual -cne $baseline -or (& git -C $VcpkgRoot status --porcelain --untracked-files=no)) {
    throw 'vcpkg checkout must be clean and match the manifest baseline.'
}
$vswhere = Join-Path $([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio C++ x64 toolchain required.' }
& (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
if ($env:VSCMD_ARG_TGT_ARCH -notin @('x64', 'amd64') -or $env:VSCMD_ARG_HOST_ARCH -notin @('x64', 'amd64')) { throw 'Refusing a non-x64 MSVC environment.' }
$vsCmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$env:PATH = "$(Join-Path $vsCmake 'CMake\bin');$(Join-Path $vsCmake 'Ninja');$env:PATH"
if (-not (Test-Path -LiteralPath (Join-Path $VcpkgRoot 'vcpkg.exe'))) {
    & (Join-Path $VcpkgRoot 'bootstrap-vcpkg.bat') -disableMetrics
    if ($LASTEXITCODE -ne 0) { throw 'vcpkg bootstrap failed.' }
}
$triplets = Join-Path (Split-Path -Parent $PSScriptRoot) 'ci/vcpkg-triplets'
cmake -S $src -B $BuildDirectory -G Ninja "-DVCPKG_OVERLAY_TRIPLETS=$triplets" '-DCMAKE_BUILD_TYPE=Release' '-DBUILD_TESTING=ON' '-DVCPKG_TARGET_TRIPLET=x64-windows' "-DCMAKE_TOOLCHAIN_FILE=$(Join-Path $VcpkgRoot 'scripts/buildsystems/vcpkg.cmake')"
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed.' }
cmake --build $BuildDirectory --parallel 8
if ($LASTEXITCODE -ne 0) { throw 'Application build failed.' }
$backend = Join-Path $BuildDirectory 'BookingBackend\BookingBackend.exe'
$desktop = Join-Path $BuildDirectory 'RiviveShield\RiviveShield.exe'
foreach ($binary in @($backend,$desktop)) {
    if (-not (Test-Path -LiteralPath $binary -PathType Leaf)) { throw "Missing application: $binary" }
}
ctest --test-dir $BuildDirectory -C Release --output-on-failure --no-tests=error
if ($LASTEXITCODE -ne 0) { throw 'CTest failed.' }
$repo = Split-Path -Parent $PSScriptRoot
$schema = Join-Path $repo 'docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/booking_proposed.sql'
& $PythonExecutable (Join-Path $PSScriptRoot 'rs26-booking-runtime-smoke.py') --backend $backend --schema $schema
if ($LASTEXITCODE -ne 0) { throw 'Booking localhost restart smoke failed.' }
