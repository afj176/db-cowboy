# Runs dev/checks/run.sh with Git Bash from PowerShell; every argument is passed through, for example
#   ./dev/checks/run.ps1 --engine redis --edition linux
$ErrorActionPreference = 'Stop'
$candidates = @(
    (Join-Path $env:ProgramFiles 'Git\bin\bash.exe'),
    (Join-Path ${env:ProgramFiles(x86)} 'Git\bin\bash.exe'),
    (Join-Path $env:LOCALAPPDATA 'Programs\Git\bin\bash.exe')
)
$git = Get-Command git.exe -CommandType Application -ErrorAction SilentlyContinue
if ($git) { $candidates += Join-Path (Split-Path (Split-Path $git.Source -Parent) -Parent) 'bin\bash.exe' }
$bash = $candidates | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
if (-not $bash) { throw 'Git Bash was not found. Install Git for Windows, or run dev/checks/run.sh from a bash shell.' }
& $bash (Join-Path $PSScriptRoot 'run.sh') @args
exit $LASTEXITCODE
