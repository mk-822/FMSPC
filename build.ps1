param([string]$OutputPath = 'FMSPC.exe')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $sources = @(
        'src/rsn.cpp', 'src/opm_fit.cpp', 'third_party/ymfm/ymfm_opm.cpp',
        'src/main.cpp', 'src/spc.cpp', 'src/timbre.cpp', 'src/hit.cpp', 'src/mdx.cpp', 'src/pcm.cpp',
        'third_party/gme/Snes_Spc.cpp', 'third_party/gme/Spc_Cpu.cpp',
        'third_party/gme/Spc_Dsp.cpp'
    )
    & g++ -std=c++17 -O3 -DNDEBUG -DBLARGG_LITTLE_ENDIAN -fwrapv -Wall -Wextra -I third_party/gme -isystem third_party/ymfm -static -s -municode @sources -lcomdlg32 -o $OutputPath
    if ($LASTEXITCODE -ne 0) { throw "Compiler exited with $LASTEXITCODE" }
    Get-Item -LiteralPath $OutputPath
} finally {
    Pop-Location
}
