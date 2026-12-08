[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$VcpkgRoot,
    [Parameter(Mandatory)][string]$BuildDirectory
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
cmake -S $src -B $BuildDirectory -G Ninja '-DCMAKE_BUILD_TYPE=Release' '-DVCPKG_TARGET_TRIPLET=x64-windows' "-DCMAKE_TOOLCHAIN_FILE=$(Join-Path $VcpkgRoot 'scripts/buildsystems/vcpkg.cmake')"
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed.' }
cmake --build $BuildDirectory --target BookingBackend RiviveShield
if ($LASTEXITCODE -ne 0) { throw 'Application build failed.' }
$backend = Join-Path $BuildDirectory 'BookingBackend\BookingBackend.exe'
$desktop = Join-Path $BuildDirectory 'RiviveShield\RiviveShield.exe'
foreach ($binary in @($backend,$desktop)) {
    if (-not (Test-Path -LiteralPath $binary -PathType Leaf)) { throw "Missing application: $binary" }
}
$config = [Diagnostics.ProcessStartInfo]::new()
$config.FileName = $backend
$config.WorkingDirectory = Split-Path -Parent $backend
$config.UseShellExecute = $false
$config.CreateNoWindow = $true
$config.RedirectStandardOutput = $true
$config.RedirectStandardError = $true
$proc = [Diagnostics.Process]::Start($config)
try {
    $stdout = $proc.StandardOutput.ReadToEndAsync()
    $stderr = $proc.StandardError.ReadToEndAsync()
    if (-not $proc.WaitForExit(12000)) { $proc.Kill(); $proc.WaitForExit(); throw 'BookingBackend bootstrap timed out.' }
    if ($proc.ExitCode -ne 0) { throw "Backend bootstrap exit $($proc.ExitCode): $($stderr.GetAwaiter().GetResult())" }
    $output = $stdout.GetAwaiter().GetResult()
    if ($output -notmatch 'SQLite version: \d+\.\d+\.\d+' -or $output -notmatch 'cpp-httplib server object created successfully') {
        throw 'Backend bootstrap did not report both verified checks.'
    }
    Write-Host 'PASS: BookingBackend executed; SQLite and cpp-httplib bootstrap verified.'
    Write-Host 'RiviveShield built; interactive UI, integration, and Oracle acceptance not run.'
} finally { $proc.Dispose() }
