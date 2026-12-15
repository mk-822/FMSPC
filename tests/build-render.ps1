param([Parameter(Mandatory = $true)][string]$Mdxmini)
$ErrorActionPreference = 'Stop'
$src = (Resolve-Path -LiteralPath (Join-Path $Mdxmini 'src')).Path
Push-Location (Split-Path $PSScriptRoot -Parent)
try {
    New-Item -ItemType Directory -Force -Path build | Out-Null
    $sources = 'mdxmini.c', 'mdx2151.c', 'mdxmml_ym2151.c', 'pdxfile.c', 'mdxfile.c', 'pcm8.c', 'ym2151.c' |
        ForEach-Object { Join-Path $src $_ }
    & gcc -std=gnu11 -O2 -I $src tests/render.c @sources -o build/render.exe -lm
    if ($LASTEXITCODE -ne 0) { throw "Compiler exited with $LASTEXITCODE" }
} finally {
    Pop-Location
}
