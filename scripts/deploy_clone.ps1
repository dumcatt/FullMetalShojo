<#
.SYNOPSIS
    Deploys built Groove Coaster TTX0 artifacts onto an attached clone drive.

.PARAMETER CabinetC
    Workbench drive letter mapped to cabinet C: (XPe, EWF-protected), e.g. D:
.PARAMETER CabinetD
    Workbench drive letter mapped to cabinet D: (persistent data), e.g. E:
.PARAMETER CabinetZ
    Workbench drive letter mapped to cabinet Z: (game partition), e.g. F:
.PARAMETER Mode
    Deployment mode:
      - Local   (default): On-cabinet native XP NESYS server (D:\gc-server\gc_server.exe)
      - Remote           : Remote LAN NESYS server (requires -RemoteServerIp)
      - Offline          : No NESYS server (pure offline mode)
.PARAMETER RemoteServerIp
    LAN IPv4 address of the remote NESYS server PC (required when -Mode Remote)
.PARAMETER DirectGame
    In Offline mode, launch Z:\GC\game.exe directly (skip boot.exe / dongle priming / NTP)
.PARAMETER GameExe
    Optional path to patched game.exe (e.g. game.exe.v7 or game.exe.v5) to deploy to Z:\GC\game.exe
.PARAMETER CertsDir
    Directory containing root.cer, root.pfx, cert.cer, cert.pfx (default: dist\certs)
.PARAMETER GenerateCerts
    Run scripts\gen_certs.py automatically (or when certs are missing)
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$CabinetC,
    [Parameter(Mandatory = $true)][string]$CabinetD,
    [Parameter(Mandatory = $true)][string]$CabinetZ,
    [ValidateSet("Local", "Remote", "Offline")][string]$Mode = "Local",
    [string]$RemoteServerIp = "",
    [switch]$DirectGame,
    [string]$GameExe = "",
    [string]$CertsDir = "",
    [switch]$GenerateCerts
)

$ErrorActionPreference = "Stop"

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$DistDir = Join-Path $Root "dist"
if (-not $CertsDir) { $CertsDir = Join-Path $DistDir "certs" }

$BootExe   = Join-Path $DistDir "boot.exe"
$ServerExe = Join-Path $DistDir "gc_server.exe"
$HostsSrc  = Join-Path $Root "config\hosts"

if ($Mode -eq "Remote" -and -not $RemoteServerIp) {
    throw "-RemoteServerIp is required when -Mode Remote is used (e.g. -RemoteServerIp 192.168.1.100)."
}
if ($DirectGame -and $Mode -ne "Offline") {
    throw "-DirectGame is only valid with -Mode Offline."
}

