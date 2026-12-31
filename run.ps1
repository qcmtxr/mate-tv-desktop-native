# MateTV Desktop 评测入口
#   全绿 -> 打印"全绿，不调用模型"，退出码 0
#   有失败 -> 把 verify 输出 + AGENTS.md + skills/SIM.md 合并成 context.txt，退出码 1
# 用法: powershell -NoProfile -ExecutionPolicy Bypass -File run.ps1
$ErrorActionPreference = "Continue"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root
# stdout/stderr 固定为 UTF-8（PowerShell 按 UTF-8 读输出），但必须显式关闭 UTF-8 模式：
# PYTHONUTF8=1 时 evals/verify.py 的 subprocess(text=True) 会按 UTF-8 解码 taskkill 的 GBK 输出，
# 在读取线程抛出 UnicodeDecodeError。即使外部环境已设 PYTHONUTF8=1，这里也要盖成 0。
$env:PYTHONUTF8 = "0"
$env:PYTHONIOENCODING = "utf-8"

# 单实例互斥体：跑之前先清掉残留实例，否则 verify 测到的是旧实例
Get-Process -Name "MateTV", "matetv-helper" -ErrorAction SilentlyContinue |
    ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 500

# verify 依赖 Pillow：固定使用 py -3.11 -B（3.13 默认环境无 Pillow）
# 用 Process 异步读取 stdout/stderr，避免 PS5.1 的 2>&1 把 stderr 包成 ErrorRecord 污染上下文
if (-not (Get-Command py -ErrorAction SilentlyContinue)) {
    Write-Host "未找到 Python 启动器 py，无法运行 evals/verify.py"
    exit 2
}
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = "py"
$psi.Arguments = "-3.11 -B `"$(Join-Path $root 'evals\verify.py')`""
$psi.UseShellExecute = $false
$psi.CreateNoWindow = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$utf8 = New-Object System.Text.UTF8Encoding($false)
$psi.StandardOutputEncoding = $utf8
$psi.StandardErrorEncoding = $utf8
$proc = [System.Diagnostics.Process]::Start($psi)
$outTask = $proc.StandardOutput.ReadToEndAsync()
$errTask = $proc.StandardError.ReadToEndAsync()
$proc.WaitForExit()
$verifyText = ($outTask.Result + $errTask.Result).TrimEnd()
$code = $proc.ExitCode
Write-Host $verifyText

if ($code -eq 0) {
    Write-Host "全绿，不调用模型"
    exit 0
}

$ctx = New-Object System.Collections.Generic.List[string]
$ctx.Add("===== evals/verify.py 输出 =====")
$ctx.Add($verifyText)
$ctx.Add("")
$ctx.Add("===== AGENTS.md =====")
$ctx.Add((Get-Content (Join-Path $root "AGENTS.md") -Raw -Encoding UTF8))
$ctx.Add("")
$ctx.Add("===== skills/SIM.md =====")
$ctx.Add((Get-Content (Join-Path $root "skills\SIM.md") -Raw -Encoding UTF8))
$ctxPath = Join-Path $root "context.txt"
$text = ($ctx -join ([char]13 + [char]10))
[System.IO.File]::WriteAllText($ctxPath, $text, (New-Object System.Text.UTF8Encoding($false)))
Write-Host "verify 未全绿，已生成上下文：$ctxPath"
exit 1
