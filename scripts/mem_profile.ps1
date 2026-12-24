# 内存证据采集（回应架构评审"缺少拆分测量"）：逐进程工作集/私有工作集/私有字节 + 场景对照。
# 场景：
#   full     - 当前重写版完整 UI
#   blank    - 同一宿主 + 空白页（bin 副本，renderer/index.html 替换为最小空页）
#   electron - 原版 Electron（..\mate-tv-desktop\dist\win-unpacked）
# 用法: pwsh -File scripts/mem_profile.ps1 -Mode full|blank|electron [-Seconds 30]
param(
    [Parameter(Mandatory = $true)][ValidateSet("full", "blank", "electron")][string]$Mode,
    [int]$Seconds = 30
)
$ErrorActionPreference = "Stop"
$ROOT = Split-Path -Parent $PSScriptRoot
$OUT = Join-Path $ROOT "build\mem"
New-Item -ItemType Directory -Force -Path $OUT | Out-Null

Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class M {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string c, IntPtr t);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
}
"@

function Get-TreeIds([int]$RootPid) {
    $all = Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId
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
    return @($ids)
}

# 角色：WebView2/Electron 都用 --type=xxx 区分；helper 单独命名
function Get-Role($name, $cmd, $isRoot) {
    if ($isRoot) { return "root" }
    if ($name -eq "matetv-helper.exe") { return "helper" }
    if ($cmd) {
        if ($cmd -match "--type=([a-zA-Z-]+)") { return $Matches[1] }
    }
    return $name
}

function Sample([int[]]$Ids) {
    # 私有工作集来自性能计数器对象（按 IDProcess 精确匹配，同名多进程也可靠）
    $perf = @{}
    foreach ($p in (Get-CimInstance Win32_PerfFormattedData_PerfProc_Process -ErrorAction SilentlyContinue)) {
        $perf[[int]$p.IDProcess] = [int64]$p.WorkingSetPrivate
    }
    $rows = @()
    foreach ($id in $Ids) {
        $pr = Get-Process -Id $id -ErrorAction SilentlyContinue
        if (-not $pr) { continue }
        $ci = Get-CimInstance Win32_Process -Filter "ProcessId=$id" -ErrorAction SilentlyContinue
        $role = Get-Role $pr.ProcessName $ci.CommandLine ($id -eq $script:rootPid)
        $rows += [pscustomobject]@{
            Role   = $role
            Name   = $pr.ProcessName
            Pid    = $id
            WS_MB  = [math]::Round($pr.WorkingSet64 / 1MB, 1)
            PrivWS = [math]::Round(($perf[$id]) / 1MB, 1)
            PrivMB = [math]::Round($pr.PrivateMemorySize64 / 1MB, 1)
        }
    }
    return $rows
}

function Summarize($rows, $label) {
    $ws = ($rows | Measure-Object WS_MB -Sum).Sum
    $pw = ($rows | Measure-Object PrivWS -Sum).Sum
    $pv = ($rows | Measure-Object PrivMB -Sum).Sum
    Write-Host ("[{0}] procs={1} sumWS={2:n1}MB sumPrivWS={3:n1}MB sumPrivBytes={4:n1}MB" -f $label, $rows.Count, $ws, $pw, $pv)
    $rows | Sort-Object -Property WS_MB -Descending |
        Format-Table Role, Name, Pid, WS_MB, PrivWS, PrivMB -AutoSize | Out-String -Width 200 | Write-Host
    return [pscustomobject]@{ WS = $ws; PrivWS = $pw; Priv = $pv; Count = $rows.Count }
}

# ---------------- 启动 ----------------
Get-Process -Name MateTV, "MateTV Desktop", matetv-helper, msedgewebview2 -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -like "$ROOT*" -or $_.Path -like "*mate-tv-desktop*" } |
    ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 600

