# SPDX-License-Identifier: GPL-3.0-or-later
<#
.SYNOPSIS
  Compila o projeto Hitman 2: Silent Assassin Recomp para WebAssembly (Emscripten + WebGL2 + WebAudio)
  e prepara a pasta web/ (pronta para servidor HTTP local ou hospedagem web).
#>

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $Root

$EmsdkEnv = "$env:USERPROFILE\emsdk\emsdk_env.bat"
if (-not (Test-Path $EmsdkEnv)) {
    throw "Emscripten SDK nao encontrado em $EmsdkEnv"
}

$ObjDir = Join-Path $Root "build_wasm\obj"
$WebDir = Join-Path $Root "web"
$WebLoc = Join-Path $WebDir "locales"
New-Item -ItemType Directory -Path $ObjDir, $WebDir, $WebLoc -Force | Out-Null

$CoreSources = @(
    "src\platform\hm2_platform_posix.c",
    "src\common\hm2_sha256.c",
    "src\common\hm2_config.c",
    "src\common\hm2_mod_hooks.c",
    "src\vfs\hm2_vfs.c",
    "src\formats\hm2_formats.c",
    "src\i18n\hm2_i18n.c",
    "src\audio\hm2_audio.c",
    "src\audio\hm2_dsound_webaudio.c",
    "src\render\hm2_gfx_common.c",
    "src\render\hm2_gfx_webgl2.c",
    "src\bridge\hm2_arena_rt.c",
    "src\bridge\hm2_gl1_webgl2.c",
    "src\bridge\hm2_wasm_bridge.c",
    "src\recomp\hm2_x86_core.c",
    "src\recomp\hm2_decompiled_core.c",
    "src\app\hm2_recomp_main.c"
)

$GenFiles = Get-ChildItem "$Root\src\recomp\gen\*.c" -ErrorAction SilentlyContinue
if ($GenFiles.Count -eq 0) {
    $CoreSources += "src\recomp\hm2_recomp_stub_registry.c"
}

$Objs = @()
$BatLines = @("@echo off", "call `"$EmsdkEnv`" >nul 2>&1", "if errorlevel 1 exit /b 1")
foreach ($s in $CoreSources) {
    $full = if ([System.IO.Path]::IsPathRooted($s)) { $s } else { Join-Path $Root $s }
    $base = [System.IO.Path]::GetFileNameWithoutExtension($full)
    $obj  = Join-Path $ObjDir "$base.o"
    $Objs += ($obj -replace '\\', '/')
    $BatLines += "echo [EMCC] $base.c"
    $BatLines += "call emcc -std=gnu11 -O3 -pthread -fPIC -DHM2_HAVE_PTHREADS=1 -DHM2_WASM_MODS_DLOPEN=1 -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter -I`"$Root\include`" -c `"$full`" -o `"$obj`" || exit /b 1"
}

$CoreBat = Join-Path $ObjDir "build_wasm_core.bat"
$BatLines -join "`r`n" | Set-Content -Path $CoreBat -Encoding ASCII
Write-Host "[WASM] Compilando modulos core C11..." -ForegroundColor Cyan
cmd /c "`"$CoreBat`""
if ($LASTEXITCODE -ne 0) { throw "Falha na compilacao core Emscripten." }

if ($GenFiles.Count -gt 0) {
    foreach ($gf in $GenFiles) {
        $base = [System.IO.Path]::GetFileNameWithoutExtension($gf.FullName)
        $Objs += ((Join-Path $ObjDir "$base.o") -replace '\\', '/')
    }
    Write-Host "[WASM] Compilando $($GenFiles.Count) modulos da recompilacao estatica em paralelo..." -ForegroundColor Cyan
    $PyScript = Join-Path $ObjDir "compile_gen.py"
    @'
import concurrent.futures, glob, os, shutil, subprocess, sys
root, bobj = sys.argv[1], sys.argv[2]
emcc  = shutil.which('emcc.bat') or shutil.which('emcc') or 'emcc.bat'
inc   = '-I' + os.path.join(root, 'include')
files = sorted(glob.glob(os.path.join(root, 'src', 'recomp', 'gen', '*.c')))
hdrs  = [
    os.path.join(root, 'src', 'recomp', 'gen', 'hm2_lifted_decls.h'),
    os.path.join(root, 'include', 'hm2', 'hm2_recomp_rt.h'),
    os.path.join(root, 'include', 'hm2', 'hm2_recomp_ops.h'),
    os.path.join(root, 'build_wasm.ps1'),
]
max_hdr = max(os.path.getmtime(h) for h in hdrs if os.path.exists(h))
def comp(f):
    base = os.path.splitext(os.path.basename(f))[0]
    obj  = os.path.join(bobj, base + '.o')
    if os.path.exists(obj) and os.path.getmtime(obj) >= max(os.path.getmtime(f), max_hdr):
        return (base, 0, '')
    cmd = [emcc, '-std=c11', '-O2', '-pthread', '-DHM2_HAVE_PTHREADS=1', '-fno-strict-aliasing', '-Wno-unused-label', '-Wno-unused-parameter', inc, '-c', f, '-o', obj]
    p = subprocess.run(cmd, capture_output=True, text=True)
    return (base, p.returncode, (p.stdout or '') + (p.stderr or ''))
with concurrent.futures.ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 4)) as ex:
    for base, rc, err in ex.map(comp, files):
        if rc != 0:
            print('FAIL:', base, err, flush=True)
            sys.exit(rc)
        print('[EMCC-GEN]', base + '.c', flush=True)
