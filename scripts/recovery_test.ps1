# WebView2 进程故障恢复测试：按故障类型分别验证恢复策略与业务状态。
# 用法: powershell -NoProfile -ExecutionPolicy Bypass -File scripts\recovery_test.ps1 -Case browser [-WithMedia]
# 退出用 WM_MT_QUIT（0x8003）：WM_CLOSE 在本应用里是最小化到托盘，不是退出。
param(
    [ValidateSet("render", "browser", "browser-close", "repeat", "gpu", "normal", "settings", "settings-race", "gaveup")]
    [string]$Case = "browser",
    [switch]$WithMedia,
    [string]$MediaCmd = ""
)
$ErrorActionPreference = "Stop"
$ROOT = Split-Path -Parent $PSScriptRoot
$BIN = Join-Path $ROOT "bin"
$EXE = Join-Path $BIN "MateTV.exe"
$OUT = Join-Path $ROOT "build\recovery"
$LOG = Join-Path $env:LOCALAPPDATA "MateTVDesktop\native-host.log"
New-Item -ItemType Directory -Force -Path $OUT | Out-Null

Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public class R {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, IntPtr t);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  // 判断窗口归属：窗口句柄会被新进程复用，发退出前必须核对 pid，否则会误杀重启后的实例
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  // 原生失败提示取证：窗口是置底的全屏窗口，CopyFromScreen 会抓到别的窗口，
  // PrintWindow + PW_RENDERFULLCONTENT 才能拿到窗口自身内容（含被遮挡时）
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  // 测试会临时改动置底全屏窗口的几何，收尾必须强制重绘桌面，否则壁纸上会留下未重绘的深色残块
  [DllImport("user32.dll")] public static extern bool RedrawWindow(IntPtr h, IntPtr r, IntPtr rg, uint flags);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
}
"@

$script:fail = 0
function Check([string]$name, [bool]$ok, [string]$detail) {
    if ($ok) { Write-Host ("OK   " + $name + "  " + $detail) }
    else { Write-Host ("FAIL " + $name + "  " + $detail); $script:fail++ }
}

# 读取 DOM 快照（ExecuteScript 返回的是双重编码字符串）
function ReadSnap([string]$path) {
    if (-not (Test-Path $path)) { return $null }
    $j = Get-Content $path -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($j -is [string]) { $j = $j | ConvertFrom-Json }
    return $j
}

# 只对指定进程自己的窗口发 WM_MT_QUIT。不能用"上一次找到的句柄"：
# 前一个实例退出后句柄会被下一个实例复用，直接 PostMessage 会打死刚起来的新实例。
function QuitProcess($proc) {
    if (-not $proc) { return $true }
    try { $proc.Refresh() } catch { return $true }
    if ($proc.HasExited) { return $true }
    $h = [R]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($h -ne [IntPtr]::Zero) {
        $ownerPid = [uint32]0
        [void][R]::GetWindowThreadProcessId($h, [ref]$ownerPid)
        if ([int]$ownerPid -eq $proc.Id) {
            [void][R]::PostMessageW($h, 0x8003, [IntPtr]::Zero, [IntPtr]::Zero)
        } else {
            Write-Host ("INFO quit: window owned by pid " + $ownerPid + ", not " + $proc.Id + " (skip post)")
        }
    }
    [void]$proc.WaitForExit(12000)
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force; [void]$proc.WaitForExit(5000) }
    return $proc.HasExited
}

# 每次运行前清掉本 case 的历史产物。否则 Test-Path 轮询与快照断言会读到上一次的文件，
# 形成"永远通过"的假验证（曾因此漏掉重启实例 0.8 秒就被打死的问题）。
function ClearCaseArtifacts([string]$name) {
    foreach ($pat in @("$name-dom*", "$name-restart-dom*", "$name-before.png", "$name-after.png", "$name-log.txt")) {
        Get-ChildItem -Path $OUT -Filter $pat -ErrorAction SilentlyContinue |
            Remove-Item -Force -ErrorAction SilentlyContinue
    }
}

function Shot([string]$path) {
    $hwnd = [R]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($hwnd -eq [IntPtr]::Zero) { return $null }
    $r = New-Object R+RECT
    if (-not [R]::GetWindowRect($hwnd, [ref]$r)) { return $null }
    $w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
    if ($w -le 0 -or $h -le 0) { return $null }
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($r.Left, $r.Top, 0, 0, (New-Object System.Drawing.Size $w, $h))
    $g.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    return $path
}