$sw = [System.Diagnostics.Stopwatch]::StartNew()
if ($Mode -eq "electron") {
    $appDir = Join-Path (Split-Path -Parent $ROOT) "mate-tv-desktop\dist\win-unpacked"
    $exe = Join-Path $appDir "MateTV Desktop.exe"
    if (-not (Test-Path $exe)) { Write-Host "[FAIL] 找不到原版: $exe"; exit 1 }
    $p = Start-Process -FilePath $exe -WorkingDirectory $appDir -PassThru
} else {
    $appDir = Join-Path $ROOT "bin"
    if ($Mode -eq "blank") {
        $appDir = Join-Path $ROOT "build\mem_blank"
        if (-not (Test-Path $appDir)) {
            Copy-Item -Recurse -Force (Join-Path $ROOT "bin") $appDir
        }
        # 最小空页：不加载任何脚本/样式，只验证宿主 + 渲染进程基础成本
        $blank = "<!doctype html><html><head><meta charset=`"utf-8`"><title>blank</title></head><body style=`"background:#000`"></body></html>"
        Set-Content -Path (Join-Path $appDir "renderer\index.html") -Value $blank -Encoding UTF8
    }
    $exe = Join-Path $appDir "MateTV.exe"
    $p = Start-Process -FilePath $exe -WorkingDirectory $appDir -PassThru
}
$script:rootPid = $p.Id

# 冷启动：等到主窗口就绪
$ready = 0
for ($i = 0; $i -lt 200; $i++) {
    Start-Sleep -Milliseconds 100
    $p.Refresh()
    if ($p.HasExited) { break }
    if ($p.MainWindowHandle -ne [IntPtr]::Zero) { $ready = $sw.Elapsed.TotalMilliseconds; break }
}
Write-Host ("[{0}] startup_to_window={1:n0}ms pid={2}" -f $Mode, $ready, $p.Id)

Start-Sleep -Seconds $Seconds

# 稳态 3 次采样（间隔 5s），记录峰值
$peakWS = 0; $peakPriv = 0; $last = $null
for ($k = 0; $k -lt 3; $k++) {
    $ids = Get-TreeIds -RootPid $p.Id
    $rows = Sample -Ids $ids
    $s = Summarize $rows ("t+{0}s" -f ($Seconds + $k * 5))
    if ($s.WS -gt $peakWS) { $peakWS = $s.WS }
    if ($s.PrivWS -gt $peakPriv) { $peakPriv = $s.PrivWS }
    $last = $s
    if ($k -lt 2) { Start-Sleep -Seconds 5 }
}

$gpu = Get-Counter "\GPU Adapter Memory(*)\Dedicated Usage" -ErrorAction SilentlyContinue
$gpuSum = 0
if ($gpu) { $gpuSum = ($gpu.CounterSamples | Measure-Object CookedValue -Sum).Sum / 1MB }

Write-Host ("[{0}] RESULT procs={1} steadyWS={2:n1}MB peakWS={3:n1}MB steadyPrivWS={4:n1}MB peakPrivWS={5:n1}MB steadyPrivBytes={6:n1}MB gpuDedicated(机内合计)={7:n1}MB" -f `
    $Mode, $last.Count, $last.WS, $peakWS, $last.PrivWS, $peakPriv, $last.Priv, $gpuSum)

# 退出时间
$t0 = [System.Diagnostics.Stopwatch]::StartNew()
if ($Mode -eq "electron") {
    $p.CloseMainWindow() | Out-Null
} else {
    $hwnd = [M]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($hwnd -ne [IntPtr]::Zero) { [M]::PostMessageW($hwnd, 0x8003, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null }
}
$exited = $p.WaitForExit(15000)
Write-Host ("[{0}] exit exited={1} in={2:n2}s" -f $Mode, $exited, $t0.Elapsed.TotalSeconds)
if (-not $exited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
Get-Process -Name matetv-helper -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "*mate-tv-desktoprst*" } |
    ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }