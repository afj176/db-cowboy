param(
    [Parameter(Mandatory, ParameterSetName = 'Portable')][string]$Archive,
    [Parameter(Mandatory, ParameterSetName = 'Installed')][string]$Installer,
    [string]$ExpectedVersion
)

$ErrorActionPreference = 'Stop'
$target = if ($Installer) { $Installer } else { $Archive }
$package = (Resolve-Path -LiteralPath $target).Path
$verify = Join-Path $PSScriptRoot 'Assert-PackagedBuild.ps1'
if ($Installer -and $ExpectedVersion) { & $verify -ExpectedVersion $ExpectedVersion -Installer $package }
$scratchRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$scratch = Join-Path $scratchRoot ('dbcowboy-startup-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $scratch | Out-Null

try {
    if ($Installer) {
        $installDir = $null
        $registration = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\DbCowboy.Postgres_is1'
        $shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'DB Cowboy\DB Cowboy.lnk'
        $uninstallShortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'DB Cowboy\Uninstall DB Cowboy.lnk'
        if ((Test-Path -LiteralPath $registration) -or (Test-Path -LiteralPath $shortcut) -or (Test-Path -LiteralPath $uninstallShortcut)) {
            throw 'The installer startup check requires a runner without an existing DB Cowboy installation.'
        }

        $installDir = Join-Path $scratch 'installed'
        $uninstaller = Join-Path $installDir 'unins000.exe'
        $installLog = Join-Path $scratch 'install.log'
        $setup = Start-Process -FilePath $package -ArgumentList @(
            '/VERYSILENT', '/SUPPRESSMSGBOXES', '/SP-', '/NORESTART', '/NOCLOSEAPPLICATIONS',
            ('/DIR="' + $installDir + '"'), ('/LOG="' + $installLog + '"')
        ) -Wait -PassThru -WindowStyle Hidden
        if ($setup.ExitCode -ne 0) {
            if (Test-Path -LiteralPath $installLog) { Get-Content -LiteralPath $installLog -Tail 40 | Write-Host }
            throw "DB Cowboy Setup exited with code $($setup.ExitCode)."
        }
        $property = Get-ItemProperty -LiteralPath $registration -Name InstallLocation, DisplayVersion
        if ($property.InstallLocation.TrimEnd('\') -ne $installDir -or
            -not (Test-Path -LiteralPath (Join-Path $installDir 'DbCowboy.exe') -PathType Leaf) -or
            -not (Test-Path -LiteralPath $uninstaller -PathType Leaf)) {
            throw 'DB Cowboy Setup did not register the test installation with its executable and uninstaller.'
        }
        if ($ExpectedVersion -and $property.DisplayVersion -cne $ExpectedVersion) {
            throw 'DB Cowboy Setup registered a version different from the expected build version.'
        }
        if (-not (Test-Path -LiteralPath $shortcut -PathType Leaf) -or -not (Test-Path -LiteralPath $uninstallShortcut -PathType Leaf)) {
            throw 'DB Cowboy Setup did not create both Start menu shortcuts.'
        }
        $shell = New-Object -ComObject WScript.Shell
        $link = $shell.CreateShortcut($shortcut)
        if ($link.TargetPath -ne (Join-Path $installDir 'DbCowboy.exe')) {
            throw 'The installed Start menu shortcut does not launch the test installation.'
        }
        if ($shell.CreateShortcut($uninstallShortcut).TargetPath -ne $uninstaller) {
            throw 'The uninstall shortcut does not target the test uninstaller.'
        }
    } else {
        Expand-Archive -LiteralPath $package -DestinationPath $scratch
    }
    $executables = @(Get-ChildItem -LiteralPath $scratch -Recurse -File -Filter 'DbCowboy.exe')
    if ($executables.Count -ne 1) { throw 'The package must provide one DbCowboy.exe.' }
    if ($ExpectedVersion) { & $verify -ExpectedVersion $ExpectedVersion -Payload $executables[0].DirectoryName }
    $report = Join-Path $scratch 'startup-report.txt'
    $process = Start-Process -FilePath $executables[0].FullName -WorkingDirectory $executables[0].DirectoryName `
        -ArgumentList @('--startup-check', ('"' + $report + '"')) -PassThru -WindowStyle Hidden
    try {
        if (-not $process.WaitForExit(60000)) {
            $process.Kill()
            $process.WaitForExit(5000) | Out-Null
            throw 'The packaged Windows app did not complete its startup check within 60 seconds.'
        }
        if (-not (Test-Path -LiteralPath $report -PathType Leaf)) {
            throw "The packaged Windows app exited with code $($process.ExitCode) without a startup report."
        }
        $message = Get-Content -LiteralPath $report -Raw
        if ($process.ExitCode -ne 0 -or -not $message.StartsWith('Windows startup check passed:', [StringComparison]::Ordinal)) {
            throw $message.Trim()
        }
    } finally {
        $process.Dispose()
    }
} finally {
    try {
        if ($Installer -and $installDir) {
            if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
                $uninstall = Start-Process -FilePath $uninstaller `
                    -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') `
                    -Wait -PassThru -WindowStyle Hidden
                if ($uninstall.ExitCode -ne 0) { throw "DB Cowboy Uninstall exited with code $($uninstall.ExitCode)." }
            }
            $deadline = [Diagnostics.Stopwatch]::StartNew()
            while ((Test-Path -LiteralPath $installDir) -and $deadline.Elapsed.TotalSeconds -lt 10) {
                Start-Sleep -Milliseconds 100
            }
            if ((Test-Path -LiteralPath $registration) -or (Test-Path -LiteralPath $shortcut) -or
                (Test-Path -LiteralPath $uninstallShortcut) -or (Test-Path -LiteralPath $installDir)) {
                throw 'DB Cowboy Uninstall left the installation directory, a Start menu shortcut, or its registration behind.'
            }
        }
    } finally {
        $created = (Resolve-Path -LiteralPath $scratch).Path
        $root = $scratchRoot.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
        if ($created.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) -and
            [IO.Path]::GetFileName($created).StartsWith('dbcowboy-startup-', [StringComparison]::Ordinal)) {
            Remove-Item -LiteralPath $created -Recurse -Force
        }
    }
}
Write-Output "$($PSCmdlet.ParameterSetName) package: $($message.Trim())"
