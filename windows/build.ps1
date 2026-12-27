# SPDX-License-Identifier: GPL-3.0-or-later
<#
.SYNOPSIS
  Compila o projeto completo Hitman 2: Silent Assassin Recomp (Windows x64 nativo):
    1. Executa o gerador de recompilação estática C (se src/recomp/gen/ ainda não existir)
    2. Compila os 20 módulos estáticos levantados em paralelo (x86_64-w64-mingw32 GCC 14)
    3. Compila e linka hm2_recomp.exe (Jogo Recompilado + Asset Viewer + D3D11/Vulkan/OpenGL)
    4. Compila e linka hm2_launcher.exe (Launcher Gráfico x64 + Validador SHA-256 + Mods + 8 Idiomas)
#>

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $Root

$Gcc = "gcc"
if (-not (Get-Command $Gcc -ErrorAction SilentlyContinue)) {
    $LocalGcc = Join-Path $Root ".toolchain\w64devkit\bin\gcc.exe"
    if (Test-Path $LocalGcc) {
        $env:PATH = "$(Join-Path $Root '.toolchain\w64devkit\bin');$env:PATH"
        $Gcc = $LocalGcc
    } else {
        throw "Compilador C x64 nao encontrado. Instale MinGW-w64 x64 / Clang x64 ou execute o bootstrap em .toolchain/."
    }
}

$Arch = (& $Gcc -dumpmachine).Trim()
Write-Host "[BUILD] Toolchain detectada: $Arch" -ForegroundColor Cyan
if ($Arch -notmatch "x86_64") {
    throw "O compilador ativo ($Arch) nao e 64-bit x86_64!"
}

$BuildObj = Join-Path $Root "build\obj"
New-Item -ItemType Directory -Path $BuildObj -Force | Out-Null

$GenRegistry = Join-Path $Root "src\recomp\gen\hm2_recomp_registry.c"
if (-not (Test-Path $GenRegistry)) {
    Write-Host "[RECOMP] Gerando codigo-fonte C11 a partir de game_files/hitman2.exe..." -ForegroundColor Yellow
    python "$Root\tools\recompiler\hm2_recomp_gen.py"
}

$IncArg = "-I$Root\include"

# 1. Compile core handwritten C11 engine & launcher modules (-O2 -Wall)
$CoreSources = @(
    "src\common\hm2_sha256.c",
    "src\common\hm2_config.c",
    "src\common\hm2_gamepad.c",
    "src\common\hm2_mod_hooks.c",
    "src\vfs\hm2_vfs.c",
    "src\formats\hm2_formats.c",
    "src\i18n\hm2_i18n.c",
    "src\audio\hm2_audio.c",
    "src\render\hm2_gfx_common.c",
    "src\render\hm2_gfx_d3d11.c",
    "src\render\hm2_gfx_opengl.c",
    "src\render\hm2_gfx_vulkan.c",
    "src\bridge\hm2_arena_rt.c",
    "src\bridge\hm2_win32_gl_dx.c",
    "src\recomp\hm2_x86_core.c",
    "src\recomp\hm2_decompiled_core.c",
    "src\app\hm2_recomp_main.c",
    "src\launcher\hm2_launcher_main.c"
)

Write-Host "[BUILD] Compilando modulos nativos C11 x64..." -ForegroundColor Cyan
foreach ($src in $CoreSources) {
    $base = [System.IO.Path]::GetFileNameWithoutExtension($src)
    $obj  = Join-Path $BuildObj "$base.o"
    if ($base -eq "hm2_x86_core") {
        & $Gcc -std=c11 -O3 "-msse4.2" -fno-strict-aliasing -fomit-frame-pointer -Wall -Wextra -Wno-unused-parameter $IncArg -c (Join-Path $Root $src) -o $obj
    } elseif ($base -in @("hm2_win32_gl_dx", "hm2_arena_rt", "hm2_i18n", "hm2_gfx_d3d11", "hm2_gfx_vulkan")) {
        & $Gcc -std=c11 -O3 "-msse4.2" -fno-strict-aliasing -funroll-loops -fomit-frame-pointer -Wall -Wextra -Wno-unused-parameter $IncArg -c (Join-Path $Root $src) -o $obj
    } else {
        & $Gcc -std=c11 -O2 -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter $IncArg -c (Join-Path $Root $src) -o $obj
    }
    if ($LASTEXITCODE -ne 0) { throw "Falha ao compilar $src" }
}

# 2. Parallel compile the 21 generated static recompilation C11 files
$GenFiles = Get-ChildItem "$Root\src\recomp\gen\*.c"
Write-Host "[BUILD] Compilando $($GenFiles.Count) modulos C11 da recompilacao estatica em paralelo..." -ForegroundColor Cyan

python -c "
import concurrent.futures, glob, os, subprocess, sys
root = r'$Root'
gcc  = r'$Gcc'
bobj = r'$BuildObj'
inc  = '-I' + os.path.join(root, 'include')
files = sorted(glob.glob(os.path.join(root, 'src', 'recomp', 'gen', '*.c')))
valid_objs = {os.path.splitext(os.path.basename(f))[0] + '.o' for f in files}
for old_o in glob.glob(os.path.join(bobj, 'hm2_recomp_*.o')):
    if os.path.basename(old_o) != 'hm2_recomp_main.o' and os.path.basename(old_o) not in valid_objs:
        os.remove(old_o)

