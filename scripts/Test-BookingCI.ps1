# Run from the candidate repository after dependencies have been prepared.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Root,[Parameter(Mandatory)][string]$BuildDirectory,
      [Parameter(Mandatory)][string]$VcpkgRoot,[Parameter(Mandatory)][string]$PythonExecutable,
      [string]$Installed,[string]$JsonPackage)
$ErrorActionPreference="Stop"
$src=Join-Path $Root 'RiviveShieldWorkspace'
$bundle=Join-Path $BuildDirectory 'bin'
$schema=Join-Path $Root 'docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/booking_proposed.sql'
$smoke=Join-Path $Root 'scripts/rs26-booking-runtime-smoke.py'
$web=Join-Path $src 'BookingWeb'
function Assert-RS26Command([string]$Name) {
    if ($LASTEXITCODE -ne 0){throw "$Name failed ($LASTEXITCODE)"}
}
if (!$Installed) {
    $checkout=(& git -C $VcpkgRoot rev-parse HEAD)
    Assert-RS26Command 'vcpkg checkout'
    $wanted=(Get-Content -LiteralPath (Join-Path $src 'vcpkg.json') -Raw | ConvertFrom-Json).'builtin-baseline'
    if ($checkout -cne $wanted) {throw 'Unexpected vcpkg revision'}
    $vswhere=Join-Path $([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs){throw 'MSVC missing'}
    & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
    if ($env:VSCMD_ARG_TGT_ARCH -notin @('x64','amd64')) {throw 'x64 dev shell required'}
    $env:PATH="$(Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin');$(Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja');$env:PATH"
    if (!(Test-Path -LiteralPath (Join-Path $VcpkgRoot 'vcpkg.exe'))) {
        & (Join-Path $VcpkgRoot 'bootstrap-vcpkg.bat') -disableMetrics
        Assert-RS26Command 'vcpkg'
    }
    Push-Location -LiteralPath $web
    try {
        & npm.cmd ci --ignore-scripts --no-audit --no-fund
        Assert-RS26Command 'locked web dependencies'
    } finally {Pop-Location}
    $extra=@("-DVCPKG_OVERLAY_TRIPLETS=$(Join-Path $Root 'ci/vcpkg-triplets')")
} else {
    $extra=@('-DVCPKG_MANIFEST_INSTALL=OFF',"-DVCPKG_INSTALLED_DIR=$Installed",'-DVCPKG_APPLOCAL_DEPS=OFF',"-Dnlohmann_json_DIR=$JsonPackage")
}
& cmake -S $src -B $BuildDirectory -G Ninja "-DCMAKE_BUILD_TYPE=Release" "-DCMAKE_TOOLCHAIN_FILE=$VcpkgRoot/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows -DRIVIVE_BUILD_APP=ON -DRIVIVE_RS20=ON -DBUILD_TESTING=ON @extra
Assert-RS26Command 'CMake'
& cmake --build $BuildDirectory --parallel 4 --target BookingBackend RiviveShield BookingHttpTests BookingSqliteIntegrationTests rs24_booking_tests rs14_view_checks
Assert-RS26Command 'x64 Release'
foreach($name in @('BookingBackend.exe','RiviveShield.exe','web/index.html','web/client.js','web/style.css')){
    $path=Join-Path $bundle $name
    if (!(Test-Path $path -PathType Leaf)){throw "Missing $name"}
    Write-Output "$name SHA256 $((Get-FileHash -LiteralPath $path).Hash)"
}
$only='^(RS08_booking_http|RS08_booking_sqlite_restart|RS24_booking_.*|RS24_sqlite_source_identity|rs20_react)$'
$inventory=& ctest --test-dir $BuildDirectory -C Release -R $only --show-only=json-v1 | ConvertFrom-Json
Assert-RS26Command 'CTest inventory'
if ($inventory.tests.Count -ne 19) {throw "Expected 19 tests, got $($inventory.tests.Count)"}
& ctest --test-dir $BuildDirectory -C Release -R $only --output-on-failure --no-tests=error --output-junit (Join-Path $BuildDirectory 'rs26.xml')
Assert-RS26Command 'CTest'
[xml]$xml=Get-Content -Raw -LiteralPath (Join-Path $BuildDirectory 'rs26.xml')
if ($xml.testsuite.testcase.Count -ne 19 -or $xml.SelectNodes('//testcase/failure | //testcase/skipped | //testcase/error').Count) {throw 'Missing or skipped test'}
& $PythonExecutable -B -I $smoke --backend (Join-Path $bundle 'BookingBackend.exe') --schema $schema
Assert-RS26Command 'Booking smoke'
Write-Output 'PASS RS26 booking tests and runtime smoke'

# Exercise the real wx controls separately from the 19 booking tests.
$viewReport=Join-Path $BuildDirectory 'rs12-view.xml'
& ctest --test-dir $BuildDirectory -C Release -R '^rs14_view_updates$' --verbose --no-tests=error --output-junit $viewReport
Assert-RS26Command 'RS12 desktop view'
[xml]$view=Get-Content -Raw -LiteralPath $viewReport
if ($view.SelectNodes('//testcase[@name="rs14_view_updates"]').Count -ne 1 -or
    $view.SelectNodes('//testcase/failure | //testcase/skipped | //testcase/error').Count) {
    throw 'Missing, failed or skipped desktop view test'
}
Write-Output 'PASS RS12 desktop diagnosis and recovery display'
