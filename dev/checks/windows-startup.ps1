# Starts the published Windows app with --startup-check the way windows/tests/StartupCheck.ps1 does (a hidden window;
# a visible one on an interactive desktop changes how the result tabs respond) and prints its report.
param([Parameter(Mandatory)][string]$Executable, [Parameter(Mandatory)][string]$Report)
$ErrorActionPreference = 'Stop'
Remove-Item -LiteralPath $Report -ErrorAction SilentlyContinue
$process = Start-Process -FilePath $Executable -WorkingDirectory (Split-Path $Executable -Parent) `
    -ArgumentList @('--startup-check', ('"' + $Report + '"')) -PassThru -WindowStyle Hidden
try {
    if (-not $process.WaitForExit(180000)) {
        $process.Kill()
        throw 'The Windows app did not finish its startup check within 180 seconds.'
    }
    if (-not (Test-Path -LiteralPath $Report -PathType Leaf)) {
        throw "The Windows app exited with code $($process.ExitCode) without a startup report."
    }
    $message = Get-Content -LiteralPath $Report -Raw
    Write-Output $message.Trim()
    if ($process.ExitCode -ne 0 -or -not $message.StartsWith('Windows startup check passed:', [StringComparison]::Ordinal)) { exit 1 }
} finally {
    $process.Dispose()
}
