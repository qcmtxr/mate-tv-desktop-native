# 运行时验证：助手进程崩溃后的重启与退出行为（NativeHelper watchdog 路径）
# 用法: powershell -NoProfile -ExecutionPolicy Bypass -File scripts/crash_restart_test.ps1
$ErrorActionPreference = "Stop"
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class W {
    [DllImport("user32.dll")] public static extern IntPtr FindWindowW([MarshalAs(UnmanagedType.LPWStr)] string cls, IntPtr title);
    [DllImport("user32.dll", SetLastError=true)] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
}
"@
$WM_MT_QUIT = 0x00008003
$bin = Join-Path $PSScriptRoot "..\bin"
$exe = Join-Path $bin "MateTV.exe"

Get-Process -Name "MateTV","matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object {
    Write-Host "[clean] killing stale $($_.ProcessName) pid=$($_.Id)"; Stop-Process -Id $_.Id -Force
    Start-Sleep -Milliseconds 500
}

$p = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru
Write-Host "[start] MateTV pid=$($p.Id)"
$sw = [System.Diagnostics.Stopwatch]::StartNew()

# 1) 等助手进程出现
$helper = $null
while ($sw.Elapsed.TotalSeconds -lt 25) {
    Start-Sleep -Milliseconds 500
    $helper = Get-Process -Name "matetv-helper" -ErrorAction SilentlyContinue
    if ($helper) { break }
}
if (-not $helper) { Write-Host "[FAIL] helper never started"; Stop-Process -Id $p.Id -Force; exit 1 }
$hpid = $helper.Id
Write-Host ("[ok] helper pid={0} ({1:n1}s)" -f $hpid, $sw.Elapsed.TotalSeconds)

Start-Sleep -Seconds 3
# 2) 模拟助手崩溃
Stop-Process -Id $hpid -Force
Write-Host "[kill] helper $hpid killed, waiting 10s for auto-restart (backoff 4s)"
$restarted = $null
$t0 = [System.Diagnostics.Stopwatch]::StartNew()
while ($t0.Elapsed.TotalSeconds -lt 10) {
    Start-Sleep -Milliseconds 500
    $restarted = Get-Process -Name "matetv-helper" -ErrorAction SilentlyContinue
    if ($restarted -and $restarted.Id -ne $hpid) { break }
    $restarted = $null
}
if ($restarted) {
    Write-Host ("[ok] helper restarted pid={0} after {1:n1}s" -f $restarted.Id, $t0.Elapsed.TotalSeconds)
} else {
    Write-Host "[FAIL] helper NOT restarted within 10s"
}

# 3) 退出是否仍然可行（若 watchdog 持有 lifecycleMu_，stop() 会阻塞）
$hwnd = [IntPtr]::Zero
$tw = [System.Diagnostics.Stopwatch]::StartNew()
while ($tw.Elapsed.TotalSeconds -lt 10) {
    $hwnd = [W]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($hwnd -ne [IntPtr]::Zero) { break }
    Start-Sleep -Milliseconds 300
}
if ($hwnd -eq [IntPtr]::Zero) { Write-Host "[FAIL] main window gone"; Stop-Process -Id $p.Id -Force; exit 1 }
[W]::PostMessageW($hwnd, $WM_MT_QUIT, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
$exited = $p.WaitForExit(12000)
if ($exited) { Write-Host ("[ok] graceful exit code={0}" -f $p.ExitCode) }
else {
    Write-Host "[FAIL] quit HUNG >12s after helper crash (stop() blocked)"
    Stop-Process -Id $p.Id -Force
}
Get-Process -Name "matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }
$log = Join-Path $env:LOCALAPPDATA "MateTVDesktop\native-host.log"
if (Test-Path $log) { Write-Host "--- log tail ---"; Get-Content $log -Tail 10 }
exit 0