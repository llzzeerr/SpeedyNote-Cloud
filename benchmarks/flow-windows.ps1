param(
    [Parameter(Mandatory = $true)][string]$OursExe,
    [Parameter(Mandatory = $true)][string]$TheirsExe,
    [Parameter(Mandatory = $true)][string]$Fixture,
    [Parameter(Mandatory = $true)][string]$OutDir,
    [int]$GuiRounds = 3
)

$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $OutDir 'logs') | Out-Null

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
    $script:records.Add([pscustomobject]$rec)
}

function ConvertTo-ArgString {
    param([string[]]$Items)
    return (($Items | ForEach-Object {
                if ($_ -match '\s' -and -not ($_ -match '^".*"$')) { '"' + $_ + '"' } else { $_ }
            }) -join ' ')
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

function Measure-Cli {
    param([string]$Version, [string]$Exe, [string]$Tag, [string]$Phase, [string]$Metric,
          [string[]]$Args, [int]$Round, [string]$OutFile = '')
    $logOut = Join-Path $OutDir ("logs\{0}-{1}-r{2}.out" -f $Tag, $Metric, $Round)
    $logErr = Join-Path $OutDir ("logs\{0}-{1}-r{2}.err" -f $Tag, $Metric, $Round)
    if ($OutFile -and (Test-Path $OutFile)) { Remove-Item -Force $OutFile }
    $envMap = New-IsolatedEnv -Tag $Tag -Round $Round
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $exit = -1
    $saved = Push-Env $envMap
    try {
        $p = Start-Process -FilePath $Exe -ArgumentList (ConvertTo-ArgString $Args) `
            -PassThru -NoNewWindow -RedirectStandardOutput $logOut -RedirectStandardError $logErr
        if (-not $p.WaitForExit(600000)) {
            try { & taskkill /PID $p.Id /T /F 2>$null | Out-Null } catch {}
            $exit = -999
        } else {
            $exit = $p.ExitCode
        }
    } catch {
        $exit = -998
        "ERROR: $_" | Out-File -Append -Encoding utf8 $logErr
    } finally {
        Pop-Env $saved
    }
    $sw.Stop()
    $extra = [ordered]@{ exit = $exit }
    if ($OutFile -and (Test-Path $OutFile)) { $extra['out_bytes'] = (Get-Item $OutFile).Length }
    Add-Record -Version $Version -Phase $Phase -Metric $Metric -Round $Round -Ms ([math]::Round($sw.Elapsed.TotalMilliseconds, 3)) -Ok ($exit -eq 0) -Extra $extra
}

function Measure-Gui {
    param([string]$Version, [string]$Exe, [string]$Tag, [string]$Metric, [string[]]$Args, [int]$Round)
    $envMap = New-IsolatedEnv -Tag $Tag -Round $Round
    $logOut = Join-Path $OutDir ("logs\{0}-gui-{1}-r{2}.out" -f $Tag, $Metric, $Round)
    $logErr = Join-Path $OutDir ("logs\{0}-gui-{1}-r{2}.err" -f $Tag, $Metric, $Round)
    $windowMs = $null
    $settleMs = $null
    $rssMb = $null
    $peakMb = $null
    $cpuMs = $null
    $exitedEarly = $null
    $saved = Push-Env $envMap
    try {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $p = Start-Process -FilePath $Exe -ArgumentList (ConvertTo-ArgString $Args) `
            -PassThru -NoNewWindow -RedirectStandardOutput $logOut -RedirectStandardError $logErr
        while ($sw.ElapsedMilliseconds -lt 20000) {
            $p.Refresh()
            if ($p.HasExited) { $exitedEarly = $p.ExitCode; break }
            if ($p.MainWindowHandle -ne [IntPtr]::Zero) { $windowMs = $sw.ElapsedMilliseconds; break }
            Start-Sleep -Milliseconds 10
        }
        if ($null -ne $windowMs) {
            # Wait until the process stops burning CPU (render/init settled).
            $last = $p.TotalProcessorTime
            $stable = 0
            $limit = $windowMs + 15000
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
                if (-not $p.HasExited) { try { & taskkill /PID $p.Id /T /F 2>$null | Out-Null } catch {} }
            }
        } elseif (-not $p.HasExited) {
            try { & taskkill /PID $p.Id /T /F 2>$null | Out-Null } catch {}
        }
        if ($null -eq $exitedEarly -and $null -ne $p) {
            try { $p.Refresh(); if ($p.HasExited) { $exitedEarly = $p.ExitCode } } catch {}
        }
    } catch {
        "ERROR: $_" | Out-File -Append -Encoding utf8 $logErr
    } finally {
        Pop-Env $saved
    }
    $extra = [ordered]@{ window_ms = $windowMs; settle_ms = $settleMs; rss_mb = $rssMb; peak_rss_mb = $peakMb; cpu_ms = $cpuMs; exited_early = $exitedEarly }
    Add-Record -Version $Version -Phase 'gui' -Metric $Metric -Round $Round -Ms $windowMs -Ok ($null -ne $windowMs) -Extra $extra
    if ($null -ne $settleMs) {
        Add-Record -Version $Version -Phase 'gui' -Metric ($Metric + '.settle') -Round $Round -Ms $settleMs -Ok $true -Extra $extra
    }
}

