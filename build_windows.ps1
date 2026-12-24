<#
Builds PatientBase for Windows 10 (x64) and produces a self-contained folder + zip.

Run from a Qt command prompt (e.g. "Qt 6.x (MSVC 2022 64-bit)" or
"Qt 6.x (llvm-mingw 17.0.6 64-bit)"), so qmake, the make tool and windeployqt are
on PATH:

    powershell -ExecutionPolicy Bypass -File build_windows.ps1 -PgBin "C:\Program Files\PostgreSQL\16\bin"

-PgBin  bin folder of a 64-bit PostgreSQL install (or the EDB binaries zip); libpq.dll
        and its dependencies are copied from it. Without it the app cannot connect.
-OcrPrefix  prefix of a Tesseract/Leptonica build compatible with the Qt llvm-mingw
        kit (default: auto-detect MSYS2 CLANG64 at C:\msys64\clang64). Used for
        qmake TESSERACT_PREFIX; libtesseract/libleptonica DLLs are bundled from
        <prefix>\bin. Install with:
          C:\msys64\usr\bin\pacman.exe -S mingw-w64-clang-x86_64-tesseract-ocr `
            mingw-w64-clang-x86_64-leptonica mingw-w64-clang-x86_64-tesseract-data-rus `
            mingw-w64-clang-x86_64-tesseract-data-eng
#>
param(
    [string]$PgBin = "",
    [string]$OcrPrefix = ""
)
$ErrorActionPreference = "Stop"

$Root   = $PSScriptRoot
$Client = Join-Path $Root "client"
$Build  = Join-Path $Root "build-win"
$Dist   = Join-Path $Root "dist-win"
# Russian folder name written as escapes so this file stays ASCII-only
$TemplatesName = [regex]::Unescape('\u0448\u0430\u0431\u043b\u043e\u043d\u044b_\u043e\u0441\u043d\u043e\u0432\u043d\u044b\u0445_\u0434\u043e\u043a\u0443\u043c\u0435\u043d\u0442\u043e\u0432')

foreach ($t in "qmake", "windeployqt") {
    if (-not (Get-Command $t -ErrorAction SilentlyContinue)) {
        throw "$t not found in PATH. Run this from the Qt command prompt (e.g. 'Qt 6.x MSVC 2022 64-bit')."
    }
}
$make = $null
foreach ($m in "jom", "nmake", "mingw32-make") {
    if (Get-Command $m -ErrorAction SilentlyContinue) { $make = $m; break }
}
if (-not $make) { throw "No make tool found (jom / nmake / mingw32-make)." }

# --- OCR: Tesseract prefix (MSYS2 CLANG64) ---------------------------------
if (-not $OcrPrefix) { $OcrPrefix = $env:TESSERACT_PREFIX }
if (-not $OcrPrefix) {
    if (Test-Path "C:\msys64\clang64\lib\libtesseract.dll.a") { $OcrPrefix = "C:\msys64\clang64" }
}
if (-not $OcrPrefix -or -not (Test-Path (Join-Path $OcrPrefix "lib\libtesseract.dll.a"))) {
    throw ("Tesseract for OCR not found. Install MSYS2 CLANG64 packages (see the header of " +
           "this script) or pass -OcrPrefix <prefix> pointing at a compatible " +
           "tesseract+leptonica build (clang + libc++, e.g. MSYS2 CLANG64).")
}
$OcrPrefixQmake = ($OcrPrefix -replace '\\', '/')
Write-Host "OCR prefix: $OcrPrefix"

# --- build ---------------------------------------------------------------
if (Test-Path $Build) { Remove-Item -Recurse -Force $Build }
New-Item -ItemType Directory -Path $Build | Out-Null
Push-Location $Build
try {
    qmake (Join-Path $Client "PatientBase.pro") CONFIG+=release TESSERACT_PREFIX=$OcrPrefixQmake
    if ($LASTEXITCODE -ne 0) { throw "qmake failed" }
    & $make
    if ($LASTEXITCODE -ne 0) { throw "$make failed" }
} finally { Pop-Location }

$exe = Get-ChildItem -Path $Build -Recurse -Filter PatientBase.exe | Select-Object -First 1
if (-not $exe) { throw "PatientBase.exe not found after build" }

