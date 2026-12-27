# Run in a dedicated PowerShell process. Changes stay in this process.
param([switch]$Test,[string]$Output='..\dist-gui')
$ErrorActionPreference='Stop'
[Diagnostics.Process]::GetCurrentProcess().PriorityClass='BelowNormal'
Set-Location -LiteralPath $PSScriptRoot
$tools=Join-Path $PSScriptRoot '.tools'
$env:DOTNET_ROOT=Join-Path $tools 'dotnet'
$dotnet=Join-Path $env:DOTNET_ROOT 'dotnet.exe'
if (!(Test-Path -LiteralPath $dotnet)) { throw 'Extract the .NET 8 x64 SDK to gui\.tools\dotnet first.' }
$env:TEMP=$env:TMP=$env:DOTNET_CLI_HOME=$env:USERPROFILE=Join-Path $tools 'home'
$env:LOCALAPPDATA=Join-Path $env:TEMP 'local'
$env:APPDATA=Join-Path $env:TEMP 'roaming'
$env:NUGET_PACKAGES=Join-Path $tools 'packages'
$env:NUGET_HTTP_CACHE_PATH=Join-Path $tools 'http'
$env:NUGET_SCRATCH=Join-Path $tools 'scratch'
$env:DOTNET_PROCESSOR_COUNT=$env:MSBUILDDISABLENODEREUSE='1'
$env:DOTNET_CLI_TELEMETRY_OPTOUT=$env:DOTNET_NOLOGO='1'
$env:DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE='true'
$env:DOTNET_GENERATE_ASPNET_CERTIFICATE=$env:DOTNET_ADD_GLOBAL_TOOLS_TO_PATH='false'
New-Item -ItemType Directory -Force -Path $env:TEMP,$env:LOCALAPPDATA,$env:APPDATA | Out-Null
function Invoke-LocalSdk([string]$Arguments) {
    $p=Start-Process -FilePath $dotnet -ArgumentList $Arguments -WindowStyle Hidden -PassThru -RedirectStandardOutput "$tools\out.txt" -RedirectStandardError "$tools\err.txt"
    if (!$p.HasExited) { $p.PriorityClass='BelowNormal' }
    $p.WaitForExit()
    Get-Content -LiteralPath "$tools\out.txt","$tools\err.txt"
    if ($p.ExitCode) { throw "Local SDK exited with code $($p.ExitCode)" }
}
$flags='-c Release -m:1 -p:UseSharedCompilation=false -p:BuildInParallel=false -p:ConcurrentBuild=false -p:RunAnalyzers=false -p:NuGetAudit=false --disable-build-servers -nr:false'
try {
    if ($Test) {
        Invoke-LocalSdk "build Tests\Tests.csproj $flags"
        Invoke-LocalSdk 'Tests\bin\Release\net8.0\Tests.dll'
    }
    Invoke-LocalSdk "publish GlassLane.csproj $flags -o $Output"
} finally {
    Invoke-LocalSdk 'build-server shutdown'
}