hdrs = [
    os.path.join(root, 'src', 'recomp', 'gen', 'hm2_lifted_decls.h'),
    os.path.join(root, 'include', 'hm2', 'hm2_recomp_rt.h'),
    os.path.join(root, 'include', 'hm2', 'hm2_recomp_ops.h'),
]
max_hdr_mtime = max(os.path.getmtime(h) for h in hdrs if os.path.exists(h))

def comp(f):
    base = os.path.splitext(os.path.basename(f))[0]
    obj  = os.path.join(bobj, base + '.o')
    if os.path.exists(obj) and os.path.getmtime(obj) >= max(os.path.getmtime(f), max_hdr_mtime):
        return (f, 0, '')
    p = subprocess.run([gcc, '-std=c11', '-O2', '-msse4.2', '-fno-strict-aliasing', '-fno-var-tracking-assignments', '-Wno-unused-label', inc, '-c', f, '-o', obj],
                       capture_output=True, text=True)
    return (f, p.returncode, p.stderr)

with concurrent.futures.ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 4)) as ex:
    for f, rc, err in ex.map(comp, files):
        if rc != 0:
            print('FAIL:', f, err)
            sys.exit(rc)
print('Todos os', len(files), 'modulos recompilados compilados com sucesso!')
"
if ($LASTEXITCODE -ne 0) { throw "Falha na compilacao dos modulos estaticos gerados." }

# 3. Link hm2_recomp.exe (Windows x64)
Get-Process hm2_recomp, hm2_launcher -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 150
Write-Host "[LINK] Gerando hm2_recomp.exe (Windows x64 PE32+)..." -ForegroundColor Green
$RecompObjs = @(
    "$BuildObj\hm2_sha256.o", "$BuildObj\hm2_config.o", "$BuildObj\hm2_gamepad.o", "$BuildObj\hm2_mod_hooks.o", "$BuildObj\hm2_vfs.o",
    "$BuildObj\hm2_formats.o", "$BuildObj\hm2_i18n.o", "$BuildObj\hm2_audio.o",
    "$BuildObj\hm2_gfx_common.o", "$BuildObj\hm2_gfx_d3d11.o", "$BuildObj\hm2_gfx_opengl.o",
    "$BuildObj\hm2_gfx_vulkan.o", "$BuildObj\hm2_arena_rt.o", "$BuildObj\hm2_win32_gl_dx.o",
    "$BuildObj\hm2_x86_core.o", "$BuildObj\hm2_decompiled_core.o",
    "$BuildObj\hm2_recomp_main.o"
) + (Get-ChildItem "$BuildObj\hm2_recomp_*.o" | Where-Object { $_.Name -ne "hm2_recomp_main.o" } | ForEach-Object { $_.FullName })

$RspFile = Join-Path $BuildObj "recomp_objs.rsp"
($RecompObjs | ForEach-Object { '"' + ($_ -replace '\\','/') + '"' }) -join "`n" | Set-Content -Path $RspFile -Encoding ASCII

& $Gcc -m64 -mwindows "-Wl,--stack,8388608" "@$RspFile" -o "$Root\hm2_recomp.exe" -ld3d11 -ldxgi -ld3dcompiler -luuid -lopengl32 -lgdi32 -luser32 -lwinmm -lshell32 -lole32
if ($LASTEXITCODE -ne 0) { throw "Falha ao linkar hm2_recomp.exe" }

# 4. Link hm2_launcher.exe (Windows x64)
Write-Host "[LINK] Gerando hm2_launcher.exe (Windows x64 PE32+)..." -ForegroundColor Green
$Windres = Join-Path (Split-Path $Gcc -Parent) "windres.exe"
$LauncherResObj = Join-Path $BuildObj "hm2_launcher_res.o"
$LauncherObjs = @("$BuildObj\hm2_launcher_main.o", "$BuildObj\hm2_sha256.o", "$BuildObj\hm2_config.o", "$BuildObj\hm2_gamepad.o")
if (Test-Path $Windres) {
    & $Windres -i "$Root\src\launcher\hm2_launcher.rc" -o $LauncherResObj -O coff
    if ($LASTEXITCODE -ne 0) { throw "Falha ao compilar hm2_launcher.rc" }
    $LauncherObjs += $LauncherResObj
}
& $Gcc -m64 -mwindows @LauncherObjs `
    -o "$Root\hm2_launcher.exe" -lgdi32 -luser32 -lcomctl32 -lwinmm -lshell32 -lole32 -luxtheme -ldwmapi
if ($LASTEXITCODE -ne 0) { throw "Falha ao linkar hm2_launcher.exe" }

# 5. Build standalone independent mod plugin DLLs in mods/*/src/*.c
Get-ChildItem "$Root\mods" -Directory -ErrorAction SilentlyContinue | ForEach-Object {
    $modDir = $_.FullName
    $srcDir = Join-Path $modDir "src"
    if (Test-Path $srcDir) {
        $cFiles = Get-ChildItem "$srcDir\*.c"
        if ($cFiles.Count -gt 0) {
            $dllOut = Join-Path $modDir "$($_.Name).dll"
            Write-Host "[MOD] Compilando plugin independente $($_.Name).dll..." -ForegroundColor Magenta
            & $Gcc -std=c11 -O2 -shared -m64 -Wall -Wextra -Wno-unused-parameter $IncArg ($cFiles | ForEach-Object { $_.FullName }) -o $dllOut -luser32 -lws2_32
            if ($LASTEXITCODE -ne 0) { throw "Falha ao compilar plugin mod $($_.Name).dll" }
        }
    }
}

Write-Host "[OK] Build x64 finalizado: hm2_launcher.exe, hm2_recomp.exe e plugins de mods prontos!" -ForegroundColor Green
