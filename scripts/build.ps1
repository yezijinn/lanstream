# 一键编译 LanStream.exe
# 用法：
#   powershell -ExecutionPolicy Bypass -File scripts\build.ps1
#   powershell -ExecutionPolicy Bypass -File scripts\build.ps1 -NoPause
#
# 流程：调用 scripts\build.bat -> 检查 bin\LanStream.exe
#       -> 复制到 dist\LanStream.exe -> 更新 dist\SHA256SUMS.txt

param(
    [switch]$NoPause
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$Bat = Join-Path $PSScriptRoot 'build.bat'
$BinExe = Join-Path $Root 'bin\LanStream.exe'
$DistDir = Join-Path $Root 'dist'
$DistExe = Join-Path $DistDir 'LanStream.exe'
$ShaFile = Join-Path $DistDir 'SHA256SUMS.txt'

$code = 0
$started = Get-Date

try {
    if (-not (Test-Path -LiteralPath $Bat)) {
        Write-Host "[错误] 找不到构建脚本：$Bat" -ForegroundColor Red
        $code = 1
    }
    else {
        Write-Host "[信息] 项目根目录：$Root"
        Write-Host "[信息] 开始编译 LanStream.exe ..."

        Push-Location $Root
        try {
            & cmd.exe /c "`"$Bat`""
            $code = $LASTEXITCODE
        }
        finally {
            Pop-Location
        }

        if ($code -ne 0) {
            Write-Host "[失败] 编译失败，退出码 $code。" -ForegroundColor Red
            $running = Get-Process -Name LanStream -ErrorAction SilentlyContinue
            if ($running) {
                Write-Host "提示：LanStream.exe 正在运行，请先退出程序再重新编译。" -ForegroundColor Yellow
            }
        }
        elseif (-not (Test-Path -LiteralPath $BinExe)) {
            Write-Host "[失败] 编译返回成功，但未找到：$BinExe" -ForegroundColor Red
            $code = 1
        }
        else {
            if (-not (Test-Path -LiteralPath $DistDir)) {
                New-Item -ItemType Directory -Path $DistDir | Out-Null
            }

            Copy-Item -LiteralPath $BinExe -Destination $DistExe -Force
            $hash = (Get-FileHash -LiteralPath $DistExe -Algorithm SHA256).Hash
            $size = (Get-Item -LiteralPath $DistExe).Length
            [System.IO.File]::WriteAllText($ShaFile, "$hash  LanStream.exe`n", [System.Text.Encoding]::ASCII)

            $elapsed = ((Get-Date) - $started).TotalSeconds
            Write-Host "[完成] $DistExe" -ForegroundColor Green
            Write-Host ("       大小：{0:N0} 字节" -f $size)
            Write-Host "       SHA256：$hash"
            Write-Host "       摘要：$ShaFile"
            Write-Host ("       耗时：{0:F1} 秒" -f $elapsed)
        }
    }
}
catch {
    Write-Host "[错误] $($_.Exception.Message)" -ForegroundColor Red
    $code = 1
}

if (-not $NoPause) {
    try {
        Read-Host "按回车退出" | Out-Null
    }
    catch {
    }
}

exit $code