# PrintWindow 抓窗口自身内容：界面进程已死时唯一可用的取证方式（不受遮挡与置底影响）
function ShotWindow([string]$path) {
    $h = [R]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($h -eq [IntPtr]::Zero) { return $null }
    $r = New-Object R+RECT
    if (-not [R]::GetWindowRect($h, [ref]$r)) { return $null }
    $w = $r.Right - $r.Left; $ht = $r.Bottom - $r.Top
    if ($w -le 0 -or $ht -le 0) { return $null }
    $bmp = New-Object System.Drawing.Bitmap $w, $ht
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    $ok = [R]::PrintWindow($h, $hdc, 2)
    $g.ReleaseHdc($hdc)
    $g.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    Write-Host ("INFO printwindow ok=" + $ok + " size=" + $w + "x" + $ht)
    return $path
}

# 画面分类：深底 + 浅色文字 = 原生失败提示；其余 = 正常界面内容
function Probe([string]$png, [string]$expect) {
    if (-not $png) { return $false }
    $out = & python (Join-Path $ROOT "scripts\png_probe.py") $png "--expect" $expect 2>&1
    $text = ($out | ForEach-Object { "$_" }) -join " "
    foreach ($line in $out) { Write-Host ("INFO probe " + $line) }
    return ($text -match "OK expect=")
}

# 日志只读本次运行新增的部分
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
        Browser   = @($wv | Where-Object { $_.CommandLine -notmatch "--type=" }) | Select-Object -First 1
        Renderers = @($wv | Where-Object { $_.CommandLine -match "--type=renderer" })
        Gpu       = @($wv | Where-Object { $_.CommandLine -match "--type=gpu-process" }) | Select-Object -First 1
        Utility   = @($wv | Where-Object { $_.CommandLine -match "--type=utility" })
    }
}

