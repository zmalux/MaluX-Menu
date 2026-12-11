# Chiev VI installer: puts Chiev VI where larp / Darner find it. Nothing is downloaded or sent anywhere.
#   Install-Chiev-VI.cmd            install (or update)
#   Install-Chiev-VI.cmd check      say what is installed and whether the last start worked
#   Uninstall-Chiev-VI.cmd          take it out again
# How it works: larp and Darner load every DLL in their mods folder. Chiev VI's core (shvi_core.dll)
# goes there; the menu itself (shvi\plugins\trainer.asi) and its languages go in <game>\shvi.
# ASCII only: Windows PowerShell 5.1 reads scripts without a BOM as ANSI.
param(
    [ValidateSet('install', 'uninstall', 'check')] [string]$Action = 'install',
    [string]$GameDir = '',
    [switch]$Yes,          # no questions: take the first game folder found
    [switch]$NoPause,
    [switch]$Force,        # install even while larp / Darner runs (tests only)
    [string]$LocalAppData = $env:LOCALAPPDATA   # tests point this somewhere else
)
$ErrorActionPreference = 'Stop'
$ExeName = 'game_scarlett_master.exe'
$Package = Split-Path -Parent $PSScriptRoot          # the unzipped Chiev VI folder
$Source = Join-Path $Package 'shvi'

function Say([string]$text, [string]$color = 'Gray') { Write-Host $text -ForegroundColor $color }
function Ok([string]$text) { Write-Host ('  OK    ' + $text) -ForegroundColor Green }
function Warn([string]$text) { Write-Host ('  NOTE  ' + $text) -ForegroundColor Yellow }
function Bad([string]$text) { Write-Host ('  ERROR ' + $text) -ForegroundColor Red }
function Done([int]$code) {
    if (-not $NoPause) { Write-Host ''; Read-Host 'Press Enter to close' | Out-Null }
    exit $code
}

