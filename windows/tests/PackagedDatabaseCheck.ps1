param(
    [Parameter(Mandatory)][string]$Archive,
    [string]$Installer,
    [string]$ExpectedVersion,
    [string]$PostgresBin = $env:PGBIN,
    [switch]$IncludeMongo
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($PostgresBin)) {
    throw 'Pass the bin directory from a full PostgreSQL installation or set PGBIN.'
}
$archivePath = (Resolve-Path -LiteralPath $Archive).Path
$installerPath = if ($Installer) { (Resolve-Path -LiteralPath $Installer).Path }
$postgres = (Resolve-Path -LiteralPath $PostgresBin).Path
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/')
$scratch = Join-Path $temp ('dbcowboy-packaged-db-' + [Guid]::NewGuid().ToString('N'))
$data = Join-Path $scratch 'postgres'
$log = Join-Path $scratch 'postgres.log'
$initdb = Join-Path $postgres 'initdb.exe'
$pg_ctl = Join-Path $postgres 'pg_ctl.exe'
$psql = Join-Path $postgres 'psql.exe'
$variables = @('DBCOWBOY_STARTUP_POSTGRES_URI', 'DBCOWBOY_STARTUP_SQLITE_FILE', 'DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE')
if ($IncludeMongo) { $variables += 'DBCOWBOY_STARTUP_MONGO_URI' }
$previous = @{}
foreach ($name in $variables) { $previous[$name] = [Environment]::GetEnvironmentVariable($name) }
$started = $false
$mongoProcess = $null

function Get-FixturePort {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    try {
        $listener.Start()
        return $listener.LocalEndpoint.Port
    } finally {
        $listener.Stop()
    }
}

New-Item -ItemType Directory -Path $scratch | Out-Null
try {
    $port = Get-FixturePort
    & $initdb -D $data -A trust -U cowboy --encoding=UTF8 --no-locale
    if ($LASTEXITCODE -ne 0) { throw 'PostgreSQL fixture initialization failed.' }
    & $pg_ctl -D $data -l $log -o "-h 127.0.0.1 -p $port" -w -t 25 start
    if ($LASTEXITCODE -ne 0) {
        if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log -Tail 25 | Write-Host }
        throw 'PostgreSQL fixture startup failed.'
    }
    $started = $true
    $env:DBCOWBOY_STARTUP_POSTGRES_URI = "postgresql://cowboy@127.0.0.1:$port/postgres?sslmode=disable"
    & $psql $env:DBCOWBOY_STARTUP_POSTGRES_URI -X -q -v ON_ERROR_STOP=1 -f (Join-Path $repo '.github/fixtures/shipments.sql')
    if ($LASTEXITCODE -ne 0) { throw 'PostgreSQL fixture seeding failed.' }

    dotnet run --project (Join-Path $PSScriptRoot 'DbCowboy.SqliteChecks') -c Release -- --startup-fixtures $scratch
    if ($LASTEXITCODE -ne 0) { throw 'SQLite file workspace checks failed.' }
    $env:DBCOWBOY_STARTUP_SQLITE_FILE = Join-Path $scratch 'shipments.db'
    $env:DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE = Join-Path $scratch 'faulty.db'
    if ($IncludeMongo) {
        $mongod = (Get-Command mongod.exe -CommandType Application).Path
        $mongosh = (Get-Command mongosh.exe -CommandType Application).Path
        $mongoPort = Get-FixturePort
        $mongoData = Join-Path $scratch 'mongo'
        $mongoLog = Join-Path $scratch 'mongo.log'
        New-Item -ItemType Directory -Path $mongoData | Out-Null
        $mongoProcess = Start-Process -FilePath $mongod -ArgumentList @(
            '--bind_ip', '127.0.0.1', '--port', $mongoPort, '--auth',
            '--dbpath', ('"' + $mongoData + '"'), '--logpath', ('"' + $mongoLog + '"')
        ) -PassThru -WindowStyle Hidden
        $target = "mongodb://127.0.0.1:$mongoPort/admin?directConnection=true&serverSelectionTimeoutMS=1000"
        $ready = $false
        for ($attempt = 0; $attempt -lt 20 -and !$mongoProcess.HasExited; $attempt++) {
            if (Test-Path -LiteralPath $mongoLog) {
                $ready = Select-String -LiteralPath $mongoLog -SimpleMatch '"msg":"Waiting for connections"' -Quiet
                if ($ready) { break }
            }
            Start-Sleep -Seconds 1
        }
        if (!$ready -or $mongoProcess.HasExited) {
            if (Test-Path -LiteralPath $mongoLog) { Get-Content -LiteralPath $mongoLog -Tail 20 | Write-Host }
            throw 'MongoDB fixture startup failed.'
        }
        & $mongosh $target --quiet --eval 'db.createUser({user:"cowboy_root",pwd:"cowboy-root-fixture",roles:["root"]})'
        if ($LASTEXITCODE -ne 0) { throw 'MongoDB fixture administrator setup failed.' }
        & $mongosh $target --quiet -u cowboy_root -p cowboy-root-fixture --authenticationDatabase admin (Join-Path $repo '.github/fixtures/mongo.js')
        if ($LASTEXITCODE -ne 0) { throw 'MongoDB fixture seeding failed.' }
        $env:DBCOWBOY_STARTUP_MONGO_URI = "mongodb://cowboy_reader:cowboy-mongo-fixture@127.0.0.1:$mongoPort/cowboy_mongo_fixture"
    }
    $buildCheck = @{}
    if ($ExpectedVersion) { $buildCheck.ExpectedVersion = $ExpectedVersion }
    & (Join-Path $PSScriptRoot 'StartupCheck.ps1') -Archive $archivePath @buildCheck
    if ($installerPath) { & (Join-Path $PSScriptRoot 'StartupCheck.ps1') -Installer $installerPath @buildCheck }
    $clean = & $psql $env:DBCOWBOY_STARTUP_POSTGRES_URI -X -At -v ON_ERROR_STOP=1 -f (Join-Path $repo '.github/fixtures/postgres-staged-cleanup.sql')
    if ($LASTEXITCODE -ne 0 -or $clean -cne 't') { throw 'The packaged PostgreSQL checks left a staged test row or table behind.' }
} finally {
    foreach ($name in $variables) { [Environment]::SetEnvironmentVariable($name, $previous[$name]) }
    try {
        if ($mongoProcess) {
            try {
                if (!$mongoProcess.HasExited) {
                    Stop-Process -InputObject $mongoProcess
                    if (!$mongoProcess.WaitForExit(5000)) { throw 'Could not stop the MongoDB fixture.' }
                }
            } finally { $mongoProcess.Dispose() }
        }
    } finally {
        if ($started -or (Test-Path -LiteralPath (Join-Path $data 'postmaster.pid'))) {
            & $pg_ctl -D $data -m fast -w -t 25 stop
            if ($LASTEXITCODE -ne 0) { throw "Could not stop the PostgreSQL fixture at $data." }
        }
    }
    $resolved = (Resolve-Path -LiteralPath $scratch).Path
    if ((Split-Path $resolved -Parent) -eq $temp -and (Split-Path $resolved -Leaf) -match '^dbcowboy-packaged-db-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
