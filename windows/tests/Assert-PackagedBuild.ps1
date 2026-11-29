param(
    [Parameter(Mandatory)][ValidatePattern('^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$')][string]$ExpectedVersion,
    [string]$Payload,
    [string]$Installer
)

$ErrorActionPreference = 'Stop'
if (!$Payload -and !$Installer) { throw 'Pass an extracted payload or an installer to verify.' }

function Assert-Version([string]$File, [bool]$AllowBuildMetadata) {
    $info = (Get-Item -LiteralPath $File).VersionInfo
    $numeric = "$($info.FileMajorPart).$($info.FileMinorPart).$($info.FileBuildPart).$($info.FilePrivatePart)"
    $product = ([string]$info.ProductVersion).Trim()
    if ($AllowBuildMetadata) { $product = ($product -split '\+', 2)[0] }
    if ($numeric -cne "$ExpectedVersion.0" -or $product -cne $ExpectedVersion) {
        throw "Unexpected version in $([IO.Path]::GetFileName($File)). Expected $ExpectedVersion, found file $numeric and product '$product'."
    }
}

if ($Installer) { Assert-Version $Installer $false }
if (!$Payload) { return }

$root = (Resolve-Path -LiteralPath $Payload).Path.TrimEnd('\', '/')
$prefix = $root + [IO.Path]::DirectorySeparatorChar
$manifest = Get-Content -LiteralPath (Join-Path $root 'payload-manifest.json') -Raw | ConvertFrom-Json
$verified = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($entry in $manifest) {
    $relative = [string]$entry.Path
    if (!$relative -or [IO.Path]::IsPathRooted($relative) -or $relative -match '(^|[\\/])\.{1,2}([\\/]|$)' -or
        $relative.Contains(':') -or $entry.Sha256 -notmatch '^[0-9a-fA-F]{64}$' -or $null -eq $entry.Bytes -or $entry.Bytes -lt 0) {
        throw 'Invalid entry in the Windows payload manifest.'
    }
    $path = [IO.Path]::GetFullPath((Join-Path $root $relative))
    if (!$path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) -or !$verified.Add($path)) {
        throw "Invalid or duplicate path in the Windows payload manifest: $relative"
    }
    $file = Get-Item -LiteralPath $path
    if ($file.PSIsContainer -or $file.Length -ne $entry.Bytes -or
        (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $entry.Sha256) {
        throw "Payload contents differ from the manifest for $relative."
    }
}

foreach ($required in @('DbCowboy.exe', 'DbCowboy.dll', 'DbCowboy.pri', 'App.xbf')) {
    if (!$verified.Contains((Join-Path $root $required))) { throw "The Windows payload manifest omits $required." }
}
Assert-Version (Join-Path $root 'DbCowboy.exe') $true
Assert-Version (Join-Path $root 'DbCowboy.dll') $true
