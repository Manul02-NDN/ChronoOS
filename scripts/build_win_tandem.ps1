$ErrorActionPreference = "Stop"

$Root = (Get-Location).Path
$WinDir = Join-Path $Root "build\win_tandem"
New-Item -ItemType Directory -Force -Path $WinDir | Out-Null

# 1. Unpack cached .bundle archives cleanly inside build\win_tandem\ (git-ignored)
foreach ($name in @("ulac256", "crosslink", "broadcastdaw")) {
    $dst = Join-Path $WinDir $name
    if (-not (Test-Path $dst)) {
        $bundle = Join-Path $Root ".staging_cache\$name.bundle"
        if (-not (Test-Path $bundle)) {
            throw "Missing cached bundle: $bundle"
        }
        Write-Host "[UNPACK] Cloning $name from $bundle -> $dst"
        & git clone --quiet $bundle $dst
        if ($LASTEXITCODE -ne 0) { throw "git clone failed for $name" }
    }
}

$Vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $Vcvars)) {
    throw "MSVC vcvars64.bat not found at $Vcvars"
}

$BuildBat = Join-Path $WinDir "build_all.bat"
$DawSrc = Join-Path $WinDir "broadcastdaw"
$DawBuild = Join-Path $WinDir "daw_build"
$UlacSrc = Join-Path $WinDir "ulac256"
$TandemObj = Join-Path $WinDir "obj_tandem"
$TandemExe = Join-Path $WinDir "chrono_tandem_cli.exe"

@"
@echo off
setlocal enabledelayedexpansion
call "$Vcvars" >nul
if errorlevel 1 exit /b 1

echo === [1/3] Building Native Windows BroadcastDAW (MSVC AVX2) ===
cmake -S "$DawSrc" -B "$DawBuild" -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b 1
cmake --build "$DawBuild" --target BroadcastDAW broadcastdaw_cli daw_engine
if errorlevel 1 exit /b 1

echo === [2/3] Building & Running BroadcastDAW Windows Unit Tests ===
cmake --build "$DawBuild"
if errorlevel 1 exit /b 1
ctest --test-dir "$DawBuild" --output-on-failure -E "crosslink"
if errorlevel 1 exit /b 1

echo === [3/3] Building chrono_tandem_cli.exe (MSVC 14.50 /arch:AVX2 + libulac256 + daw_engine) ===
if not exist "$TandemObj" mkdir "$TandemObj"
cl /nologo /std:c++20 /O2 /arch:AVX2 /MD /EHsc /W3 /wd4244 /wd4267 /wd4324 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DWIN32_LEAN_AND_MEAN ^
  /I"$Root\include" /I"$UlacSrc\include" /I"$UlacSrc\src" /I"$UlacSrc\src\transport" /I"$UlacSrc\src\sync" /I"$UlacSrc\src\dsp" /I"$DawSrc\include" /I"$DawSrc\src" ^
  /Fo"$TandemObj\\" /Fe"$TandemExe" ^
  "$UlacSrc\src\dsp\ulac_lpc.cpp" ^
  "$UlacSrc\src\dsp\ulac_rans4.cpp" ^
  "$UlacSrc\src\dsp\ulac_codec.cpp" ^
  "$UlacSrc\src\transport\ulac_packet.cpp" ^
  "$UlacSrc\src\transport\ulac_fec.cpp" ^
  "$UlacSrc\src\transport\ulac_plc.cpp" ^
  "$UlacSrc\src\transport\ulac_rx_matrix.cpp" ^
  "$UlacSrc\src\sync\ulac_worker_pool.cpp" ^
  "$Root\src\tandem_client\chrono_tandem_client.cpp" ^
  "$Root\src\tandem_client\chrono_tandem_cli.cpp" ^
  "$DawBuild\daw_engine.lib" ws2_32.lib ole32.lib avrt.lib psapi.lib winmm.lib
if errorlevel 1 exit /b 1

echo === BUILD SUCCESS ===
dir "$DawBuild\BroadcastDAW.exe" "$TandemExe"
"@ | Set-Content -Encoding ASCII $BuildBat

Write-Host "[BUILD] Running MSVC 14.50 AVX2 build inside $WinDir ..."
& cmd.exe /c "`"$BuildBat`""
if ($LASTEXITCODE -ne 0) {
    throw "Windows tandem build failed with exit code $LASTEXITCODE"
}