'@ | Set-Content -Path $PyScript -Encoding ASCII
    $GenBat = Join-Path $ObjDir "build_wasm_gen.bat"
    @(
        "@echo off",
        "call `"$EmsdkEnv`" >nul 2>&1",
        "if errorlevel 1 exit /b 1",
        "python `"$PyScript`" `"$Root`" `"$ObjDir`" || exit /b 1"
    ) -join "`r`n" | Set-Content -Path $GenBat -Encoding ASCII
    cmd /c "`"$GenBat`""
    if ($LASTEXITCODE -ne 0) { throw "Falha na compilacao paralela dos modulos estaticos WASM." }
}

$RspFile = Join-Path $ObjDir "wasm_objs.rsp"
($Objs | ForEach-Object { '"' + $_ + '"' }) -join "`n" | Set-Content -Path $RspFile -Encoding ASCII

$OutJs = Join-Path $WebDir "hm2_recomp.js"
$LinkBat = Join-Path $ObjDir "build_wasm_link.bat"
@(
    "@echo off",
    "call `"$EmsdkEnv`" >nul 2>&1",
    "if errorlevel 1 exit /b 1",
    "echo [LINK] hm2_recomp.js",
    "call emcc -O3 -pthread -sMAIN_MODULE=2 `@`"$RspFile`" -o `"$OutJs`" -sPTHREAD_POOL_SIZE=12 -sPROXY_TO_PTHREAD=1 -sOFFSCREENCANVAS_SUPPORT=1 -sOFFSCREENCANVASES_TO_PTHREAD=\`"\`" -sUSE_WEBGL2=1 -sFULL_ES3=1 -sALLOW_MEMORY_GROWTH=0 -sINITIAL_MEMORY=640MB -sSTACK_SIZE=8MB -sDEFAULT_PTHREAD_STACK_SIZE=4MB -sFORCE_FILESYSTEM=1 -lidbfs.js -sASSERTIONS=0 -sGL_ASSERTIONS=0 -sEXPORTED_RUNTIME_METHODS=ccall,cwrap,FS,IDBFS,callMain || exit /b 1"
) -join "`r`n" | Set-Content -Path $LinkBat -Encoding ASCII

Write-Host "[WASM] Linkando web/hm2_recomp.js + hm2_recomp.wasm..." -ForegroundColor Cyan
cmd /c "`"$LinkBat`""
if ($LASTEXITCODE -ne 0) { throw "Falha no link Emscripten." }

Copy-Item "$Root\locales\*.json" $WebLoc -Force
Write-Host "[OK] Build WebAssembly concluida em $WebDir" -ForegroundColor Green
