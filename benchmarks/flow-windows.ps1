param(
    [Parameter(Mandatory = $true)][string]$OursExe,
    [Parameter(Mandatory = $true)][string]$TheirsExe,
    [Parameter(Mandatory = $true)][string]$Fixture,
    [Parameter(Mandatory = $true)][string]$OutDir,
    [int]$GuiRounds = 3,
    [ValidateSet('all', 'flow', 'bench')][string]$Stage = 'all'
)

$ErrorActionPreference = 'Stop'
$CliTimeoutMs = 60000
$BenchTimeoutMs = 600000

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $OutDir 'logs') | Out-Null

$recordsFile = Join-Path $OutDir 'records.jsonl'
$records = New-Object System.Collections.Generic.List[object]
$workRoot = Join-Path $env:RUNNER_TEMP ("sn-flow-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $workRoot | Out-Null

function Add-Record {
    param([string]$Version, [string]$Phase, [string]$Metric, [int]$Round, $Ms, [bool]$Ok = $true, $Extra = $null)
    $rec = [ordered]@{
        version = $Version
        phase   = $Phase
        metric  = $Metric
        round   = $Round
        ms      = $Ms
        ok      = $Ok
    }
    if ($null -ne $Extra) { $rec.extra = $Extra }
    $obj = [pscustomobject]$rec
    $script:records.Add($obj)
    $obj | ConvertTo-Json -Compress -Depth 6 | Add-Content -Encoding utf8 -Path $script:recordsFile
    Write-Host ("[rec] {0}/{1}/{2} r{3} = {4} ms ok={5}" -f $Version, $Phase, $Metric, $Round, $Ms, $Ok)
}

function Quote-Arg {
    param([string]$a)
    if ($a -match '[\s"]') { return '"' + ($a -replace '"', '\"') + '"' }
    return $a
}

function Join-Args {
    param([string[]]$list)
    if ($null -eq $list -or $list.Count -eq 0) { return '' }
    return (($list | ForEach-Object { Quote-Arg $_ }) -join ' ')
}

function New-IsolatedEnv {
    param([string]$Tag, [int]$Round)
    $root = Join-Path $workRoot ("{0}-r{1}" -f $Tag, $Round)
    $roaming = Join-Path $root 'AppData\Roaming'
    $local = Join-Path $root 'AppData\Local'
    New-Item -ItemType Directory -Force -Path $roaming, $local | Out-Null
    return @{
        APPDATA             = $roaming
        LOCALAPPDATA        = $local
        SPEEDYNOTE_ISOLATED = '1'
    }
}

function Push-Env {
    param([hashtable]$EnvMap)
    $saved = @{}
    foreach ($k in $EnvMap.Keys) {
        $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process')
        [Environment]::SetEnvironmentVariable($k, $EnvMap[$k], 'Process')
    }
    return $saved
}

function Pop-Env {
    param([hashtable]$Saved)
    foreach ($k in $Saved.Keys) {
        [Environment]::SetEnvironmentVariable($k, $Saved[$k], 'Process')
    }
}

# Runs a CLI command and measures wall time until process exit.
# Uses ProcessStartInfo.ArgumentList so quoting is never hand-rolled.
function Measure-Cli {
    param(
        [string]$Version, [string]$Exe, [string]$Tag, [string]$Phase, [string]$Metric,
        [string[]]$ArgList, [int]$Round, [string]$OutFile = ''
    )
    $logOut = Join-Path $OutDir ("logs\{0}-{1}-r{2}.out" -f $Tag, $Metric, $Round)
    $logErr = Join-Path $OutDir ("logs\{0}-{1}-r{2}.err" -f $Tag, $Metric, $Round)
    if ($OutFile -and (Test-Path $OutFile)) { Remove-Item -Force $OutFile }

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $Exe
    foreach ($a in $ArgList) { $psi.ArgumentList.Add($a) }
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true

    $envMap = New-IsolatedEnv -Tag $Tag -Round $Round
    $saved = Push-Env $envMap
    $stdout = ''
    $stderr = ''
    $exit = -1
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    try {
        Write-Host ("[cli] {0} {1} r{2}: {3} {4}" -f $Tag, $Metric, $Round, $Exe, (Join-Args $ArgList))
        $p = [System.Diagnostics.Process]::Start($psi)
        $outTask = $p.StandardOutput.ReadToEndAsync()
        $errTask = $p.StandardError.ReadToEndAsync()
        if ($p.WaitForExit($CliTimeoutMs)) {
            $exit = $p.ExitCode
        } else {
            try { & taskkill /PID $p.Id /T /F 2>&1 | Out-Null } catch {}
            $exit = -999
            $p.WaitForExit(5000) | Out-Null
        }
        if ($outTask.Wait(3000)) { $stdout = $outTask.Result } else { $stdout = '<stdout not closed>' }
        if ($errTask.Wait(3000)) { $stderr = $errTask.Result } else { $stderr = '<stderr not closed>' }
    } catch {
        $exit = -998
        $stderr = "ERROR: $_"
    } finally {
        $sw.Stop()
        Pop-Env $saved
    }
    Set-Content -Encoding utf8 -Path $logOut -Value $stdout
    Set-Content -Encoding utf8 -Path $logErr -Value $stderr
    $extra = [ordered]@{ exit = $exit; cmd = (Join-Args $ArgList) }
    if ($OutFile -and (Test-Path $OutFile)) { $extra['out_bytes'] = (Get-Item $OutFile).Length }
    Add-Record -Version $Version -Phase $Phase -Metric $Metric -Round $Round -Ms ([math]::Round($sw.Elapsed.TotalMilliseconds, 3)) -Ok ($exit -eq 0) -Extra $extra
}

# Launches the GUI, times until a main window exists, then until the process
# stops burning CPU (render settled), records RSS/CPU, then closes it.
function Measure-Gui {
    param([string]$Version, [string]$Exe, [string]$Tag, [string]$Metric, [string[]]$ArgList, [int]$Round, [hashtable]$ExtraEnv = @{})
    $envMap = New-IsolatedEnv -Tag $Tag -Round $Round
    foreach ($k in $ExtraEnv.Keys) { $envMap[$k] = $ExtraEnv[$k] }
    $windowMs = $null
    $settleMs = $null
    $rssMb = $null
    $peakMb = $null
    $cpuMs = $null
    $exitedEarly = $null

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $Exe
    foreach ($a in $ArgList) { $psi.ArgumentList.Add($a) }
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $false

    $saved = Push-Env $envMap
    try {
        Write-Host ("[gui] {0} {1} r{2}: {3} {4}" -f $Tag, $Metric, $Round, $Exe, (Join-Args $ArgList))
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $p = [System.Diagnostics.Process]::Start($psi)
        while ($sw.ElapsedMilliseconds -lt 25000) {
            $p.Refresh()
            if ($p.HasExited) { $exitedEarly = $p.ExitCode; break }
            if ($p.MainWindowHandle -ne [IntPtr]::Zero) { $windowMs = $sw.ElapsedMilliseconds; break }
            Start-Sleep -Milliseconds 10
        }
        if ($null -ne $windowMs) {
            # Wait until the process stops burning CPU (render/init settled).
            $last = $p.TotalProcessorTime
            $stable = 0
            $limit = $windowMs + 20000
            while ($sw.ElapsedMilliseconds -lt $limit) {
                Start-Sleep -Milliseconds 200
                $p.Refresh()
                if ($p.HasExited) { break }
                $cur = $p.TotalProcessorTime
                $deltaMs = ($cur - $last).TotalMilliseconds
                $last = $cur
                if ($deltaMs -lt 30) { $stable++ } else { $stable = 0 }
                if ($stable -ge 2) { break }
            }
            $settleMs = $sw.ElapsedMilliseconds
            $p.Refresh()
            $rssMb = [math]::Round($p.WorkingSet64 / 1MB, 1)
            $peakMb = [math]::Round($p.PeakWorkingSet64 / 1MB, 1)
            $cpuMs = [math]::Round($p.TotalProcessorTime.TotalMilliseconds, 1)
            if (-not $p.HasExited) {
                [void]$p.CloseMainWindow()
                Start-Sleep -Milliseconds 600
                if (-not $p.HasExited) { try { & taskkill /PID $p.Id /T /F 2>&1 | Out-Null } catch {} }
            }
        } elseif (-not $p.HasExited) {
            try { & taskkill /PID $p.Id /T /F 2>&1 | Out-Null } catch {}
        }
        if ($null -eq $exitedEarly -and $null -ne $p) {
            try { $p.Refresh(); if ($p.HasExited) { $exitedEarly = $p.ExitCode } } catch {}
        }
    } catch {
        Write-Host "ERROR: $_"
    } finally {
        Pop-Env $saved
    }
    $extra = [ordered]@{ window_ms = $windowMs; settle_ms = $settleMs; rss_mb = $rssMb; peak_rss_mb = $peakMb; cpu_ms = $cpuMs; exited_early = $exitedEarly }
    Add-Record -Version $Version -Phase 'gui' -Metric $Metric -Round $Round -Ms $windowMs -Ok ($null -ne $windowMs) -Extra $extra
    if ($null -ne $settleMs) {
        Add-Record -Version $Version -Phase 'gui' -Metric ($Metric + '.settle') -Round $Round -Ms $settleMs -Ok $true -Extra $extra
    }
}

# Runs our own in-app benchmark harness (`--benchmark ...`) and captures JSON.
function Invoke-Benchmark {
    param([string]$Tag, [string]$BenchArgs, [string]$OutName, [hashtable]$ExtraEnv = @{})
    $outJson = Join-Path $OutDir $OutName
    $logFile = Join-Path $OutDir ("logs\{0}.log" -f $OutName)
    if (Test-Path $outJson) { Remove-Item -Force $outJson }

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $script:OursExe
    foreach ($a in ($BenchArgs.Split(' ') + @('--benchmark-out', $outJson))) { $psi.ArgumentList.Add($a) }
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true

    $envMap = @{
        APPDATA      = (Join-Path $workRoot "bench-$Tag\Roaming")
        LOCALAPPDATA = (Join-Path $workRoot "bench-$Tag\Local")
    }
    New-Item -ItemType Directory -Force -Path $envMap.APPDATA, $envMap.LOCALAPPDATA | Out-Null
    foreach ($k in $ExtraEnv.Keys) { $envMap[$k] = $ExtraEnv[$k] }

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $exit = -1
    $stdout = ''
    $stderr = ''
    $saved = Push-Env $envMap
    try {
        Write-Host ("[bench] {0}: {1} {2}" -f $OutName, $psi.FileName, ($BenchArgs + ' --benchmark-out ' + $outJson))
        $p = [System.Diagnostics.Process]::Start($psi)
        $outTask = $p.StandardOutput.ReadToEndAsync()
        $errTask = $p.StandardError.ReadToEndAsync()
        if ($p.WaitForExit($BenchTimeoutMs)) {
            $exit = $p.ExitCode
        } else {
            try { & taskkill /PID $p.Id /T /F 2>&1 | Out-Null } catch {}
            $exit = -999
            $p.WaitForExit(5000) | Out-Null
        }
        if ($outTask.Wait(5000)) { $stdout = $outTask.Result } else { $stdout = '<stdout not closed>' }
        if ($errTask.Wait(3000)) { $stderr = $errTask.Result } else { $stderr = '<stderr not closed>' }
    } catch {
        $exit = -998
        $stderr = "ERROR: $_"
    } finally {
        $sw.Stop()
        Pop-Env $saved
    }
    Set-Content -Encoding utf8 -Path $logFile -Value $stdout
    Set-Content -Encoding utf8 -Path ($logFile + '.err') -Value $stderr
    Add-Record -Version 'ours' -Phase 'benchmark' -Metric $OutName -Round 0 -Ms ([math]::Round($sw.Elapsed.TotalMilliseconds, 3)) -Ok ($exit -eq 0) -Extra ([ordered]@{ exit = $exit; out = $OutName })
}

# --- environment info -------------------------------------------------------
if ($Stage -ne 'bench') {
    $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $os = Get-CimInstance Win32_OperatingSystem
    $info = [ordered]@{
        timestamp  = (Get-Date).ToUniversalTime().ToString('o')
        runner     = $env:RUNNER_NAME
        os         = $os.Caption
        os_version = $os.Version
        cpu        = $cpu.Name
        cores      = $cpu.NumberOfCores
        logical    = $cpu.NumberOfLogicalProcessors
        ram_gb     = [math]::Round($os.TotalVisibleMemorySize / 1MB, 1)
        fixture    = $Fixture
        ours       = [ordered]@{ exe = $OursExe; sha256 = (Get-FileHash $OursExe -Algorithm SHA256).Hash; bytes = (Get-Item $OursExe).Length }
        upstream   = [ordered]@{ exe = $TheirsExe; sha256 = (Get-FileHash $TheirsExe -Algorithm SHA256).Hash; bytes = (Get-Item $TheirsExe).Length }
    }
    $info | ConvertTo-Json -Depth 6 | Set-Content -Encoding utf8 (Join-Path $OutDir 'info.json')
}

if ($Stage -ne 'bench') {
    $targets = @(
        @{ Version = 'ours'; Exe = $OursExe; Tag = 'ours' },
        @{ Version = 'upstream'; Exe = $TheirsExe; Tag = 'upstream' }
    )

    foreach ($t in $targets) {
        $v = $t.Version; $exe = $t.Exe; $tag = $t.Tag
        Write-Host "=== $v : $exe"

        # 1. CLI startup (--version)
        for ($r = 1; $r -le 3; $r++) {
            Measure-Cli -Version $v -Exe $exe -Tag $tag -Phase 'startup' -Metric 'cli.version' -ArgList @('--version') -Round $r
        }

        # 2. GUI cold start (no document)
        for ($r = 1; $r -le $GuiRounds; $r++) {
            Measure-Gui -Version $v -Exe $exe -Tag $tag -Metric 'cold.launch' -ArgList @() -Round $r
            Start-Sleep -Milliseconds 300
        }

        # 3. GUI cold start with the fixture notebook passed on the command line
        for ($r = 1; $r -le $GuiRounds; $r++) {
            Measure-Gui -Version $v -Exe $exe -Tag $tag -Metric 'open.notebook' -ArgList @($Fixture) -Round $r
            Start-Sleep -Milliseconds 300
        }

        # 3b. Ours only: same launches with the GPU canvas disabled, to tell
        # whether the open/settle cost sits in GPU initialisation.
        if ($v -eq 'ours') {
            for ($r = 1; $r -le $GuiRounds; $r++) {
                Measure-Gui -Version $v -Exe $exe -Tag $tag -Metric 'cold.launch.gpu0' -ArgList @() -Round $r -ExtraEnv @{ SPEEDYNOTE_GPU = '0' }
                Start-Sleep -Milliseconds 300
            }
            for ($r = 1; $r -le $GuiRounds; $r++) {
                Measure-Gui -Version $v -Exe $exe -Tag $tag -Metric 'open.notebook.gpu0' -ArgList @($Fixture) -Round $r -ExtraEnv @{ SPEEDYNOTE_GPU = '0' }
                Start-Sleep -Milliseconds 300
            }
        }

        # 4. export-pdf on the same fixture
        for ($r = 1; $r -le 3; $r++) {
            $pdf = Join-Path $workRoot ("{0}-export-r{1}.pdf" -f $tag, $r)
            Measure-Cli -Version $v -Exe $exe -Tag $tag -Phase 'export' -Metric 'export-pdf' `
                -ArgList @('export-pdf', $Fixture, '-o', $pdf) -Round $r -OutFile $pdf
        }

        # 5. export-snbx on the same fixture
        for ($r = 1; $r -le 3; $r++) {
            $snbx = Join-Path $workRoot ("{0}-export-r{1}.snbx" -f $tag, $r)
            Measure-Cli -Version $v -Exe $exe -Tag $tag -Phase 'export' -Metric 'export-snbx' `
                -ArgList @('export-snbx', $Fixture, '-o', $snbx) -Round $r -OutFile $snbx
        }
    }
    Write-Host "flow stage done"
}

# --- our own detailed in-app benchmark (only our build ships --benchmark) ----
if ($Stage -ne 'flow') {
    Invoke-Benchmark -Tag 'gpu' -BenchArgs '--benchmark' -OutName 'ours-bench-gpu.json'
    Invoke-Benchmark -Tag 'cpu' -BenchArgs '--benchmark' -OutName 'ours-bench-cpu.json' -ExtraEnv @{ SPEEDYNOTE_GPU = '0' }
    Invoke-Benchmark -Tag 'scale' -BenchArgs '--benchmark=open,scroll,zoom,memory --benchmark-profiles=scale500,scale1000,scale3000' -OutName 'ours-bench-scale.json'
    Write-Host "bench stage done"
}

# Human-readable summary
$lines = @()
$lines += "# Flow measurements"
$lines += ""
$lines += "| version | phase | metric | round | ms | ok | extra |"
$lines += "|---|---|---|---|---:|---|---|"
foreach ($rec in $records) {
    $extraStr = ''
    if ($null -ne $rec.extra) { $extraStr = ($rec.extra | ConvertTo-Json -Compress -Depth 6) }
    $lines += ("| {0} | {1} | {2} | {3} | {4} | {5} | {6} |" -f $rec.version, $rec.phase, $rec.metric, $rec.round, $rec.ms, $rec.ok, $extraStr)
}
$lines | Set-Content -Encoding utf8 (Join-Path $OutDir ("summary-{0}.md" -f $Stage))
Write-Host "wrote $OutDir\summary-$Stage.md"
