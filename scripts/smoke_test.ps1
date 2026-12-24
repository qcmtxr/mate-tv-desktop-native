# MateTV smoke test: start -> verify process/window -> screenshot -> graceful quit -> check log
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File scripts/smoke_test.ps1
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class Native {
    [DllImport("user32.dll")] public static extern IntPtr FindWindowW([MarshalAs(UnmanagedType.LPWStr)] string cls, IntPtr title);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", SetLastError=true)] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
    public struct RECT { public int L, T, R, B; }
}
"@

$bin = Join-Path $PSScriptRoot "..\bin"
$exe = Join-Path $bin "MateTV.exe"
$WM_MT_QUIT = 0x00008003  # WM_APP + 3

# Single-instance mutex: fail fast if a stale instance is running
$existing = Get-Process -Name "MateTV" -ErrorAction SilentlyContinue
if ($existing) { Write-Host "[FAIL] MateTV instance already running"; exit 1 }

$sw = [System.Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru
Write-Host "[start] PID=$($p.Id)"

# 1) Process + main window ready (max 20s)
$hwnd = [IntPtr]::Zero
while ($sw.Elapsed.TotalSeconds -lt 20) {
    Start-Sleep -Milliseconds 500
    $p.Refresh()
    if ($p.HasExited) { Write-Host "[FAIL] process exited early code=$($p.ExitCode)"; exit 1 }
    $hwnd = [Native]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($hwnd -ne [IntPtr]::Zero -and [Native]::IsWindowVisible($hwnd)) { break }
}
if ($hwnd -eq [IntPtr]::Zero) { Write-Host "[FAIL] main window not ready in 20s"; Stop-Process -Id $p.Id -Force; exit 1 }
Write-Host ("[ok] main window ready ({0:n1}s)" -f $sw.Elapsed.TotalSeconds)

# 2) Sample memory after 8s of stable running
Start-Sleep -Seconds 8
$p.Refresh()
$wsMB = $p.WorkingSet64 / 1MB
$pmMB = $p.PagedMemorySize64 / 1MB
Write-Host ("[ok] running WorkingSet={0:n1}MB PagedMemory={1:n1}MB Threads={2}" -f $wsMB, $pmMB, $p.Threads.Count)

# 3) Window screenshot (saved to build\)
$r = New-Object Native+RECT
[Native]::GetWindowRect($hwnd, [ref]$r) | Out-Null
$w = [Math]::Max(1, $r.R - $r.L); $h = [Math]::Max(1, $r.B - $r.T)
$bmp = New-Object System.Drawing.Bitmap($w, $h)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
$shot = Join-Path $PSScriptRoot "..\build\smoke_window.png"
$bmp.Save($shot, [System.Drawing.Imaging.ImageFormat]::Png)
$g.Dispose(); $bmp.Dispose()
Write-Host "[ok] window screenshot -> $shot (${w}x${h})"

# 4) Graceful quit via WM_MT_QUIT (max 10s)
[Native]::PostMessageW($hwnd, $WM_MT_QUIT, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
$exited = $p.WaitForExit(10000)
if (-not $exited) {
    Write-Host "[FAIL] did not exit within 10s after WM_MT_QUIT, force killing"
    Stop-Process -Id $p.Id -Force
    exit 1
}
Write-Host ("[ok] graceful exit code={0} ({1:n1}s)" -f $p.ExitCode, $sw.Elapsed.TotalSeconds)

# 5) Log tail
$log = Join-Path $env:LOCALAPPDATA "MateTVDesktop\native-host.log"
if (Test-Path $log) { Write-Host "--- native-host.log tail ---"; Get-Content $log -Tail 12 }
exit 0