# --- assemble dist -------------------------------------------------------
if (Test-Path $Dist) { Remove-Item -Recurse -Force $Dist }
New-Item -ItemType Directory -Path $Dist | Out-Null
New-Item -ItemType Directory -Path (Join-Path $Dist "Output\ALL_HYSTORY") -Force | Out-Null
# DLL -> lib\, плагины Qt -> plugins\ (как в Linux-сборке: lib/ + plugins/ +
# run.sh). Windows ищет DLL в каталоге exe, затем по PATH: лаунчер
# PatientBase.bat добавляет lib\ в PATH, qt.conf перенаправляет плагины.
$Lib = Join-Path $Dist "lib"
$Plugins = Join-Path $Dist "plugins"
New-Item -ItemType Directory -Path $Lib -Force | Out-Null
New-Item -ItemType Directory -Path $Plugins -Force | Out-Null

Copy-Item $exe.FullName $Dist
Copy-Item (Join-Path $Client "DocParser.exe") $Dist
Copy-Item (Join-Path $Client "settings.ini")  $Dist
Copy-Item (Join-Path $Root "tools\install.bat") $Dist
Copy-Item (Join-Path $Client "Sources_files") $Dist -Recurse
$tpl = Join-Path $Client $TemplatesName
if (-not (Test-Path $tpl)) { throw "Templates folder not found: $tpl (check the folder name after unzipping)" }
Copy-Item $tpl $Dist -Recurse

# --- Qt runtime + plugins (platforms, sqldrivers/qsqlpsql, ...) ----------
# LLVM MinGW (win32-clang-g++) needs different windeployqt flags:
#  - --compiler-runtime is not implemented for clang (windeployqt exits with an error)
#  - --release makes Qt misdetect clang DLLs as debug, so no platform plugin is found
$xspec = ""
try { $xspec = ((& qmake -query QMAKE_XSPEC 2>$null) -join '').Trim() } catch {}
$clangMinGw = $xspec -match 'clang.*g\+\+'
if ($clangMinGw) {
    & windeployqt --no-translations (Join-Path $Dist "PatientBase.exe")
    if ($LASTEXITCODE -ne 0) { throw "windeployqt failed" }

    # windeployqt does not bundle the compiler runtime for clang: do it ourselves
    $clang = Get-Command "clang++" -ErrorAction SilentlyContinue
    if ($clang) {
        $tcBin = Split-Path $clang.Source -Parent
        foreach ($dll in "libc++.dll", "libunwind.dll", "libwinpthread-1.dll") {
            $src = Join-Path $tcBin $dll
            if (Test-Path $src) { Copy-Item $src $Lib -Force }
            else { Write-Warning "Compiler runtime $dll not found in $tcBin" }
        }
    } else {
        Write-Warning "clang++ not found in PATH: compiler runtime (libc++/libunwind) NOT bundled."
    }
} else {
    & windeployqt --release --no-translations --compiler-runtime (Join-Path $Dist "PatientBase.exe")
    if ($LASTEXITCODE -ne 0) { throw "windeployqt failed" }
}

if (-not (Test-Path (Join-Path $Dist "sqldrivers\qsqlpsql.dll"))) {
    Write-Warning "sqldrivers\qsqlpsql.dll was not deployed - the Qt kit may lack the PostgreSQL driver."
}

# --- reorganize: DLLs -> lib\, plugin dirs -> plugins\, qt.conf, launcher --
Get-ChildItem -Path $Dist -Filter "*.dll" -File |
    ForEach-Object { Move-Item $_.FullName (Join-Path $Lib $_.Name) -Force }
$keepDirs = @("Output", "Sources_files", "tessdata", "lib", "plugins", (Split-Path $tpl -Leaf))
Get-ChildItem -Path $Dist -Directory |
    Where-Object { $keepDirs -notcontains $_.Name } |
    ForEach-Object { Move-Item $_.FullName (Join-Path $Plugins $_.Name) -Force }
Set-Content -Path (Join-Path $Dist "qt.conf") -Encoding ascii -Value @(
    "[Paths]",
    "Plugins=plugins"
)
# Лаунчер: PATH с lib\ обязателен до загрузки PatientBase.exe (как run.sh на Linux).
Set-Content -Path (Join-Path $Dist "PatientBase.bat") -Encoding ascii -Value @(
    "@echo off",
    "rem PatientBase launcher: DLLs are in lib\, Qt plugins in plugins\ (see qt.conf).",
    "setlocal",
    'cd /d "%~dp0"',
    'set "PATH=%~dp0lib;%PATH%"',
    'start "" "%~dp0PatientBase.exe" %*'
)

