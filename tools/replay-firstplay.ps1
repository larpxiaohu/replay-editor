# Run with pwsh in bench-runner's interactive Windows session.
[CmdletBinding(DefaultParameterSetName='Preflight')]
param(
    [Parameter(Mandatory)][string]$PackageDir,
    [string]$Installer = (Join-Path $PSScriptRoot 'install.ps1'),
    [Parameter(Mandatory, ParameterSetName='Synthetic')]
    [ValidateScript({ (Split-Path $_ -Leaf) -eq 'installed_record_export.exe' })]
    [string]$FakeHost,
    [Parameter(ParameterSetName='Launch')][switch]$Launch
)
$ErrorActionPreference = 'Stop'
$exe = '<Xiaohu folder>\target\release\victory.exe'
$title = 'E:\Downloads\gta 6 dump\gta 6 dump\game_scarlett_master.exe'
$seed = '<local>\bench-v3\saves\parking'
$bin = Split-Path $exe
$installed = $false
$game = $null
function Assert-Window {
    foreach ($flag in 'bench-hold.flag','bench-closed.flag') {
        if (Test-Path "<local>\post\$flag") { throw "Window unavailable ($flag)." }
    }
    if ([IO.DriveInfo]::new('E:\').AvailableFreeSpace -lt 22GB) { throw 'E: needs at least 22 GiB free.' }
    if (Get-Process -Name cl,cargo,rustc -ErrorAction SilentlyContinue) { throw 'A compiler or Cargo is active.' }
    if (Get-Process victory -ErrorAction SilentlyContinue) { throw 'A layer process is already running.' }
    foreach ($flag in Get-ChildItem <local>\post\build-waiting -Filter '*.flag' -ErrorAction SilentlyContinue) {
        if ($flag.LastWriteTime -gt (Get-Date).AddMinutes(-45) -and
            (Get-Process -Id ([int]$flag.BaseName) -ErrorAction SilentlyContinue)) { throw 'Build waiting.' }
    }
}
$packageDll = Join-Path $PackageDir ReplayEditor.dll
if ($FakeHost) {
    $fixture = (Get-Item -LiteralPath $FakeHost).FullName
    $run = Join-Path '<local>\tmp' ('firstplay-' + [guid]::NewGuid().ToString('N'))
    $mods = Join-Path $run mods
    $profile = Join-Path $run profile
    $encoder = Join-Path $mods 'ReplayEditor/ffmpeg/ffmpeg.exe'
    & $Installer -PackageDir $PackageDir -ModsDir $mods
    try {
        $dll = Join-Path $mods 'ReplayEditor.dll'
        if ((Get-FileHash $dll).Hash -ne (Get-FileHash $packageDll).Hash) { throw 'Installed DLL mismatch.' }
        Push-Location $run
        try {
            & $fixture $dll $profile
            if ($LASTEXITCODE) { throw "Synthetic host exited with $LASTEXITCODE." }
        } finally { Pop-Location }
        $movies = @(Get-ChildItem "$profile/ReplayEditor/exports" -Filter '*.mkv' -File)
        if ($movies.Count -ne 1) { throw 'Expected one exported movie.' }
        $pixels = Join-Path $run 'pixels.rgb'
        & $encoder -v error -i $movies[0].FullName -vf 'crop=1:1:0:0' -f rawvideo -pix_fmt rgb24 $pixels
        if ($LASTEXITCODE -or [Convert]::ToHexString([IO.File]::ReadAllBytes($pixels)) -cnotmatch '^(FF0000)+$') {
            throw 'Export did not reproduce the recorded red frames.'
        }
        Write-Output "Verified synthetic export at $($movies[0].FullName)"
    } finally { & $Installer -Uninstall -ModsDir $mods }
    return
}
foreach ($file in $exe,$Installer,$title,$packageDll,(Join-Path $PackageDir 'ReplayEditor\ffmpeg\ffmpeg.exe')) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing $file" }
}
foreach ($dir in 'saves','storage') {
    if (!(Test-Path (Join-Path $seed $dir) -PathType Container)) { throw "Missing parking fixture $dir" }
}
$hash = (Get-FileHash -LiteralPath $packageDll).Hash
Write-Output "Host $exe $((Get-FileHash $exe).Hash); staged DLL $hash"
if (!$Launch) { return }
Assert-Window
$lock = [IO.File]::Open('<local>\tools\bench.lockfile','OpenOrCreate','ReadWrite','None')
try {
    Assert-Window
    foreach ($folder in (Join-Path (Split-Path $bin) mods),(Join-Path $bin mods)) {
        if (Test-Path (Join-Path $folder ReplayEditor.dll)) { throw "Duplicate ReplayEditor.dll in $folder" }
    }
    $run = Join-Path <local>\post\runs ('firstplay-' + [guid]::NewGuid().ToString('N'))
    $local = Join-Path $run local
    $mods = Join-Path $local 'victory/mods'
    Write-Output "Evidence directory $run"
    & $Installer -ModsDir $mods -PackageDir $PackageDir
    $installed = $true
    if ((Get-FileHash (Join-Path $mods ReplayEditor.dll)).Hash -ne $hash) { throw 'Installed DLL mismatch.' }
    $data = New-Item -Type Directory -Path "$run\data\7952987A" -Force
    foreach ($dir in 'saves','storage') { Copy-Item -LiteralPath (Join-Path $seed $dir) -Destination $data.FullName -Recurse }
    New-Item -Type Directory "$run\logs" | Out-Null
    Set-Content "$run\settings.txt" '# isolated first-play settings'
    Set-Content "$run\builds.txt" "Host $exe $((Get-FileHash $exe).Hash)`nDLL $packageDll $hash"
    $psi = [Diagnostics.ProcessStartInfo]::new()
    $psi.UseShellExecute = $false
    $psi.FileName = $exe
    $psi.WorkingDirectory = $bin
    foreach ($arg in 'run',$title,'--execute','--console','series-s') { $psi.ArgumentList.Add($arg) }
    foreach ($key in @($psi.Environment.Keys)) {
        if ($key -match '^(XIAOHU_|VICTORY_)') { [void]$psi.Environment.Remove($key) }
    }
    $psi.Environment['XIAOHU_ALLOW_DIRECT_START'] = '1'
    $psi.Environment['XIAOHU_MOD_HOST_API'] = '1'
    $psi.Environment['XIAOHU_GAME_DIR'] = Split-Path $title
    $psi.Environment['XIAOHU_DATA_DIR'] = "$run\data"
    $psi.Environment['XIAOHU_SETTINGS_FILE'] = "$run\settings.txt"
    $psi.Environment['XIAOHU_LOGS_DIR'] = "$run\logs"
    $psi.Environment['XIAOHU_CACHE_DIR'] = "$run\cache"
    foreach ($key in 'LOCALAPPDATA','APPDATA','TEMP','TMP') {
        $path = if ($key -eq 'LOCALAPPDATA') { $local } else { Join-Path $run $key }
        [void][IO.Directory]::CreateDirectory($path)
        $psi.Environment[$key] = $path
    }
    Assert-Window
    $game = [Diagnostics.Process]::Start($psi)
    $game.WaitForExit()
    Set-Content "$run\exit-code.txt" $game.ExitCode
    if ($game.ExitCode -ne 0) { throw "Layer exited with $($game.ExitCode). See $run." }
} finally {
    try {
        if ($game) {
            $game.WaitForExit()
            $game.Dispose()
        }
        if ($installed) { & $Installer -Uninstall -ModsDir $mods }
    } finally { $lock.Dispose() }
}
