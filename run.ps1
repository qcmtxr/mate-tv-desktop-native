# MateTV Desktop 评测入口
#   全绿 -> 打印"全绿，不调用模型"，退出码 0
#   有失败 -> 把 verify 输出 + AGENTS.md + skills/SIM.md 合并成 context.txt，退出码 1
# 用法: powershell -NoProfile -ExecutionPolicy Bypass -File run.ps1
$ErrorActionPreference = "Continue"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root

# 单实例互斥体：跑之前先清掉残留实例，否则 verify 测到的是旧实例
Get-Process -Name "MateTV", "matetv-helper" -ErrorAction SilentlyContinue |
    ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 500

$verify = & python (Join-Path $root "evals\verify.py") 2>&1
$code = $LASTEXITCODE
$verify | Out-String | Write-Host

if ($code -eq 0) {
    Write-Host "全绿，不调用模型"
    exit 0
}

$ctx = New-Object System.Collections.Generic.List[string]
$ctx.Add("===== evals/verify.py 输出 =====")
$ctx.Add(($verify | Out-String))
$ctx.Add("")
$ctx.Add("===== AGENTS.md =====")
$ctx.Add((Get-Content (Join-Path $root "AGENTS.md") -Raw))
$ctx.Add("")
$ctx.Add("===== skills/SIM.md =====")
$ctx.Add((Get-Content (Join-Path $root "skills\SIM.md") -Raw))
$ctxPath = Join-Path $root "context.txt"
$text = ($ctx -join ([char]13 + [char]10))
[System.IO.File]::WriteAllText($ctxPath, $text, (New-Object System.Text.UTF8Encoding($false)))
Write-Host "verify 未全绿，已生成上下文：$ctxPath"
exit 1