function WaitWindow([int]$ms) {
    $deadline = (Get-Date).AddMilliseconds($ms)
    while ((Get-Date) -lt $deadline) {
        $h = [R]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
        if ($h -ne [IntPtr]::Zero) { return $h }
        Start-Sleep -Milliseconds 150
    }
    return [IntPtr]::Zero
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

# ---------- 启动 ----------
Get-Process -Name "MateTV", "matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }
Start-Sleep -Milliseconds 700
ClearCaseArtifacts $Case
if ($WithMedia) {
    $env:SMOKE_TEST = "1"
    $env:SMOKE_MEDIA = "1"
    # 媒体场景：抓两轮 DOM 快照（导航完成后 0.6s / 2.5s），重建后会另存 *_rN 版本
    $env:MATE_VERIFY_SHOTS = (Join-Path $OUT "$Case-dom0.png@600") + ";" + (Join-Path $OUT "$Case-dom1.png@2500")
    if ($MediaCmd) { $env:MATE_VERIFY_MEDIA_CMD = $MediaCmd }
}
if ($Case -eq "gaveup") {
    # 打到自动恢复上限，验证"WebView 已销毁、页面完全不可用"时原生提示仍可见，
    # 以及经托盘菜单入口（同一个 userRetry）恢复后业务真的回来。
    $env:MATE_VERIFY_SHOTS = (Join-Path $OUT "$Case-dom0.png@1500")
}
if ($Case -eq "settings" -or $Case -eq "settings-race") {
    # 隔离 userData，避免污染真实配置
    $ud = Join-Path $OUT "userdata-$Case"
    if (Test-Path $ud) { Remove-Item -Recurse -Force $ud }
    New-Item -ItemType Directory -Force -Path $ud | Out-Null
    $env:SMOKE_TEST = "1"
    $env:SMOKE_USERDATA = $ud
    if ($Case -eq "settings") {
        $env:MATE_VERIFY_SETTING_PROBE = "lyrics=0"
    } else {
        # 连续快速切换：同一 key 写两次（0→1），另一个 key 写一次，验证不丢失、不互相覆盖
        $env:MATE_VERIFY_SETTING_PROBE = "lyrics=0,glow=0,lyrics=1"
    }
    $env:MATE_VERIFY_SHOTS = (Join-Path $OUT "$Case-dom0.png@1200") + ";" + (Join-Path $OUT "$Case-dom1.png@2600")
}
$mark = LogMark
$p = Start-Process -FilePath $EXE -WorkingDirectory $BIN -PassThru
$hwnd = WaitWindow 20000
Check "window.created" ($hwnd -ne [IntPtr]::Zero) "pid=$($p.Id) hwnd=$hwnd"
if ($hwnd -eq [IntPtr]::Zero) { exit 1 }
Start-Sleep -Seconds 4
[void][R]::SetForegroundWindow($hwnd)
Start-Sleep -Milliseconds 700
$before = Shot (Join-Path $OUT "$Case-before.png")
$procs0 = WaitWebView $p.Id 5000
Check "webview.browser.found" ($null -ne $procs0.Browser) ("pid=" + $(if ($procs0.Browser) { $procs0.Browser.ProcessId } else { 0 }))
Check "webview.renderer.found" ($procs0.Renderers.Count -gt 0) ("count=" + $procs0.Renderers.Count)

$killed = ""
switch ($Case) {
    "render" {
        $killed = $procs0.Renderers[0].ProcessId
        Stop-Process -Id $killed -Force
        Start-Sleep -Seconds 6
    }
    "browser" {
        $killed = $procs0.Browser.ProcessId
        Stop-Process -Id $killed -Force
        Start-Sleep -Seconds 8
    }
    "repeat" {
        for ($i = 1; $i -le 3; $i++) {
            $pp = WvProcs $p.Id
            if (-not $pp.Browser) { Write-Host "INFO repeat: no browser process before round $i"; break }
            $killed = $pp.Browser.ProcessId
            Write-Host ("INFO repeat: killing browser round $i pid=$killed")
            Stop-Process -Id $killed -Force
            Start-Sleep -Seconds 9
        }
    }
    "gpu" {
        if ($procs0.Gpu) {
            $killed = $procs0.Gpu.ProcessId
            Stop-Process -Id $killed -Force
            Start-Sleep -Seconds 6
        } else { Write-Host "INFO no gpu process" }
    }
    "browser-close" {
        # 重建过程中主动关闭：先杀浏览器进程，立刻请求退出
        $killed = $procs0.Browser.ProcessId
        Stop-Process -Id $killed -Force
        Start-Sleep -Milliseconds 250
        $exited = QuitProcess $p
        Check "close.exits.promptly" $exited ("exitCode=" + $(if ($exited) { $p.ExitCode } else { "timeout" }))
    }
    "normal" {
        $exited = QuitProcess $p
        Check "normal.exits.promptly" $exited ("exitCode=" + $(if ($exited) { $p.ExitCode } else { "timeout" }))
    }
    "gaveup" {
        # 阶段 1：连续 3 次浏览器进程退出，第 3 次应被上限拒绝
        for ($i = 1; $i -le 3; $i++) {
            $pp = WaitWebView $p.Id 8000
            if (-not $pp.Browser) { Write-Host "INFO gaveup: no browser process before round $i"; break }
            $killed = $pp.Browser.ProcessId
            Write-Host ("INFO gaveup: kill browser round $i pid=$killed")
            Stop-Process -Id $killed -Force
            Start-Sleep -Seconds 8
        }
        # 放弃后宿主必须销毁失效控件并画原生提示：等这条日志出现
        $deadline = (Get-Date).AddSeconds(12)
        while ((Get-Date) -lt $deadline) {
            if ((LogSince $mark) -match "failure screen painted") { break }
            Start-Sleep -Milliseconds 200
        }
        Start-Sleep -Milliseconds 400
        $script:givenUpBrowser = (WvProcs $p.Id).Browser
        $script:givenUpRenderers = (WvProcs $p.Id).Renderers.Count
        $shotFail = ShotWindow (Join-Path $OUT "$Case-fail.png")
        $failKind = Probe $shotFail "fail-screen"

        # 阶段 2：改尺寸 + 最小化/恢复后提示仍要完整显示
        $h = [R]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
        # 改尺寸但不挪位置：验证完必须还原原始几何，否则桌面上会留下未被重绘的窗口区域
        $orig = New-Object R+RECT
        [void][R]::GetWindowRect($h, [ref]$orig)
        [void][R]::SetWindowPos($h, [IntPtr]::Zero, $orig.Left, $orig.Top, 1280, 720, 0x0014)
        Start-Sleep -Milliseconds 800
        $shotResized = ShotWindow (Join-Path $OUT "$Case-fail-resized.png")
        $resizeKind = Probe $shotResized "fail-screen"

        [void][R]::ShowWindow($h, 6)   # SW_MINIMIZE
        Start-Sleep -Milliseconds 700
        [void][R]::ShowWindow($h, 9)   # SW_RESTORE
        Start-Sleep -Milliseconds 900
        $shotRestored = ShotWindow (Join-Path $OUT "$Case-fail-restored.png")
        $restoreKind = Probe $shotRestored "fail-screen"

        # 还原几何（回到测试前的全屏原位），再继续后面的手动恢复
        [void][R]::SetWindowPos($h, [IntPtr]::Zero, $orig.Left, $orig.Top,
                                $orig.Right - $orig.Left, $orig.Bottom - $orig.Top, 0x0014)
        Start-Sleep -Milliseconds 600

        # 阶段 3：经托盘菜单同一个入口手动重试；连发两次验证"恢复中拒绝重复点击"
        [void][R]::PostMessageW($h, 0x8005, [IntPtr]::Zero, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 80
        [void][R]::PostMessageW($h, 0x8005, [IntPtr]::Zero, [IntPtr]::Zero)
        $deadline = (Get-Date).AddSeconds(15)
        while ((Get-Date) -lt $deadline) {
            $l = LogSince $mark
            if ($l -match "rebuild complete") { break }
            Start-Sleep -Milliseconds 250
        }
        Start-Sleep -Seconds 4
        $shotRecovered = ShotWindow (Join-Path $OUT "$Case-recovered.png")
        $recoveredKind = Probe $shotRecovered "normal"
        $script:gaveupPhase = @{
            Fail     = $failKind
            Resized  = $resizeKind
            Restored = $restoreKind
            Recovered = $recoveredKind
            ShotFail = $shotFail
        }
    }
    "settings" {
        Start-Sleep -Milliseconds 1200
        $killed = $procs0.Browser.ProcessId
        Stop-Process -Id $killed -Force
        Start-Sleep -Seconds 8
    }
    "settings-race" {
        # 故障发生在保存过程中：等第一帧快照出现（此时 burst 刚发出），立刻杀进程，
        # 覆盖宿主 250ms 防抖窗口内的写入。
        $snap0 = Join-Path $OUT "$Case-dom0.png.json"
        $deadline = (Get-Date).AddSeconds(20)
        while ((Get-Date) -lt $deadline -and -not (Test-Path $snap0)) { Start-Sleep -Milliseconds 50 }
        $killed = $procs0.Browser.ProcessId
        Stop-Process -Id $killed -Force
        Start-Sleep -Seconds 8
    }
}
Write-Host ("INFO killed=" + $killed)

# ---------- 观测 ----------
$p.Refresh()
$alive = -not $p.HasExited
$hwnd2 = [R]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
$after = $null
if ($alive -and $hwnd2 -ne [IntPtr]::Zero) {
    [void][R]::SetForegroundWindow($hwnd2)
    Start-Sleep -Milliseconds 600
    $after = Shot (Join-Path $OUT "$Case-after.png")
}
$log = LogSince $mark
$logFile = Join-Path $OUT "$Case-log.txt"
$log | Set-Content -LiteralPath $logFile

$rebuildBegins = ([regex]::Matches($log, "rebuild begin")).Count
$rebuildDone = ([regex]::Matches($log, "rebuild complete")).Count
$reloadRender = ([regex]::Matches($log, "reload render process")).Count
$refused = ([regex]::Matches($log, "retry limit|gave up|rebuild refused|refused after max")).Count
$procFailed = ([regex]::Matches($log, "process failed|process-failed")).Count

switch ($Case) {
    "render" {
        Check "recover.app.alive" ($alive -and $hwnd2 -ne [IntPtr]::Zero) "alive=$alive hwnd=$hwnd2"
        Check "recover.render.reloaded" ($reloadRender -ge 1) "reloadRender=$reloadRender"
        Check "recover.render.no.rebuild" ($rebuildBegins -eq 0) "rebuildBegins=$rebuildBegins"
    }
    "browser" {
        Check "recover.app.alive" ($alive -and $hwnd2 -ne [IntPtr]::Zero) "alive=$alive hwnd=$hwnd2"
        Check "recover.browser.rebuilt.once" ($rebuildBegins -eq 1) "rebuildBegins=$rebuildBegins done=$rebuildDone"
        Check "recover.browser.completed" ($rebuildDone -ge 1) "done=$rebuildDone"
        Check "recover.browser.window.visible" ([R]::IsWindowVisible($hwnd2)) ""
        if ($MediaCmd) {
            # 命令探针：首轮抓图时发一次 toggle，重建后再发一次。
            # 重建后的新页面读到 paused 说明命令真的到了媒体层（不是只改按钮外观）；
            # 重建后再 toggle 能切回 playing，说明恢复后命令只执行一次（无重复监听）。
            $d0 = ReadSnap (Join-Path $OUT "$Case-dom0.png.json")
            $r0 = ReadSnap (Join-Path $OUT "$Case-dom0_r1.png.json")
            $r1 = ReadSnap (Join-Path $OUT "$Case-dom1_r1.png.json")
            Check "media.command.reached.media.layer" (
                $null -ne $d0 -and $d0.music.cls -match "is-playing" -and
                $null -ne $r0 -and $r0.music.cls -match "is-paused") (
                "dom0=" + $(if ($d0) { $d0.music.cls } else { "<no snap>" }) +
                " dom0_r1=" + $(if ($r0) { $r0.music.cls } else { "<no snap>" }))
            Check "media.command.after.rebuild" ($null -ne $r1 -and $r1.music.cls -match "is-playing") (
                "dom1_r1.cls=" + $(if ($r1) { $r1.music.cls } else { "<no snap>" }))
        }
    }
    "repeat" {
        Check "repeat.bounded" ($rebuildBegins -le 2) "rebuildBegins=$rebuildBegins"
        Check "repeat.gaveup.clear" ($refused -ge 1) "refusedLogs=$refused"
        Check "repeat.app.state.sane" ($alive -or $p.HasExited) "alive=$alive"
    }
    "gaveup" {
        $phase = $script:gaveupPhase
        $accepted = ([regex]::Matches($log, "user retry accepted")).Count
        $dedup = ([regex]::Matches($log, "rebuild already in progress")).Count
        Check "gaveup.app.alive" ($alive -and $hwnd2 -ne [IntPtr]::Zero) "alive=$alive hwnd=$hwnd2"
        # 页面完全不可用：浏览器与渲染进程都没了（不是"只是没显示"）
        Check "gaveup.webview.gone" ($null -eq $script:givenUpBrowser -and $script:givenUpRenderers -eq 0) (
            "browser=" + $(if ($script:givenUpBrowser) { $script:givenUpBrowser.ProcessId } else { 0 }) +
            " renderers=" + $script:givenUpRenderers)
        Check "gaveup.dead.control.torn.down" ($log -match "tearing down dead webview") ""
        Check "gaveup.failure.screen.painted" ($log -match "failure screen painted") ""
        Check "gaveup.screen.visible" $phase.Fail "class=fail-screen expected"
        Check "gaveup.screen.after.resize" $phase.Resized "1280x720"
        Check "gaveup.screen.after.minimize" $phase.Restored "minimize+restore"
        # 手动重试：只接受一次，连点第二次被拒绝
        Check "gaveup.retry.accepted.once" ($accepted -eq 1) "accepted=$accepted"
        Check "gaveup.retry.dedup" ($dedup -ge 1) "inProgressLogs=$dedup"
        Check "gaveup.rebuild.completed" ($rebuildDone -ge 1) "done=$rebuildDone"
        Check "gaveup.recovered.screen" $phase.Recovered "class=normal expected"
        # 页面真的回来了：重建后的 DOM 快照里有音乐卡片
        $snaps = @(Get-ChildItem -Path $OUT -Filter "$Case-dom0_r*.png.json" -ErrorAction SilentlyContinue |
                   Sort-Object LastWriteTime -Descending)
        $snap = if ($snaps.Count -gt 0) { ReadSnap $snaps[0].FullName } else { $null }
        Check "gaveup.recovered.page" ($null -ne $snap -and $snap.music.present -eq $true) (
            "snap=" + $(if ($snaps.Count -gt 0) { $snaps[0].Name } else { "<none>" }) +
            " music=" + $(if ($snap) { $snap.music.cls } else { "<no snap>" }))
    }
    "gpu" {
        Check "gpu.no.rebuild" ($rebuildBegins -eq 0) "rebuildBegins=$rebuildBegins"
        Check "gpu.no.render.reload" ($reloadRender -eq 0) "reloadRender=$reloadRender"
        Check "gpu.app.alive" $alive "alive=$alive"
        Write-Host ("INFO gpu.processFailedLogs=" + $procFailed)
    }
    "browser-close" {
        Check "close.no.window.recreated" ((-not $alive) -or ($hwnd2 -eq [IntPtr]::Zero)) "alive=$alive hwnd=$hwnd2 begins=$rebuildBegins done=$rebuildDone"
    }
    "normal" {
        Check "normal.no.recovery" ($rebuildBegins -eq 0 -and $reloadRender -eq 0) "begins=$rebuildBegins reload=$reloadRender"
        Check "normal.no.window.recreated" ((-not $alive) -or ($hwnd2 -eq [IntPtr]::Zero)) "alive=$alive hwnd=$hwnd2"
    }
    "settings" {
        Check "settings.rebuilt.once" ($rebuildBegins -eq 1) "rebuildBegins=$rebuildBegins done=$rebuildDone"
        Check "settings.app.alive" $alive "alive=$alive"
    }
    "settings-race" {
        Check "race.rebuilt.once" ($rebuildBegins -eq 1) "rebuildBegins=$rebuildBegins done=$rebuildDone"
        Check "race.app.alive" $alive "alive=$alive"
    }
}

if ($before -and $after -and $Case -ne "gaveup") {
    $r = & python (Join-Path $ROOT "scripts\png_diff.py") $before $after "0.02" 2>&1
    Write-Host ("INFO pixel " + ($r -join " "))
}

# DOM 快照：音乐卡片是否拿回状态（present/name/cover/进度/按钮）
Get-ChildItem -Path $OUT -Filter "$Case-dom*.json" -ErrorAction SilentlyContinue | ForEach-Object {
    # 快照是 ExecuteScript 的字符串结果，属双重编码：先解出字符串再解析
    $j = Get-Content $_.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($j -is [string]) { $j = $j | ConvertFrom-Json }
    $m = $j.music
    if ($null -eq $m) { Write-Host ("INFO dom " + $_.Name + " music=<none>") }
    else { Write-Host ("INFO dom " + $_.Name + " music=" + ($m | ConvertTo-Json -Compress -Depth 4)) }
    if ($null -ne $j.settings) {
        Write-Host ("INFO dom " + $_.Name + " settings=" + ($j.settings | ConvertTo-Json -Compress -Depth 3) +
                    " probe=" + $j.settingProbe)
    }
}

# 设置持久化：重建后仍读到探针写入的值，重启后再验证一次
if ($Case -eq "settings-race") {
    # 连续快速切换 + 故障发生在保存过程中：最终值必须完整落盘（lyrics=true、glow=false），
    # 不能被乱序或中途崩溃写成半套状态。
    $r0 = ReadSnap (Join-Path $OUT "$Case-dom0_r1.png.json")
    $r1 = ReadSnap (Join-Path $OUT "$Case-dom1_r1.png.json")
    $afterRace = if ($null -ne $r1) { $r1 } else { $r0 }   # 第二帧缺帧时退回重建后首帧，值口径相同
    Check "race.burst.merged" (
        $null -ne $afterRace -and $afterRace.settings.lyrics -eq $true -and $afterRace.settings.glow -eq $false) (
        "lyrics=" + $(if ($afterRace) { $afterRace.settings.lyrics } else { "<no snap>" }) +
        " glow=" + $(if ($afterRace) { $afterRace.settings.glow } else { "<no snap>" }))
    $cfgPath = Join-Path (Join-Path $OUT "userdata-$Case") "config.json"
    Check "race.persisted.file" (Test-Path $cfgPath) $cfgPath
    if (Test-Path $cfgPath) {
        $disk = Get-Content $cfgPath -Raw -Encoding UTF8 | ConvertFrom-Json
        Check "race.disk.consistent" ($disk.lyrics -eq $true -and $disk.glow -eq $false) (
            "disk.lyrics=" + $disk.lyrics + " disk.glow=" + $disk.glow)
    }
}

if ($Case -eq "settings") {
    $initial = ReadSnap (Join-Path $OUT "$Case-dom0.png.json")
    $after = ReadSnap (Join-Path $OUT "$Case-dom0_r1.png.json")
    # 探针在抓图时写下 lyrics=false：首次快照仍是默认 true，重建后的快照必须读到 false
    Check "settings.initial.read" ($null -ne $initial -and $initial.settings.lyrics -eq $true) (
        "dom0.lyrics=" + $(if ($initial) { $initial.settings.lyrics } else { "<no snap>" }))
    Check "settings.survives.rebuild" ($null -ne $after -and $after.settings.lyrics -eq $false) (
        "after.lyrics=" + $(if ($after) { $after.settings.lyrics } else { "<no snap>" }))
    $cfgPath = Join-Path (Join-Path $OUT "userdata-settings") "config.json"
    Check "settings.persisted.file" (Test-Path $cfgPath) $cfgPath
    if (Test-Path $cfgPath) {
        $disk = Get-Content $cfgPath -Raw -Encoding UTF8 | ConvertFrom-Json
        Check "settings.disk.lyrics.false" ($disk.lyrics -eq $false) ("disk.lyrics=" + $disk.lyrics)
    }

    # 阶段 B：退出重启，验证跨进程读回
    $firstExited = QuitProcess $p
    Check "settings.first.instance.exited" $firstExited ("exitCode=" + $(if ($firstExited) { $p.ExitCode } else { "alive" }))
    Start-Sleep -Milliseconds 800
    # 重启快照必须由本次新实例生成：先删旧文件，再按"文件晚于启动时刻"轮询。
    # 否则 Test-Path 会被上一次运行留下的文件立即满足，验证等于没做（曾因此漏掉新实例 0.8s 就被打死）。
    $restartSnap = Join-Path $OUT "$Case-restart-dom0.png.json"
    Remove-Item $restartSnap -Force -ErrorAction SilentlyContinue
    $env:MATE_VERIFY_SHOTS = (Join-Path $OUT "$Case-restart-dom0.png@1500")
    $p2 = Start-Process -FilePath $EXE -WorkingDirectory $BIN -PassThru
    $startedAt = (Get-Date)
    $h2 = WaitWindow 20000
    $deadline = (Get-Date).AddSeconds(25)
    while ((Get-Date) -lt $deadline) {
        if (Test-Path $restartSnap) { break }
        if ($p2.HasExited) { break }
        Start-Sleep -Milliseconds 200
    }
    $rs = ReadSnap $restartSnap
    Check "settings.restart.snap.fresh" ($null -ne $rs) (
        "exists=" + (Test-Path $restartSnap) + " p2alive=" + (-not $p2.HasExited))
    Check "settings.survives.restart" ($null -ne $rs -and $rs.settings.lyrics -eq $false) (
        "restart.lyrics=" + $(if ($rs) { $rs.settings.lyrics } else { "<no snap>" }))
    Check "settings.restart.window" ($h2 -ne [IntPtr]::Zero) "hwnd=$h2"
    $secondExited = QuitProcess $p2
    Check "settings.restart.exited" $secondExited ("exitCode=" + $(if ($secondExited) { $p2.ExitCode } else { "alive" }))
}

# ---------- 收尾 ----------
# 只对本次启动的进程发退出，并逐个核对窗口归属；不要用陈旧的 $alive/$hwnd2，
# 否则重启阶段的新实例可能被旧句柄复用后的消息直接打死。
[void](QuitProcess $p)
if (Get-Variable -Name p2 -ErrorAction SilentlyContinue) { [void](QuitProcess $p2) }
Get-Process -Name "matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }
Get-Process -Name "MateTV" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }
# 窗口全部销毁后强制重绘桌面：测试期间可能改动过置底全屏窗口的几何或覆盖过桌面区域
Start-Sleep -Milliseconds 300
[void][R]::RedrawWindow([IntPtr]::Zero, [IntPtr]::Zero, [IntPtr]::Zero, 0x0185)
if ($WithMedia) {
    Remove-Item Env:SMOKE_TEST -ErrorAction SilentlyContinue
    Remove-Item Env:SMOKE_MEDIA -ErrorAction SilentlyContinue
    Remove-Item Env:MATE_VERIFY_SHOTS -ErrorAction SilentlyContinue
}
if ($Case -eq "settings" -or $Case -eq "settings-race") {
    Remove-Item Env:SMOKE_TEST -ErrorAction SilentlyContinue
    Remove-Item Env:SMOKE_USERDATA -ErrorAction SilentlyContinue
    Remove-Item Env:MATE_VERIFY_SETTING_PROBE -ErrorAction SilentlyContinue
    Remove-Item Env:MATE_VERIFY_SHOTS -ErrorAction SilentlyContinue
}

Write-Host ("SUMMARY case=" + $Case + " fail=" + $script:fail + " log=" + $logFile)
exit $script:fail