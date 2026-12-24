# 常驻活动度采集：静态桌面时进程树的 CPU 与 GPU 引擎利用率（回应"持续资源活动"质疑）。
# 用法: pwsh -File scripts/activity_profile.ps1 -Mode rewrite|electron [-Seconds 30]
param(
    [Parameter(Mandatory = $true)][ValidateSet("rewrite", "electron")][string]$Mode,
    [int]$Seconds = 30
)
$ErrorActionPreference = "Stop"
$ROOT = Split-Path -Parent $PSScriptRoot

Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class A {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string c, IntPtr t);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
}
"@

if ($Mode -eq "electron") {
    $appDir = Join-Path (Split-Path -Parent $ROOT) "mate-tv-desktop\dist\win-unpacked"
    $exe = Join-Path $appDir "MateTV Desktop.exe"
} else {
    $appDir = Join-Path $ROOT "bin"
    $exe = Join-Path $appDir "MateTV.exe"
}
Get-Process -Name MateTV, "MateTV Desktop", matetv-helper -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -like "*mate-tv-desktop*" } | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 600

$p = Start-Process -FilePath $exe -WorkingDirectory $appDir -PassThru
$hwnd = [IntPtr]::Zero
for ($i = 0; $i -lt 400; $i++) {
    Start-Sleep -Milliseconds 100
    if ($Mode -eq "rewrite") {
        $h = [A]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
        if ($h -ne [IntPtr]::Zero -and [A]::IsWindowVisible($h)) { $hwnd = $h; break }
    } else {
        $p.Refresh()
        if ($p.MainWindowHandle -ne [IntPtr]::Zero) { $hwnd = $p.MainWindowHandle; break }
    }
}
Write-Host ("[{0}] ready hwnd={1}" -f $Mode, $hwnd)
Start-Sleep -Seconds 3   # 首屏稳定后再开始采样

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

function TreeCpuMs([int[]]$Ids) {
    $sum = 0
    foreach ($id in $Ids) {
        $pr = Get-Process -Id $id -ErrorAction SilentlyContinue
        if ($pr) { $sum += $pr.TotalProcessorTime.TotalMilliseconds }
    }
    return $sum
}

$ids = Get-TreeIds -RootPid $p.Id
$cpu0 = TreeCpuMs $ids
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$gpuSamples = @()
$tSample0 = TreeCpuMs $ids
Start-Sleep -Seconds $Seconds
$ids = Get-TreeIds -RootPid $p.Id
$cpu1 = TreeCpuMs $ids
$elapsed = $sw.Elapsed.TotalSeconds

# GPU 引擎利用率（按实例名里的 pid 归属到本进程树）
$gpu = $null
try { $gpu = Get-Counter "\GPU Engine(*)\Utilization Percentage" -ErrorAction Stop } catch { }
$gpuAvg = 0.0; $gpuPeak = 0.0; $gpuInst = 0
if ($gpu) {
    foreach ($s in $gpu.CounterSamples) {
        if ($s.InstanceName -match "pid_(\d+)") {
            $procId = [int]$Matches[1]
            if ($ids -contains $procId) {
                $gpuAvg += [double]$s.CookedValue
                if ($s.CookedValue -gt $gpuPeak) { $gpuPeak = [double]$s.CookedValue }
                $gpuInst++
            }
        }
    }
}

$cpuPct = (($cpu1 - $cpu0) / ($elapsed * 1000.0)) * 100.0
$wsSum = 0
foreach ($id in $ids) {
    $pr = Get-Process -Id $id -ErrorAction SilentlyContinue
    if ($pr) { $wsSum += $pr.WorkingSet64 }
}
Write-Host ("[{0}] RESULT over={1:n1}s treeCpu={2:n0}ms avgCpu={3:n2}% gpuInstances={4} gpuUtilSum={5:n2}% gpuPeakEngine={6:n2}% treeWS={7:n1}MB" -f `
    $Mode, $elapsed, ($cpu1 - $cpu0), $cpuPct, $gpuInst, $gpuAvg, $gpuPeak, ($wsSum / 1MB))

if ($Mode -eq "rewrite" -and $hwnd -ne [IntPtr]::Zero) {
    [A]::PostMessageW($hwnd, 0x8003, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    $p.WaitForExit(10000) | Out-Null
} elseif (-not $p.HasExited) {
    Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
}
Get-Process -Name matetv-helper -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -like "*mate-tv-desktop*" } | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }