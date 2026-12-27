# 一键编译并打包原生 C++20 桌面版《织枢 · AgentFlow Harness》
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$used = (Get-PSDrive -PSProvider FileSystem).Name
$drv = @('V','W','X','Y','T','R','Q','P') | Where-Object { $used -notcontains $_ } | Select-Object -First 1
if (-not $drv) { throw "没有可用的临时构建盘符" }
$driveRoot = "${drv}:"

subst $driveRoot $root
try {
    $env:PATH = "D:\Qt\Tools\mingw1310_64\bin;D:\Qt\6.8.1\mingw_64\bin;D:\Qt\Tools\Ninja;" + $env:PATH
    & "C:\Program Files\CMake\bin\cmake.exe" -S "${driveRoot}/" -B "${driveRoot}/build" -G Ninja `
        -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_PREFIX_PATH="D:/Qt/6.8.1/mingw_64" `
        -DCMAKE_CXX_COMPILER="D:/Qt/Tools/mingw1310_64/bin/g++.exe"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    & "C:\Program Files\CMake\bin\cmake.exe" --build "${driveRoot}/build" --parallel
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    $distDir = Join-Path $root "dist"
    New-Item -ItemType Directory -Force $distDir | Out-Null
    Copy-Item (Join-Path $root "build\AgentFlowHarness.exe") (Join-Path $distDir "AgentFlowHarness.exe") -Force
    $assetsSrc = Join-Path $root "assets"
    if (Test-Path $assetsSrc) {
        $assetsDst = Join-Path $distDir "assets"
        New-Item -ItemType Directory -Force $assetsDst | Out-Null
        Copy-Item (Join-Path $assetsSrc "*") $assetsDst -Recurse -Force
    }
    $bridgeSrc = Join-Path $root "bridge"
    if (Test-Path $bridgeSrc) {
        $bridgeDst = Join-Path $distDir "bridge"
        New-Item -ItemType Directory -Force $bridgeDst | Out-Null
        Copy-Item (Join-Path $bridgeSrc "*") $bridgeDst -Recurse -Force
    }
    & "D:\Qt\6.8.1\mingw_64\bin\windeployqt.exe" --release --no-translations --no-opengl-sw (Join-Path $distDir "AgentFlowHarness.exe")
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Write-Host "`n✅ 编译打包完成：$(Join-Path $distDir 'AgentFlowHarness.exe')" -ForegroundColor Green
} finally {
    subst $driveRoot /d | Out-Null
}
