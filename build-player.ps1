param([string]$Mdxmini = '.\third_party\mdxmini', [string]$OutputPath = 'FMSPCPlayer.exe')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $mdxSrc = (Resolve-Path -LiteralPath (Join-Path $Mdxmini 'src')).Path
    $objDir = Join-Path $PSScriptRoot 'build\player_obj'
    New-Item -ItemType Directory -Force -Path $objDir | Out-Null

    $cFiles = @(
        (Join-Path $mdxSrc 'mdxmini.c'),
        (Join-Path $mdxSrc 'mdx2151.c'),
        (Join-Path $mdxSrc 'mdxmml_ym2151.c'),
        (Join-Path $mdxSrc 'pdxfile.c'),
        (Join-Path $mdxSrc 'mdxfile.c'),
        (Join-Path $mdxSrc 'pcm8.c'),
        (Join-Path $mdxSrc 'ym2151.c'),
        (Join-Path $PSScriptRoot 'player\mdx_mem.c')
    )

    $objs = @()
    foreach ($f in $cFiles) {
        $obj = Join-Path $objDir ([System.IO.Path]::GetFileNameWithoutExtension($f) + '.o')
        & gcc -std=gnu11 -O2 -I $mdxSrc -I player -c $f -o $obj
        if ($LASTEXITCODE -ne 0) { throw "gcc failed on $f ($LASTEXITCODE)" }
        $objs += $obj
    }

    $resObj = Join-Path $objDir 'player_res.o'
    & windres -I player player/player.rc -O coff -o $resObj
    if ($LASTEXITCODE -ne 0) { throw "windres failed ($LASTEXITCODE)" }
    $objs += $resObj

    $cppSources = @(
        'src/rsn.cpp', 'src/opm_fit.cpp', 'third_party/ymfm/ymfm_opm.cpp',
        'src/spc.cpp', 'src/timbre.cpp', 'src/hit.cpp', 'src/mdx.cpp', 'src/pcm.cpp',
        'third_party/gme/Snes_Spc.cpp', 'third_party/gme/Spc_Cpu.cpp', 'third_party/gme/Spc_Dsp.cpp',
        'third_party/ymfm/ymfm_opn.cpp', 'third_party/ymfm/ymfm_adpcm.cpp', 'third_party/ymfm/ymfm_ssg.cpp',
        'player/opna.cpp', 'player/engine.cpp', 'player/visualizer.cpp', 'player/main_gui.cpp'
    )

    & g++ -std=c++17 -O3 -DNDEBUG -DBLARGG_LITTLE_ENDIAN -fwrapv -Wall -Wextra `
        -I src -I player -I third_party/gme -isystem third_party/ymfm `
        @cppSources @objs `
        -static -s -mwindows -municode `
        -lwinmm -lcomdlg32 -lcomctl32 -lshell32 -lole32 -lgdi32 -luser32 `
        -o $OutputPath
    if ($LASTEXITCODE -ne 0) { throw "g++ link failed ($LASTEXITCODE)" }

    Get-Item -LiteralPath $OutputPath
} finally {
    Pop-Location
}