# A folder from a text file the way people actually write it: BOM, quotes, spaces, trailing slash.
function Clean-Dir([string]$s) {
    if (-not $s) { return '' }
    $s = $s.Trim([char]0xFEFF).Split("`r`n".ToCharArray(), [StringSplitOptions]::RemoveEmptyEntries) | Select-Object -First 1
    if (-not $s) { return '' }
    $s = $s.Trim().Trim('"').Trim()
    while ($s.Length -gt 3 -and ($s.EndsWith('\') -or $s.EndsWith('/'))) { $s = $s.Substring(0, $s.Length - 1) }
    return $s
}
function Is-GameDir([string]$d) { return $d -and (Test-Path -LiteralPath (Join-Path $d $ExeName) -PathType Leaf) }
function Read-DirFile([string]$f) {
    if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { return '' }
    try { return Clean-Dir ([IO.File]::ReadAllText($f)) } catch { return '' }
}

$LarpMods = Join-Path $LocalAppData 'larp\mods'
$DarnerHome = if ($env:DARNER_HOME) { $env:DARNER_HOME } else { Join-Path $LocalAppData 'darner' }
$DarnerMods = Join-Path $DarnerHome 'mods'
# LarpCity Neo reads %LOCALAPPDATA%\larp-neo\mods (VODKA reads only the mods folder beside vodka.exe: Chiev-VI-Setup.exe)
$NeoHome = Join-Path $LocalAppData 'larp-neo'
$NeoMods = Join-Path $NeoHome 'mods'
$ModsFolders = @($LarpMods, $DarnerMods, $NeoMods)

# ------------------------------------------------------------------ finding the game
function Find-GameDirs {
    $found = New-Object System.Collections.Generic.List[string]
    $add = { param($d) $d = Clean-Dir $d; if ((Is-GameDir $d) -and -not ($found -contains $d)) { $found.Add($d) } }
    & $add $env:LARP_GAME_DIR
    & $add $env:DARNER_GAME_DIR
    foreach ($f in $ModsFolders) { & $add (Read-DirFile (Join-Path $f 'shvi-game-dir.txt')) }
    # larp's game-dir.txt, when this folder was unzipped into or next to the Larp folder
    foreach ($d in @($Package, (Split-Path -Parent $Package))) {
        if (-not $d) { continue }
        & $add (Read-DirFile (Join-Path $d 'game-dir.txt'))
        Get-ChildItem -LiteralPath $d -Directory -ErrorAction SilentlyContinue | ForEach-Object {
            & $add (Read-DirFile (Join-Path $_.FullName 'game-dir.txt'))
        }
    }
    # Two folders deep on every fixed drive: D:\GTA6, D:\Games\GTA VI, ...
    foreach ($drive in [IO.DriveInfo]::GetDrives()) {
        if ($drive.DriveType -ne 'Fixed' -or -not $drive.IsReady) { continue }
        $root = $drive.RootDirectory.FullName
        & $add $root
        try { $level1 = [IO.Directory]::GetDirectories($root) } catch { continue }
        foreach ($a in $level1) {
            & $add $a
            try { $level2 = [IO.Directory]::GetDirectories($a) } catch { continue }
            foreach ($b in $level2) { & $add $b }
        }
    }
    return , $found
}

function Pick-Folder {
    try {
        Add-Type -AssemblyName System.Windows.Forms
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = "Pick your GTA VI folder (the one with $ExeName in it)"
        $dlg.ShowNewFolderButton = $false
        if ($dlg.ShowDialog() -eq 'OK') { return Clean-Dir $dlg.SelectedPath }
    } catch { }
    $typed = Read-Host 'Type or paste your game folder (the one with game_scarlett_master.exe)'
    return Clean-Dir $typed
}

function Choose-GameDir {
    if ($GameDir) {
        $d = Clean-Dir $GameDir
        if (Is-GameDir $d) { return $d }
        Bad "No $ExeName in $d"
        return ''
    }
    Say 'Looking for your game folder...'
    $dirs = Find-GameDirs
    if ($dirs.Count -ge 1 -and $Yes) { return $dirs[0] }
    if ($dirs.Count -eq 1) {
        Say ''
        Say "Found your game in:  $($dirs[0])" 'Cyan'
        $a = Read-Host 'Use this folder? [Y/n]'
        if ($a -eq '' -or $a -match '^[yYoO]') { return $dirs[0] }
    } elseif ($dirs.Count -gt 1) {
        Say ''
        Say 'Found more than one game folder:' 'Cyan'
        for ($i = 0; $i -lt $dirs.Count; $i++) { Say ("  {0}) {1}" -f ($i + 1), $dirs[$i]) }
        Say '  0) another folder'
        $a = Read-Host 'Which one? (number)'
        $n = 0
        if ([int]::TryParse($a, [ref]$n) -and $n -ge 1 -and $n -le $dirs.Count) { return $dirs[$n - 1] }
    } else {
        Say "Didn't find it on its own; pick it in the window that opens." 'Yellow'
    }
    for ($try = 0; $try -lt 3; $try++) {
        $d = Pick-Folder
        if (Is-GameDir $d) { return $d }
        if (-not $d) { return '' }
        Bad "There is no $ExeName in $d. Pick the folder that has it."
    }
    return ''
}

function Game-Running {
    $p = Get-Process -Name 'larp', 'vodka', 'darner', 'game_scarlett_master' -ErrorAction SilentlyContinue
    return [bool]$p
}

function Write-DirFile([string]$folder, [string]$game) {
    [IO.File]::WriteAllText((Join-Path $folder 'shvi-game-dir.txt'), $game + "`r`n", (New-Object Text.UTF8Encoding($false)))
}

# ------------------------------------------------------------------ check
function Show-Check([string]$game) {
    Say ''
    Say 'What is installed:' 'Cyan'
    $okAll = $true
    if ($game -and (Is-GameDir $game)) { Ok "game folder: $game" } else { Bad 'no game folder known'; $okAll = $false }
    if ($game) {
        foreach ($f in @('shvi\plugins\trainer.asi', 'shvi\shvi_core.dll')) {
            if (Test-Path -LiteralPath (Join-Path $game $f)) { Ok "$f in the game folder" } else { Bad "$f missing from the game folder"; $okAll = $false }
        }
    }
    foreach ($m in $ModsFolders) {
        if (Test-Path -LiteralPath (Join-Path $m 'shvi_core.dll')) { Ok "shvi_core.dll in $m" }
    }
    if (-not (Test-Path -LiteralPath (Join-Path $LarpMods 'shvi_core.dll')) -and -not (Test-Path -LiteralPath (Join-Path $DarnerMods 'shvi_core.dll'))) {
        Warn "shvi_core.dll is not in $LarpMods or $DarnerMods (fine only if you put it in your Larp\mods folder yourself; otherwise run Install-Chiev-VI.cmd)"
    }
    foreach ($v in @('SHVI_LOAD_DLLS', 'LARP_LOAD_DLLS', 'DARNER_LOAD_DLLS')) {
        if ([Environment]::GetEnvironmentVariable($v, 'User') -or [Environment]::GetEnvironmentVariable($v, 'Machine')) {
            Warn "$v is set in your Windows settings: that is the old patched-launcher way, and it turns the mods-folder start off. Remove it (Start > 'Edit environment variables for your account')."
        }
    }
    if ($game) {
        $log = Join-Path $game 'shvi\shvi.log'
        if (Test-Path -LiteralPath $log) {
            $lines = Get-Content -LiteralPath $log -ErrorAction SilentlyContinue
            $when = (Get-Item -LiteralPath $log).LastWriteTime
            $ready = $lines | Where-Object { $_ -match 'ready:' } | Select-Object -Last 1
            $why = $lines | Where-Object { $_ -match 'refused|staying inert|failed|unsupported' } | Select-Object -Last 1
            if ($ready) { Ok "last start ($when): Chiev VI was ready" }
            elseif ($why) { Bad "last start ($when): $why" }
            else { Warn "last start ($when): no result in shvi\shvi.log yet" }
        } else {
            Warn 'Chiev VI has not started yet (no shvi\shvi.log). Start the game once, then run: Install-Chiev-VI.cmd check'
        }
    }
    return $okAll
}

# ------------------------------------------------------------------ main
Say ''
Say '=== Chiev VI installer ===' 'Cyan'
Say 'Works with larp, LarpCity Neo, VODKA and Darner. Nothing is downloaded or sent anywhere.'
Say ''

if ($Action -eq 'check') {
    $g = ''
    foreach ($m in $ModsFolders) { if (-not $g) { $g = Read-DirFile (Join-Path $m 'shvi-game-dir.txt') } }
    if (-not $g) { $g = Choose-GameDir }
    if (Show-Check $g) { Done 0 } else { Done 1 }
}

if ((Game-Running) -and -not $Force) {
    Bad 'The game (larp / Darner) is running. Close it first, then run this again.'
    Done 1
}

if ($Action -eq 'uninstall') {
    $g = ''
    foreach ($m in $ModsFolders) { if (-not $g) { $g = Read-DirFile (Join-Path $m 'shvi-game-dir.txt') } }
    foreach ($m in $ModsFolders) {
        foreach ($f in @('shvi_core.dll', 'shvi-game-dir.txt')) {
            $p = Join-Path $m $f
            if (Test-Path -LiteralPath $p) { try { Remove-Item -LiteralPath $p -Force -ErrorAction Stop; Ok "removed $p" } catch { Bad "could not remove $p (this folder needs admin rights: right click Uninstall-Chiev-VI.cmd > Run as administrator)" } }
        }
    }
    if ($g -and (Is-GameDir $g)) {
        foreach ($f in @('shvi\plugins\trainer.asi', 'shvi\shvi_core.dll')) {
            $p = Join-Path $g $f
            if (Test-Path -LiteralPath $p) { try { Remove-Item -LiteralPath $p -Force -ErrorAction Stop; Ok "removed $p" } catch { Bad "could not remove $p (this folder needs admin rights: right click Uninstall-Chiev-VI.cmd > Run as administrator)" } }
        }
        Say "Your Chiev VI settings and logs stay in $g\shvi (delete that folder too if you want)."
    }
    Say ''
    Say 'Chiev VI is off. The game runs as before.' 'Green'
    Done 0
}

# install
if (-not (Test-Path -LiteralPath (Join-Path $Source 'shvi_core.dll')) -or -not (Test-Path -LiteralPath (Join-Path $Source 'plugins\trainer.asi'))) {
    Bad 'The Chiev VI files are not next to this installer.'
    Say '  Unzip the WHOLE zip first (right click > Extract All), then double-click Install-Chiev-VI.cmd in the unzipped folder.'
    Done 1
}

$game = Choose-GameDir
if (-not $game) { Bad 'No game folder picked: nothing was installed.'; Done 1 }
Say ''
Say "Installing into $game ..." 'Cyan'

# 1. The menu, languages and the core's own copy -> <game>\shvi (keeps your settings and logs)
$dest = Join-Path $game 'shvi'
New-Item -ItemType Directory -Force -Path $dest | Out-Null
Get-ChildItem -LiteralPath $Source -Recurse -File | ForEach-Object {
    $rel = $_.FullName.Substring($Source.Length).TrimStart('\')
    $to = Join-Path $dest $rel
    if ((Test-Path -LiteralPath $to) -and $_.Name -like '*settings*.txt') { return }   # never overwrite your settings
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
    Copy-Item -LiteralPath $_.FullName -Destination $to -Force
    Unblock-File -LiteralPath $to -ErrorAction SilentlyContinue
}
Ok "menu and languages -> $dest"

# 2. The core -> the mods folders larp and Darner read on their own
$core = Join-Path $Source 'shvi_core.dll'
$targets = @($LarpMods)
if ((Test-Path -LiteralPath $DarnerHome) -or $env:DARNER_HOME) { $targets += $DarnerMods }
if (Test-Path -LiteralPath $NeoHome) { $targets += $NeoMods }
foreach ($m in $targets) {
    New-Item -ItemType Directory -Force -Path $m | Out-Null
    Copy-Item -LiteralPath $core -Destination (Join-Path $m 'shvi_core.dll') -Force
    Unblock-File -LiteralPath (Join-Path $m 'shvi_core.dll') -ErrorAction SilentlyContinue
    Write-DirFile $m $game
    Ok "core -> $m"
}
if ($targets -notcontains $DarnerMods) { Say "  (no Darner found in ${DarnerHome}; if you use Darner later, run this again)" }
if ($targets -notcontains $NeoMods) { Say "  (no LarpCity Neo found in ${NeoHome}; if you use Neo later, run this again)" }
Say '  (VODKA: use Chiev-VI-Setup.exe, or copy shvi_core.dll into the mods folder next to vodka.exe)'

# 3. Common mix-ups from manual installs: the menu in a mods folder, or files loose in the game folder
$moved = Join-Path $dest 'misplaced-files'
$suspects = @()
foreach ($m in @($LarpMods, $DarnerMods, (Join-Path $game 'mods'))) { $suspects += Join-Path $m 'trainer.asi' }
$suspects += Join-Path $game 'trainer.asi'
$suspects += Join-Path $game 'shvi_core.dll'
foreach ($s in $suspects) {
    if (Test-Path -LiteralPath $s -PathType Leaf) {
        New-Item -ItemType Directory -Force -Path $moved | Out-Null
        $to = Join-Path $moved ((Split-Path -Leaf (Split-Path -Parent $s)) + '-' + (Split-Path -Leaf $s))
        try {
            Move-Item -LiteralPath $s -Destination $to -Force -ErrorAction Stop
            Warn "moved a misplaced $(Split-Path -Leaf $s) out of the way: $s -> $to"
        } catch { Warn "$s is in the wrong place and could not be moved (no rights): delete it yourself" }
    }
}
if (Test-Path -LiteralPath (Join-Path $game 'shvi\shvi')) {
    Warn "$game\shvi\shvi is a leftover from a manual install (a shvi folder inside shvi). It is not used; you can delete it."
}

[void](Show-Check $game)
Say ''
Say 'Done! Now:' 'Green'
Say '  1. Start larp or Darner the way you always do (series-s.cmd, series-x.cmd, darner.exe ...).'
Say '  2. Load your story save.'
Say '  3. Press F4 for the Chiev VI menu.'
Say ''
Say 'Not working? Run "Install-Chiev-VI.cmd check" after a start: it says what went wrong.'
Say 'Needs larp 1.1.8 or newer, or a Darner with a mods folder. Story mode only.'
Done 0
