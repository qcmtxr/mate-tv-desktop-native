# MateTV 桥接脚本丢失时的重建回归测试
# 目的：验证"重建路径上 bridge.js 读不出来"不会把整个应用带走（修前会弹框退出）。
# 做法：复制 bin 到临时目录 → 启动 → 改名为 js\bridge.js（让读取失败）→ 杀浏览器进程触发重建
#       → 断言应用仍存活、日志出现"撤销重建 + 原生失败提示" → 放回 bridge.js
#       → 发 WM_MT_WEBVIEW_RETRY 手动重试 → 断言重建完成、界面恢复。
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File scripts/bridge_missing_rebuild_test.ps1
$ErrorActionPreference = "Stop"
$ROOT = Split-Path -Parent $PSScriptRoot
$BIN = Join-Path $ROOT "bin"
$WORK = Join-Path $ROOT "build\bridge-missing-test"
$APP = Join-Path $WORK "app"
$UD = Join-Path $WORK "userdata"
$LOG = Join-Path $env:LOCALAPPDATA "MateTVDesktop\native-host.log"
$WM_MT_QUIT = 0x00008003
$WM_MT_WEBVIEW_RETRY = 0x00008005
$fail = 0

Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class R2 {
    [DllImport("user32.dll")] public static extern IntPtr FindWindowW([MarshalAs(UnmanagedType.LPWStr)] string cls, IntPtr title);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", SetLastError=true)] public static extern bool PostMessageW(IntPtr h, int msg, IntPtr wp, IntPtr lp);
}
"@

function Check([string]$name, [bool]$ok, [string]$detail) {
    if ($ok) { Write-Host ("OK   {0}  {1}" -f $name, $detail) }
    else { Write-Host ("FAIL {0}  {1}" -f $name, $detail); $script:fail = 1 }
}
function LogMark {
    if (Test-Path $LOG) { return (Get-Item $LOG).Length }
    return 0
}
function LogSince([long]$mark) {
    if (-not (Test-Path $LOG)) { return "" }
    $len = (Get-Item $LOG).Length
    if ($len -lt $mark) { $mark = 0 }
    $fs = [System.IO.File]::Open($LOG, "Open", "Read", "ReadWrite")
    try {
        [void]$fs.Seek($mark, "Begin")
        $sr = New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8)
        return $sr.ReadToEnd()
    } finally { $fs.Dispose() }
}
function WvProcs([int]$rootPid) {
    $all = Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId, Name, CommandLine
    $ids = New-Object System.Collections.Generic.HashSet[int]
    [void]$ids.Add($rootPid)
    $grew = $true
    while ($grew) {
        $grew = $false
        foreach ($q in $all) {
            if ($ids.Contains([int]$q.ParentProcessId) -and -not $ids.Contains([int]$q.ProcessId)) {
                [void]$ids.Add([int]$q.ProcessId); $grew = $true
            }
        }
    }
    $wv = @($all | Where-Object { $ids.Contains([int]$_.ProcessId) -and $_.Name -eq "msedgewebview2.exe" })
    return @{
        Browser = @($wv | Where-Object { $_.CommandLine -notmatch "--type=" })[0]
        Renderers = @($wv | Where-Object { $_.CommandLine -match "--type=renderer" })
    }
}
function WaitWebView([int]$procId, [int]$ms) {
    $deadline = (Get-Date).AddMilliseconds($ms)
    while ((Get-Date) -lt $deadline) {
        $p = WvProcs $procId
        if ($p.Browser -and $p.Renderers.Count -gt 0) { return $p }
        Start-Sleep -Milliseconds 200
    }
    return (WvProcs $procId)
}
function WaitLog([long]$mark, [string]$pattern, [int]$ms) {
    $deadline = (Get-Date).AddMilliseconds($ms)
    while ((Get-Date) -lt $deadline) {
        if ((LogSince $mark) -match $pattern) { return $true }
        Start-Sleep -Milliseconds 250
    }
    return $false
}

Get-Process -Name "MateTV", "matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }
Start-Sleep -Milliseconds 700
if (Test-Path $WORK) { Remove-Item -Recurse -Force $WORK }
New-Item -ItemType Directory -Force -Path $APP | Out-Null
New-Item -ItemType Directory -Force -Path $UD | Out-Null
Copy-Item -Path (Join-Path $BIN "*") -Destination $APP -Recurse -Force
$exe = Join-Path $APP "MateTV.exe"
$bridge = Join-Path $APP "js\bridge.js"
$hidden = Join-Path $APP "js\bridge.js.hidden"
Write-Host "[setup] copied bin -> $APP"

