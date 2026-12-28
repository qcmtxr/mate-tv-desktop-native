# MateTV 中文安装路径回归测试
# 目的：安装目录含中文时，宿主脚本与桥接脚本必须仍能被读到。
#       （窄字符 fopen 会把 UTF-8 路径按 ANSI 代码页解释 → 读不到文件 → 界面不可用）
# 判定：① 进程不中途退出；② 主窗口可见；③ 本次新增日志里没有
#       "[webview] bridge.js load failed" / "[boot] missing file" / "cannot read host script"；
#       ④ 新增日志出现 "[boot] nav_done"（页面真的加载完，说明桥接脚本注入成功）。
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File scripts/chinese_path_test.ps1
param([string]$DestName = "中文安装路径", [switch]$NoCopy)
$ErrorActionPreference = "Stop"
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class Native {
    [DllImport("user32.dll")] public static extern IntPtr FindWindowW([MarshalAs(UnmanagedType.LPWStr)] string cls, IntPtr title);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", SetLastError=true)] public static extern bool PostMessageW(IntPtr h, int msg, IntPtr wp, IntPtr lp);
}
"@

$root = Join-Path $PSScriptRoot ".."
$src = Join-Path $root "bin"
$work = Join-Path $root "build\chinese-path-test"
$dst = Join-Path $work $DestName
$exe = Join-Path $dst "MateTV.exe"
$ud = Join-Path $work "userdata"
$log = Join-Path $env:LOCALAPPDATA "MateTVDesktop\native-host.log"
$WM_MT_QUIT = 0x00008003
$fail = 0

function Read-NewLog([long]$offset) {
    if (-not (Test-Path $log)) { return "" }
    $fs = [System.IO.File]::Open($log, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
    try {
        if ($offset -gt $fs.Length) { $offset = 0 }
        $null = $fs.Seek($offset, [System.IO.SeekOrigin]::Begin)
        $sr = New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8)
        return $sr.ReadToEnd()
    } finally { $fs.Close() }
}

# 单实例互斥体：已有实例在跑就直接失败（否则测的是别人）
$existing = Get-Process -Name "MateTV" -ErrorAction SilentlyContinue
if ($existing) { Write-Host "[FAIL] MateTV instance already running"; exit 1 }

if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Force -Path $dst | Out-Null
New-Item -ItemType Directory -Force -Path $ud | Out-Null
if ($NoCopy) { $dst = $src; $exe = Join-Path $dst "MateTV.exe" } else { Copy-Item -Path (Join-Path $src "*") -Destination $dst -Recurse -Force }
Write-Host "[setup] app root -> $dst"

$logOffset = 0
if (Test-Path $log) { $logOffset = (Get-Item $log).Length }

$env:SMOKE_TEST = "1"
$env:SMOKE_USERDATA = $ud
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath $exe -WorkingDirectory $dst -PassThru
Write-Host "[start] PID=$($p.Id) exe=$exe"

$hwnd = [IntPtr]::Zero
while ($sw.Elapsed.TotalSeconds -lt 25) {
    Start-Sleep -Milliseconds 500
    $p.Refresh()
    if ($p.HasExited) {
        Write-Host "[FAIL] process exited early code=$($p.ExitCode)"
        $fail = 1
        break
    }
    $hwnd = [Native]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($hwnd -ne [IntPtr]::Zero -and [Native]::IsWindowVisible($hwnd)) { break }
}

if ($fail -eq 0) {
    if ($hwnd -eq [IntPtr]::Zero -or -not [Native]::IsWindowVisible($hwnd)) {
        Write-Host "[FAIL] main window not visible in 25s (path read failure would end here)"
        $fail = 1
    } else {
        Write-Host ("[ok] main window visible ({0:n1}s)" -f $sw.Elapsed.TotalSeconds)
    }
}

Start-Sleep -Seconds 3
$newLog = Read-NewLog $logOffset
Write-Host "--- new log ---"
Write-Host $newLog

# 用 .Contains 而不是 -like：-like 把 [boot] 当成通配符字符类，匹配不到字面量
$badPatterns = @("[webview] bridge.js load failed", "[boot] missing file", "cannot read host script", "cannot boot")
foreach ($pat in $badPatterns) {
    if ($newLog.Contains($pat)) { Write-Host "[FAIL] log contains: $pat"; $fail = 1 }
}
if (-not $newLog.Contains("[boot] nav_done")) { Write-Host "[FAIL] no '[boot] nav_done' in new log"; $fail = 1 }

# 收尾：发退出消息，必要时强杀
if (-not $p.HasExited) {
    $h = [Native]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($h -ne [IntPtr]::Zero) { [Native]::PostMessageW($h, $WM_MT_QUIT, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null }
    if (-not $p.WaitForExit(10000)) { Write-Host "[FAIL] app did not exit within 10s after WM_MT_QUIT (exit hang)"; $fail = 1; Stop-Process -Id $p.Id -Force }
}
Remove-Item Env:SMOKE_TEST -ErrorAction SilentlyContinue
Remove-Item Env:SMOKE_USERDATA -ErrorAction SilentlyContinue
Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue

if ($fail -eq 0) { Write-Host "SUMMARY chinese_path_failures=0"; exit 0 }
Write-Host "SUMMARY chinese_path_failures=1"
exit 1