function Invoke-Benchmark {
    param([string]$Tag, [string]$BenchArgs, [string]$OutName, [int]$TimeoutMs, [hashtable]$ExtraEnv = @{})
    $outJson = Join-Path $OutDir $OutName
    $logFile = Join-Path $OutDir ("logs\{0}.log" -f $OutName)
    if (Test-Path $outJson) { Remove-Item -Force $outJson }
    $envMap = @{ APPDATA = (Join-Path $workRoot "bench-$Tag\Roaming"); LOCALAPPDATA = (Join-Path $workRoot "bench-$Tag\Local") }
    New-Item -ItemType Directory -Force -Path $envMap.APPDATA, $envMap.LOCALAPPDATA | Out-Null
    foreach ($k in $ExtraEnv.Keys) { $envMap[$k] = $ExtraEnv[$k] }
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $exit = -1
    $saved = Push-Env $envMap
    try {
        $argList = @($BenchArgs.Split(' ') + @('--benchmark-out', $outJson))
        $p = Start-Process -FilePath $script:OursExe -ArgumentList (ConvertTo-ArgString $argList) `
            -PassThru -NoNewWindow -RedirectStandardOutput $logFile -RedirectStandardError ($logFile + '.err')
        if (-not $p.WaitForExit($TimeoutMs)) {
            try { & taskkill /PID $p.Id /T /F 2>$null | Out-Null } catch {}
            $exit = -999
        } else {
            $exit = $p.ExitCode
        }
    } catch {
        $exit = -998
        "ERROR: $_" | Out-File -Append -Encoding utf8 ($logFile + '.err')
    } finally {
        Pop-Env $saved
    }
    $sw.Stop()
    Add-Record -Version 'ours' -Phase 'benchmark' -Metric $OutName -Round 0 -Ms ([math]::Round($sw.Elapsed.TotalMilliseconds, 3)) -Ok ($exit -eq 0) -Extra ([ordered]@{ exit = $exit; out = $OutName })
}

# --- environment info -------------------------------------------------------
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

$targets = @(
    @{ Version = 'ours'; Exe = $OursExe; Tag = 'ours' },
    @{ Version = 'upstream'; Exe = $TheirsExe; Tag = 'upstream' }
)

foreach ($t in $targets) {
    $v = $t.Version; $exe = $t.Exe; $tag = $t.Tag
    Write-Host "=== $v : $exe"

    # 1. CLI startup (--version)
    for ($r = 1; $r -le 3; $r++) {
        Measure-Cli -Version $v -Exe $exe -Tag $tag -Phase 'startup' -Metric 'cli.version' -Args @('--version') -Round $r
    }

    # 2. GUI cold start (no document)
    for ($r = 1; $r -le $GuiRounds; $r++) {
        Measure-Gui -Version $v -Exe $exe -Tag $tag -Metric 'cold.launch' -Args @() -Round $r
        Start-Sleep -Milliseconds 300
    }

    # 3. GUI cold start with the fixture notebook passed on the command line
    for ($r = 1; $r -le $GuiRounds; $r++) {
        Measure-Gui -Version $v -Exe $exe -Tag $tag -Metric 'open.notebook' -Args @($Fixture) -Round $r
        Start-Sleep -Milliseconds 300
    }

    # 4. export-pdf on the same fixture
    for ($r = 1; $r -le 3; $r++) {
        $pdf = Join-Path $workRoot ("{0}-export-r{1}.pdf" -f $tag, $r)
        Measure-Cli -Version $v -Exe $exe -Tag $tag -Phase 'export' -Metric 'export-pdf' `
            -Args @('export-pdf', $Fixture, '-o', $pdf) -Round $r -OutFile $pdf
    }

    # 5. export-snbx on the same fixture
    for ($r = 1; $r -le 3; $r++) {
        $snbx = Join-Path $workRoot ("{0}-export-r{1}.snbx" -f $tag, $r)
        Measure-Cli -Version $v -Exe $exe -Tag $tag -Phase 'export' -Metric 'export-snbx' `
            -Args @('export-snbx', $Fixture, '-o', $snbx) -Round $r -OutFile $snbx
    }
}

# --- our own detailed in-app benchmark (only our build ships --benchmark) ----
Invoke-Benchmark -Tag 'gpu' -BenchArgs '--benchmark' -OutName 'ours-bench-gpu.json' -TimeoutMs 900000
Invoke-Benchmark -Tag 'cpu' -BenchArgs '--benchmark' -OutName 'ours-bench-cpu.json' -TimeoutMs 900000 -ExtraEnv @{ SPEEDYNOTE_GPU = '0' }
Invoke-Benchmark -Tag 'scale' -BenchArgs '--benchmark=open,scroll,zoom,memory --benchmark-profiles=scale500,scale1000,scale3000' -OutName 'ours-bench-scale.json' -TimeoutMs 900000

$result = [ordered]@{ info = $info; records = $records }
$result | ConvertTo-Json -Depth 8 | Set-Content -Encoding utf8 (Join-Path $OutDir 'timings.json')

# Human-readable summary of the flow measurements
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
$lines | Set-Content -Encoding utf8 (Join-Path $OutDir 'summary.md')
Write-Host "wrote $OutDir\timings.json"