$env:SMOKE_TEST = "1"
$env:SMOKE_USERDATA = $UD
$mark = LogMark
$p = Start-Process -FilePath $exe -WorkingDirectory $APP -PassThru
Write-Host "[start] PID=$($p.Id)"

$deadline = (Get-Date).AddSeconds(25)
$hwnd = [IntPtr]::Zero
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 400
    $p.Refresh()
    if ($p.HasExited) { break }
    $hwnd = [R2]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($hwnd -ne [IntPtr]::Zero -and [R2]::IsWindowVisible($hwnd)) { break }
}
Check "app.started" ((-not $p.HasExited) -and $hwnd -ne [IntPtr]::Zero) ("hwnd=$hwnd exited=$($p.HasExited)")
if ($p.HasExited) {
    Write-Host "--- log ---"; Write-Host (LogSince $mark)
    Remove-Item Env:SMOKE_TEST, Env:SMOKE_USERDATA -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $WORK -ErrorAction SilentlyContinue
    Write-Host "SUMMARY bridge_missing_failures=1"; exit 1
}

$wv = WaitWebView $p.Id 10000
Check "webview.browser.found" ($null -ne $wv.Browser) ("pid=" + $(if ($wv.Browser) { $wv.Browser.ProcessId } else { 0 }))
if ($null -eq $wv.Browser) {
    Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
    Remove-Item Env:SMOKE_TEST, Env:SMOKE_USERDATA -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $WORK -ErrorAction SilentlyContinue
    Write-Host "SUMMARY bridge_missing_failures=1"; exit 1
}

# 让桥接脚本读不出来（只改副本，不动仓库）
Move-Item -LiteralPath $bridge -Destination $hidden -Force
Write-Host "[setup] js\bridge.js hidden"

# 杀浏览器进程 → 触发重建
Stop-Process -Id $wv.Browser.ProcessId -Force
$found = WaitLog $mark "bridge.js unreadable during rebuild" 20000
# 变量名不能叫 $log：PowerShell 变量名不区分大小写，$log 会把 $LOG（日志路径）覆盖掉
$logText = LogSince $mark
Check "log.bridge.unreadable" $found ""
Check "log.abort.rebuild" (($logText -match "rebuild aborted: bridge.js unreadable")) ""
$p.Refresh()
Check "app.alive.after.bridge.failure" (-not $p.HasExited) ("exited=$($p.HasExited)")
Check "app.not.quit" (($logText -notmatch "message loop ended")) "no quit in log"

# 放回脚本 → 托盘手动重试（WM_MT_WEBVIEW_RETRY）应能重建并恢复界面
Move-Item -LiteralPath $hidden -Destination $bridge -Force
Write-Host "[setup] js\bridge.js restored"
$mark2 = (Get-Item $LOG).Length
[void][R2]::PostMessageW($hwnd, $WM_MT_WEBVIEW_RETRY, [IntPtr]::Zero, [IntPtr]::Zero)
$rebuilt = WaitLog $mark2 "rebuild complete" 25000
Check "retry.rebuilds" $rebuilt ""
$p.Refresh()
Check "app.alive.after.retry" (-not $p.HasExited) ("exited=$($p.HasExited)")

Write-Host "--- log tail ---"
Write-Host ((LogSince $mark) -split "
?
" | Select-Object -Last 25 | Out-String)

if (-not $p.HasExited) {
    [void][R2]::PostMessageW($hwnd, $WM_MT_QUIT, [IntPtr]::Zero, [IntPtr]::Zero)
    if (-not $p.WaitForExit(10000)) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
}
Remove-Item Env:SMOKE_TEST -ErrorAction SilentlyContinue
Remove-Item Env:SMOKE_USERDATA -ErrorAction SilentlyContinue
Remove-Item -Recurse -Force $WORK -ErrorAction SilentlyContinue

if ($fail -eq 0) { Write-Host "SUMMARY bridge_missing_failures=0"; exit 0 }
Write-Host "SUMMARY bridge_missing_failures=1"; exit 1
