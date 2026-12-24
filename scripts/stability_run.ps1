# 稳定性观察：常驻 N 秒，采样内存/线程/句柄，结束时优雅退出并检查 JS 异常
# 用法: powershell -NoProfile -ExecutionPolicy Bypass -File scripts/stability_run.ps1 [-Seconds 180]
param([int]$Seconds = 180)
$ErrorActionPreference = "Stop"
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class W2 {
    [DllImport("user32.dll")] public static extern IntPtr FindWindowW([MarshalAs(UnmanagedType.LPWStr)] string cls, IntPtr title);
    [DllImport("user32.dll", SetLastError=true)] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
}
"@
$WM_MT_QUIT = 0x00008003
$bin = Join-Path $PSScriptRoot "..\bin"
$exe = Join-Path $bin "MateTV.exe"
$log = Join-Path $env:LOCALAPPDATA "MateTVDesktop\native-host.log"
$logStart = if (Test-Path $log) { (Get-Item $log).Length } else { 0 }

Get-Process -Name "MateTV","matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }
Start-Sleep -Milliseconds 500
$p = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru
Write-Host "[start] pid=$($p.Id)"
Start-Sleep -Seconds 6

$hwnd = [W2]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
Write-Host ("[hwnd] " + $hwnd)

# 整棵进程树内存（含 matetv-helper 与所有 msedgewebview2 子进程）：
# 只统计 MateTV.exe 自身会严重低估真实占用，发布口径必须按树汇总。
function Get-TreeMem([int]$RootPid) {
    $all = Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId, Name
    $ids = New-Object System.Collections.Generic.HashSet[int]
    [void]$ids.Add($RootPid)
    $grew = $true
    while ($grew) {
        $grew = $false
        foreach ($q in $all) {
            if ($ids.Contains([int]$q.ParentProcessId) -and -not $ids.Contains([int]$q.ProcessId)) {
                [void]$ids.Add([int]$q.ProcessId); $grew = $true
            }
        }
    }
    $ws = 0; $pm = 0; $cnt = 0; $wv = 0; $hlp = 0
    foreach ($id in $ids) {
        $pr = Get-Process -Id $id -ErrorAction SilentlyContinue
        if (-not $pr) { continue }
        $cnt++
        $ws += $pr.WorkingSet64
        $pm += $pr.PrivateMemorySize64
        if ($pr.ProcessName -like "*msedgewebview2*") { $wv += $pr.WorkingSet64 }
        if ($pr.ProcessName -eq "matetv-helper") { $hlp += $pr.WorkingSet64 }
    }
    [pscustomobject]@{ Ws = $ws / 1MB; Pm = $pm / 1MB; Count = $cnt; Wv = $wv / 1MB; Hlp = $hlp / 1MB }
}

$peakTree = 0
$sw = [System.Diagnostics.Stopwatch]::StartNew()
while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    Start-Sleep -Seconds 20
    $p.Refresh()
    $t = Get-TreeMem -RootPid $p.Id
    if ($t.Ws -gt $peakTree) { $peakTree = $t.Ws }
    Write-Host ("[t={0,4:n0}s] tree_ws={1,6:n1}MB (self={2,5:n1} wv2={3,5:n1} helper={4,5:n1}) tree_pm={5,6:n1}MB procs={6} threads={7} cpu={8,5:n1}s" -f `
        $sw.Elapsed.TotalSeconds, $t.Ws, ($p.WorkingSet64/1MB), $t.Wv, $t.Hlp, $t.Pm, $t.Count, $p.Threads.Count, $p.TotalProcessorTime.TotalSeconds)
    if ($p.HasExited) { Write-Host "[FAIL] process exited early"; break }
}
Write-Host ("[peak] tree_ws_peak={0:n1}MB" -f $peakTree)
[W2]::PostMessageW($hwnd, $WM_MT_QUIT, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
$exited = $p.WaitForExit(15000)
Write-Host $(if($exited){"[ok] graceful exit code=$($p.ExitCode)"}else{"[FAIL] quit hung >15s"})
if (-not $exited) { Stop-Process -Id $p.Id -Force }
Get-Process -Name "matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }
if (Test-Path $log) {
    $fs = [System.IO.File]::Open($log, "Open", "Read", "ReadWrite")
    $fs.Seek($logStart, "Begin") | Out-Null
    $sr = New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8)
    $tail = $sr.ReadToEnd(); $sr.Close()
    $ex = ($tail -split "`n" | Where-Object { $_ -match "exception|error return|crash" })
    Write-Host ("[log] new lines=" + (($tail -split "`n").Count) + " exceptions=" + $ex.Count)
    $ex | Select-Object -First 8 | ForEach-Object { Write-Host "  $_" }
}