# Normalize drive roots like "D:" -> "D:\"
function Norm-Root([string]$d) {
    $d = $d.Trim().TrimEnd('\')
    if ($d.Length -eq 1) { $d = "${d}:" }
    return "${d}\"
}

$CRoot = Norm-Root $CabinetC
$DRoot = Norm-Root $CabinetD
$ZRoot = Norm-Root $CabinetZ

foreach ($pair in @(@("CabinetC", $CRoot), @("CabinetD", $DRoot), @("CabinetZ", $ZRoot))) {
    if (-not (Test-Path $pair[1])) {
        throw "$($pair[0]) path not found: $($pair[1])"
    }
}
if (-not (Test-Path (Join-Path $CRoot "WINDOWS"))) {
    throw "Sanity check failed: $($CRoot)WINDOWS not found (wrong CabinetC?)"
}
if (-not (Test-Path (Join-Path $ZRoot "GC"))) {
    throw "Sanity check failed: $($ZRoot)GC not found (wrong CabinetZ?)"
}

$NeedBoot   = -not ($Mode -eq "Offline" -and $DirectGame)
$NeedServer = ($Mode -eq "Local" -or $Mode -eq "Remote")

if ($NeedBoot -and -not (Test-Path $BootExe)) {
    throw "Missing $BootExe. Run build.cmd first."
}
if ($NeedServer -and -not (Test-Path $ServerExe)) {
    throw "Missing $ServerExe. Run build.cmd first."
}

if ($NeedServer) {
    $NeedCertGen = $GenerateCerts -or -not (Test-Path (Join-Path $CertsDir "root.pfx")) -or (
        $Mode -eq "Local" -and -not (Test-Path (Join-Path $CertsDir "cert.pfx"))
    )
    if ($NeedCertGen) {
        Write-Host "=== Generating XP-compatible MD5 certificates ==="
        $CertArgs = @((Join-Path $Root "scripts\gen_certs.py"), "--out-dir", $CertsDir)
        if ($Mode -eq "Remote") {
            $CertArgs += @("--extra-ip", $RemoteServerIp)
        }
        & python @CertArgs
        if ($LASTEXITCODE -ne 0) { throw "gen_certs.py failed" }
    }
}

$NotesDir  = Join-Path $ZRoot "notes"
$ServerDir = Join-Path $DRoot "gc-server"
$CertDst   = Join-Path $ServerDir "certs"
New-Item -ItemType Directory -Force -Path $NotesDir | Out-Null
if ($NeedServer) {
    New-Item -ItemType Directory -Force -Path $ServerDir, $CertDst | Out-Null
}

# Track files needing elevation (common for Admin-owned files on C: or game.exe)
$ElevatedCommands = New-Object System.Collections.Generic.List[string]

function Copy-WithFallback([string]$Src, [string]$Dst, [string]$StagedName) {
    try {
        Copy-Item -Force $Src $Dst
        Write-Host "  OK: $Dst"
    } catch [System.UnauthorizedAccessException] {
        $Staged = Join-Path $NotesDir $StagedName
        Copy-Item -Force $Src $Staged
        Write-Warning "  ACL denied writing $Dst -> staged at $Staged"
        $ElevatedCommands.Add("Copy-Item -Force '$Staged' '$Dst'")
    }
}

Write-Host "=== Deployment Mode: $Mode ==="

if ($NeedBoot) {
    Write-Host "=== Deploying boot.exe ==="
    Copy-WithFallback $BootExe (Join-Path $ZRoot "GC\boot.exe") "boot.exe"
}

if ($NeedServer) {
    Write-Host "=== Deploying gc_server.exe ==="
    Copy-WithFallback $ServerExe (Join-Path $ServerDir "gc_server.exe") "gc_server.exe"

    Write-Host "=== Deploying certificates ==="
    $CertFiles = if ($Mode -eq "Local") {
        @("root.cer", "root.pfx", "cert.cer", "cert.pfx")
    } else {
        @("root.cer", "root.pfx")
    }
    foreach ($f in $CertFiles) {
        $p = Join-Path $CertsDir $f
        if (Test-Path $p) {
            Copy-WithFallback $p (Join-Path $CertDst $f) $f
        } else {
            throw "Missing certificate file: $p"
        }
    }
}

Write-Host "=== Deploying cabinet maintenance scripts ==="
Copy-WithFallback (Join-Path $Root "scripts\cabinet\gc-maint-1.cmd") (Join-Path $DRoot "gc-maint-1.cmd") "gc-maint-1.cmd"
Copy-WithFallback (Join-Path $Root "scripts\cabinet\gc-maint-2.cmd") (Join-Path $DRoot "gc-maint-2.cmd") "gc-maint-2.cmd"
Copy-WithFallback (Join-Path $Root "scripts\cabinet\create_shortcut.vbs") (Join-Path $DRoot "create_shortcut.vbs") "create_shortcut.vbs"

Write-Host "=== Deploying hosts file ==="
$HostsDst = Join-Path $CRoot "WINDOWS\system32\drivers\etc\hosts"
$HostsBak = Join-Path $NotesDir "hosts.gcbak"
if ((Test-Path $HostsDst) -and -not (Test-Path $HostsBak)) {
    Copy-Item -Force $HostsDst $HostsBak
    Write-Host "  Backup: $HostsBak"
}
if ($Mode -eq "Remote") {
    $HostsRemote = Join-Path $NotesDir "hosts.remote"
    $HostsContent = @(
        "127.0.0.1       localhost"
        "$RemoteServerIp nesys.taito.co.jp"
        "$RemoteServerIp cert.nesys.jp"
        "$RemoteServerIp cert3.nesys.jp"
        "$RemoteServerIp data.nesys.jp"
        "$RemoteServerIp fjm170920zero.nesica.net"
        "$RemoteServerIp proxy.nesys.jp"
    ) -join "`r`n"
    [System.IO.File]::WriteAllText($HostsRemote, $HostsContent + "`r`n", [System.Text.Encoding]::ASCII)
    Copy-WithFallback $HostsRemote $HostsDst "hosts.remote"
} else {
    Copy-WithFallback $HostsSrc $HostsDst "hosts.local"
}

Write-Host "=== Deploying Startup shortcut ==="
# Japanese XPe path: All Users\スタート メニュー\プログラム\スタートアップ\Groove Coaster.lnk
$StartMenuJp = [System.Text.Encoding]::UTF8.GetString([byte[]](
    0xE3,0x82,0xB9,0xE3,0x82,0xBF,0xE3,0x83,0xBC,0xE3,0x83,0x88,0x20,
    0xE3,0x83,0xA1,0xE3,0x83,0x8B,0xE3,0x83,0xA5,0xE3,0x83,0xBC,0x5C,
    0xE3,0x83,0x97,0xE3,0x83,0xAD,0xE3,0x82,0xB0,0xE3,0x83,0xA9,0xE3,0x83,0xA0,0x5C,
    0xE3,0x82,0xB9,0xE3,0x82,0xBF,0xE3,0x83,0xBC,0xE3,0x83,0x88,0xE3,0x82,0xA2,0xE3,0x83,0x83,0xE3,0x83,0x97
))
$StartupDir = Join-Path $CRoot "Documents and Settings\All Users\$StartMenuJp"
$LnkDst = Join-Path $StartupDir "Groove Coaster.lnk"
$LnkStaged = Join-Path $NotesDir "Groove Coaster.lnk.boot"

$ShortcutTarget = "Z:\GC\boot.exe"
$ShortcutArgs   = ""
if ($Mode -eq "Remote") {
    $ShortcutArgs = "--remote-certs"
} elseif ($Mode -eq "Offline") {
    if ($DirectGame) {
        $ShortcutTarget = "Z:\GC\game.exe"
    } else {
        $ShortcutArgs = "--no-server"
    }
}

if (Test-Path $LnkDst) {
    $LnkBak = Join-Path $NotesDir "Groove Coaster.lnk.bak"
    if (-not (Test-Path $LnkBak)) {
        Copy-Item -Force $LnkDst $LnkBak
        Write-Host "  Backup: $LnkBak"
    }
}

if (Test-Path $StartupDir) {
    $LnkPyArgs = @(
        (Join-Path $Root "scripts\make_xp_lnk.py"),
        "--create", $LnkStaged,
        "--target", $ShortcutTarget,
        "--workdir", "Z:\GC"
    )
    if ($ShortcutArgs) {
        $LnkPyArgs += @("--args", $ShortcutArgs)
    }
    & python @LnkPyArgs
    if ($LASTEXITCODE -ne 0) { throw "make_xp_lnk.py failed" }
    Copy-WithFallback $LnkStaged $LnkDst "Groove Coaster.lnk.boot"
} else {
    Write-Warning "  Startup dir not found at $StartupDir (non-JP XPe? Run on cabinet: cscript //nologo D:\create_shortcut.vbs `"$ShortcutTarget`" `"Z:\GC`" `"$ShortcutArgs`")."
}

if ($GameExe) {
    Write-Host "=== Deploying patched game.exe ==="
    if (-not (Test-Path $GameExe)) { throw "GameExe not found: $GameExe" }
    $GameDst = Join-Path $ZRoot "GC\game.exe"
    $GameBak = Join-Path $ZRoot "GC\game.exe.bak"
    if ((Test-Path $GameDst) -and -not (Test-Path $GameBak)) {
        try { Copy-Item -Force $GameDst $GameBak; Write-Host "  Backup: $GameBak" } catch {}
    }
    Copy-WithFallback $GameExe $GameDst "game.exe.patched"
}

if ($Mode -eq "Remote") {
    Write-Host ""
    Write-Host "=== Remote Server PC Reminder ===" -ForegroundColor Cyan
    Write-Host "Copy these files from $CertsDir to your remote server PC ($RemoteServerIp):"
    Write-Host "  - cert.pfx (or cert.cer + cert.key) for HTTPS :443"
    Write-Host "  - root.cer / root.pfx (so the server uses the same MD5 CA)"
    Write-Host "Allow inbound TCP ports 80 and 443 in the remote PC firewall."
}

if ($ElevatedCommands.Count -gt 0) {
    Write-Host ""
    Write-Host "=== Run these commands in an ELEVATED PowerShell window ===" -ForegroundColor Yellow
    foreach ($cmd in $ElevatedCommands) {
        Write-Host $cmd
    }
} else {
    Write-Host ""
    Write-Host "All files deployed successfully." -ForegroundColor Green
}
