# 一键发布原生 C++20 桌面版《织枢 · AgentFlowHarness》Windows EXE 与绿色便携包
param(
    [string]$Version = "v1.0.0",
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

if (-not $SkipBuild) {
    & (Join-Path $root "build.ps1")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$distDir = Join-Path $root "dist"
$releaseRoot = Join-Path $root "release"
$stageName = "AgentFlowHarness-${Version}-Win64"
$stageDir = Join-Path $releaseRoot $stageName
$portableZip = Join-Path $releaseRoot "${stageName}-Portable.zip"
$setupExe = Join-Path $releaseRoot "${stageName}-Setup.exe"

if (Test-Path $stageDir) { Remove-Item $stageDir -Recurse -Force }
New-Item -ItemType Directory -Force $stageDir | Out-Null

# 1. Copy clean runtime files ONLY (strictly exclude private local dist\data\ database & logs)
$items = Get-ChildItem -Path $distDir -Force | Where-Object { $_.Name -ne 'data' -and $_.Name -ne 'logs' }
foreach ($item in $items) {
    Copy-Item -Path $item.FullName -Destination (Join-Path $stageDir $item.Name) -Recurse -Force
}

# Remove unused Qt SQL drivers to keep release lean (we only use QSQLITE)
foreach ($unused in @('qsqlmimer.dll', 'qsqlodbc.dll', 'qsqlpsql.dll')) {
    $p = Join-Path $stageDir "sqldrivers\$unused"
    if (Test-Path $p) { Remove-Item $p -Force }
}

# 2. Pack clean Portable ZIP (using 7-Zip if installed for optimal compression, else Compress-Archive)
if (Test-Path $portableZip) { Remove-Item $portableZip -Force }
$sevenZip = "C:\Program Files\7-Zip\7z.exe"
if (Test-Path $sevenZip) {
    Push-Location $stageDir
    try {
        & $sevenZip a -tzip -mx=9 $portableZip "*" | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "7z packaging failed" }
    } finally {
        Pop-Location
    }
} else {
    Compress-Archive -Path (Join-Path $stageDir "*") -DestinationPath $portableZip -CompressionLevel Optimal -Force
}

# 3. Compile native C++20/Win32 single-file installer stub (zero external DLL dependencies)
$used = (Get-PSDrive -PSProvider FileSystem).Name
$drv = @('V','W','X','Y','T','R','Q','P') | Where-Object { $used -notcontains $_ } | Select-Object -First 1
if (-not $drv) { throw "没有可用的临时盘符" }
$driveRoot = "${drv}:"

subst $driveRoot $root
try {
    $mingwBin = "D:\Qt\Tools\mingw1310_64\bin"
    $env:PATH = "${mingwBin};" + $env:PATH
    $resObj = "${driveRoot}/build/installer_res.o"
    $stubExe = "${driveRoot}/build/SetupStub.exe"

    & "${mingwBin}\windres.exe" -I "${driveRoot}/assets" "${driveRoot}/src/installer.rc" -O coff -o $resObj
    if ($LASTEXITCODE -ne 0) { throw "windres failed for installer.rc" }

    & "${mingwBin}\g++.exe" -std=c++20 -O2 -Wall -Wextra -municode -mwindows `
        -static -static-libgcc -static-libstdc++ `
        "${driveRoot}/src/installer_stub.cpp" $resObj `
        -o $stubExe -lole32 -luuid -lshell32 -luser32
    if ($LASTEXITCODE -ne 0) { throw "g++ failed for installer_stub.cpp" }

    & "${mingwBin}\strip.exe" --strip-unneeded $stubExe
} finally {
    subst $driveRoot /d | Out-Null
}

# 4. Assemble single-file Setup.exe: [SetupStub.exe][Portable.zip][uint64 offset][uint64 size]["AFHPKG01"]
$stubBytes = [System.IO.File]::ReadAllBytes((Join-Path $root "build\SetupStub.exe"))
$zipBytes  = [System.IO.File]::ReadAllBytes($portableZip)
$magic     = [System.Text.Encoding]::ASCII.GetBytes("AFHPKG01")

$offsetBytes = [System.BitConverter]::GetBytes([uint64]$stubBytes.LongLength)
$sizeBytes   = [System.BitConverter]::GetBytes([uint64]$zipBytes.LongLength)

if (Test-Path $setupExe) { Remove-Item $setupExe -Force }
$fs = [System.IO.File]::OpenWrite($setupExe)
try {
    $fs.Write($stubBytes, 0, $stubBytes.Length)
    $fs.Write($zipBytes, 0, $zipBytes.Length)
    $fs.Write($offsetBytes, 0, 8)
    $fs.Write($sizeBytes, 0, 8)
    $fs.Write($magic, 0, 8)
} finally {
    $fs.Close()
}

# 5. Generate SHA256 checksums file
$shaFile = Join-Path $releaseRoot "SHA256SUMS.txt"
$hashes = @(
    (Get-FileHash $setupExe -Algorithm SHA256),
    (Get-FileHash $portableZip -Algorithm SHA256),
    (Get-FileHash (Join-Path $stageDir "AgentFlowHarness.exe") -Algorithm SHA256)
)
$lines = $hashes | ForEach-Object { "$($_.Hash.ToLower())  $([System.IO.Path]::GetFileName($_.Path))" }
Set-Content -Path $shaFile -Value $lines -Encoding ASCII

Write-Host "`n✅ 发布包构建完成！" -ForegroundColor Green
Write-Host ("  • 单文件安装版 EXE : {0} ({1:N2} MB)" -f $setupExe, ((Get-Item $setupExe).Length / 1MB))
Write-Host ("  • 绿色便携版 ZIP   : {0} ({1:N2} MB)" -f $portableZip, ((Get-Item $portableZip).Length / 1MB))
Write-Host ("  • 洁净解压运行目录 : {0}" -f $stageDir)
Write-Host ("  • SHA256 校验清单  : {0}" -f $shaFile)