# --- libpq and dependencies ---------------------------------------------
if ($PgBin -and (Test-Path $PgBin)) {
    $patterns = "libpq.dll", "libssl-*.dll", "libcrypto-*.dll", "libintl-*.dll",
                "libiconv-*.dll", "libwinpthread-*.dll", "zlib1.dll", "libzstd.dll", "vcruntime*.dll"
    foreach ($p in $patterns) {
        Get-ChildItem -Path $PgBin -Filter $p -ErrorAction SilentlyContinue |
            ForEach-Object { Copy-Item $_.FullName $Lib -Force }
    }
    if (-not (Test-Path (Join-Path $Lib "libpq.dll"))) {
        Write-Warning "libpq.dll not found in $PgBin"
    }
} else {
    Write-Warning "-PgBin not given: libpq.dll NOT bundled. The app will fail with 'driver not loaded' on PCs without PostgreSQL."
}

# --- OCR: tessdata + Tesseract/Leptonica DLLs ------------------------------
$tessdata = Join-Path $Client "tessdata"
if (Test-Path $tessdata) {
    Copy-Item $tessdata (Join-Path $Dist "tessdata") -Recurse
} else {
    Write-Warning "client\tessdata not found: OCR language models are not bundled."
}

# libtesseract + libleptonica + их транзитивные импорты (обход через
# llvm-objdump из тулчейна Qt). libc++.dll / libunwind.dll из OCR-префикса
# ПЕРЕЗАПИСЫВАЮТ тулчейновые: MSYS2-tesseract требует более новые символы
# libc++, чем llvm-mingw 17.0.6; Qt DLL при этом продолжают работать -
# libc++ сохраняет обратную совместимость (проверено прогоном из dist).
$ocrBin = Join-Path $OcrPrefix "bin"
$objdump = (Get-Command "llvm-objdump.exe" -ErrorAction SilentlyContinue).Source
$copiedOcrDlls = @{}
$queue = @(Get-ChildItem -Path $ocrBin -Filter "libtesseract-*.dll" -ErrorAction SilentlyContinue) +
         @(Get-ChildItem -Path $ocrBin -Filter "liblept*.dll" -ErrorAction SilentlyContinue)
if (-not $queue -or $queue.Count -eq 0) { throw "libtesseract/libleptonica DLLs not found in $ocrBin" }
while ($queue.Count -gt 0) {
    $next = @()
    foreach ($dll in $queue) {
        if ($copiedOcrDlls.ContainsKey($dll.Name)) { continue }
        $copiedOcrDlls[$dll.Name] = $true
        $force = ($dll.Name -eq "libc++.dll" -or $dll.Name -eq "libunwind.dll")
        $target = Join-Path $Lib $dll.Name
        if ($force -or -not (Test-Path $target)) { Copy-Item $dll.FullName $target -Force:$force }
        if ($objdump) {
            $imports = & $objdump -p $dll.FullName 2>$null |
                       Select-String "DLL Name" |
                       ForEach-Object { ($_ -split 'DLL Name:\s*')[-1].Trim() }
            foreach ($imp in $imports) {
                $candidate = Join-Path $ocrBin $imp
                if ((Test-Path $candidate) -and -not $copiedOcrDlls.ContainsKey($imp)) {
                    $next += Get-Item $candidate
                }
            }
        }
    }
    $queue = @($next | Sort-Object Name -Unique)
}
if (-not $objdump) {
    Write-Warning "llvm-objdump not found: only the direct tesseract/leptonica DLLs were copied; their dependencies may be missing."
}
Write-Host "OCR DLLs bundled: $($copiedOcrDlls.Count)"

# --- archive -------------------------------------------------------------
$zip = Join-Path $Root "PatientBase-windows10-x64.zip"
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path (Join-Path $Dist "*") -DestinationPath $zip

Write-Host ""
Write-Host "Built:   $Dist"
Write-Host "Archive: $zip"
Write-Host "Edit settings.ini (host/user/password), then run install.bat once to get the desktop and Start menu icons."
Write-Host "Launch via PatientBase.bat (or the shortcut created by install.bat): DLLs live in lib\, Qt plugins in plugins\."
