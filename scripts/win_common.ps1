# Shared helpers for the Windows double-click scripts at the repo root.
# Windows PowerShell 5.1. Do not use PowerShell 7 syntax (&&, ||, ??, ?:, ternary).
# Join-Path is called with two arguments only. Native programs are started with
# .NET so a path with spaces survives, and so stderr does not abort the script.

$ErrorActionPreference = 'Continue'

function Write-Blank {
    Write-Host ''
}

function Fail {
    param([string]$Message)
    Write-Blank
    Write-Host 'Something went wrong.'
    Write-Host $Message
    Write-Blank
    exit 1
}

function Format-WinArg {
    param([string]$Arg)
    if ($null -eq $Arg -or $Arg.Length -eq 0) {
        return '""'
    }
    if ($Arg -notmatch '[\s"]') {
        return $Arg
    }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    $slashes = 0
    foreach ($ch in $Arg.ToCharArray()) {
        if ($ch -eq '\') {
            $slashes++
            continue
        }
        if ($ch -eq '"') {
            $n = ($slashes * 2) + 1
            for ($i = 0; $i -lt $n; $i++) { [void]$sb.Append('\') }
            [void]$sb.Append('"')
            $slashes = 0
            continue
        }
        for ($i = 0; $i -lt $slashes; $i++) { [void]$sb.Append('\') }
        $slashes = 0
        [void]$sb.Append($ch)
    }
    $n = $slashes * 2
    for ($i = 0; $i -lt $n; $i++) { [void]$sb.Append('\') }
    [void]$sb.Append('"')
    return $sb.ToString()
}

function Join-RepoPath {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][string[]]$Parts
    )
    $acc = $Root
    foreach ($part in $Parts) {
        $acc = Join-Path $acc $part
    }
    return $acc
}

function Show-LogTail {
    param(
        [string]$LogPath,
        [int]$Count = 40
    )
    Write-Host 'The last lines:'
    Write-Host '----------------------------------------'
    if ($LogPath -and (Test-Path -LiteralPath $LogPath)) {
        $lines = @(Get-Content -LiteralPath $LogPath -Tail $Count -ErrorAction SilentlyContinue)
        if ($lines.Count -eq 0) {
            Write-Host '(the log is empty)'
        } else {
            foreach ($line in $lines) { Write-Host $line }
        }
    } else {
        Write-Host '(no log file was written)'
    }
    Write-Host '----------------------------------------'
    if ($LogPath) {
        Write-Host 'The full log is here:'
        Write-Host $LogPath
    }
}

function Add-CapturedLine {
    param(
        [System.Collections.Generic.List[string]]$Sink,
        [string]$Line,
        $Writer,
        [bool]$Echo
    )
    if ($Echo) {
        try { [Console]::Out.WriteLine($Line) } catch { }
    }
    [void]$Sink.Add($Line)
    if ($null -ne $Writer) {
        $Writer.WriteLine($Line)
    }
}

# One completed ReadLineAsync: a string to keep, $null at end of stream.
# Returns $true when the caller should start another read.
function Receive-PipeTask {
    param(
        $Task,
        [System.Collections.Generic.List[string]]$Sink,
        $Writer,
        [bool]$Echo,
        [ref]$Open
    )
    if ($Task.IsFaulted) {
        $base = $Task.Exception.GetBaseException()
        $msg = $base.Message
        if (-not $msg) { $msg = $base.ToString() }
        throw $msg
    }
    $line = $Task.Result
    if ($null -eq $line) {
        $Open.Value = $false
        return $false
    }
    Add-CapturedLine -Sink $Sink -Line $line -Writer $Writer -Echo $Echo
    return $true
}

function Invoke-Native {
    param(
        [Parameter(Mandatory = $true)][string]$FileName,
        [string[]]$ArgumentList = @(),
        [Parameter(Mandatory = $true)][string]$WorkingDirectory,
        [string]$LogPath,
        [switch]$Quiet
    )

    # Do not attach a scriptblock to OutputDataReceived / ErrorDataReceived.
    # BeginOutputReadLine delivers those on a threadpool thread. Windows
    # PowerShell 5.1 then throws "There is no Runspace available to run
    # scripts in this thread" and powershell.exe exits, so the .bat only
    # shows "Press any key". Read both pipes from this thread instead.
    # The sync context is cleared first: a ReadLineAsync continuation posted
    # back onto the pipeline thread deadlocks a 5.1 host that is blocked in
    # this function. Both reads stay outstanding so a full stderr pipe cannot
    # stall stdout.

    $pieces = @()
    foreach ($arg in $ArgumentList) {
        $pieces += (Format-WinArg $arg)
    }
    $argString = [string]::Join(' ', $pieces)

    $writer = $null
    $proc = $null
    $lines = New-Object System.Collections.Generic.List[string]
    $prevContext = $null
    $contextCleared = $false

    try {
        if ($LogPath) {
            $logDir = Split-Path -Parent $LogPath
            if ($logDir) {
                [void][System.IO.Directory]::CreateDirectory($logDir)
            }
            $utf8 = New-Object System.Text.UTF8Encoding $false
            $writer = New-Object System.IO.StreamWriter ($LogPath, $false, $utf8)
            $writer.AutoFlush = $true
        }

        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $FileName
        $psi.Arguments = $argString
        $psi.WorkingDirectory = $WorkingDirectory
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $psi.CreateNoWindow = $true
        # PlatformIO is Python. A pipe would otherwise hide output until the buffer fills.
        $psi.EnvironmentVariables['PYTHONUNBUFFERED'] = '1'

        $proc = New-Object System.Diagnostics.Process
        $proc.StartInfo = $psi

        try {
            [void]$proc.Start()
        } catch {
            $msg = $_.Exception.Message
            if (-not $msg) { $msg = $_.ToString() }
            return (New-Object psobject -Property @{
                ExitCode = 1
                Lines    = @($msg)
            })
        }

        $prevContext = [System.Threading.SynchronizationContext]::Current
        [System.Threading.SynchronizationContext]::SetSynchronizationContext($null)
        $contextCleared = $true

        $stdoutOpen = $true
        $stderrOpen = $true
        $echo = -not $Quiet
        $outTask = $proc.StandardOutput.ReadLineAsync()
        $errTask = $proc.StandardError.ReadLineAsync()

        while ($stdoutOpen -or $stderrOpen) {
            $advanced = $false
            if ($stdoutOpen -and $outTask.IsCompleted) {
                $advanced = $true
                $again = Receive-PipeTask -Task $outTask -Sink $lines -Writer $writer -Echo $echo -Open ([ref]$stdoutOpen)
                if ($again) {
                    $outTask = $proc.StandardOutput.ReadLineAsync()
                }
            }
            if ($stderrOpen -and $errTask.IsCompleted) {
                $advanced = $true
                $again = Receive-PipeTask -Task $errTask -Sink $lines -Writer $writer -Echo $echo -Open ([ref]$stderrOpen)
                if ($again) {
                    $errTask = $proc.StandardError.ReadLineAsync()
                }
            }
            if (-not $advanced) {
                Start-Sleep -Milliseconds 20
            }
        }

        # ExitCode is final only after WaitForExit, once both pipes are drained.
        [void]$proc.WaitForExit()
        $code = $proc.ExitCode
        return (New-Object psobject -Property @{
            ExitCode = $code
            Lines    = $lines.ToArray()
        })
    } catch {
        $msg = $_.Exception.Message
        if (-not $msg) { $msg = $_.ToString() }
        try {
            Add-CapturedLine -Sink $lines -Line $msg -Writer $writer -Echo $true
        } catch { }
        $copied = @()
        if ($null -ne $lines -and $lines.Count -gt 0) {
            $copied = $lines.ToArray()
        } else {
            $copied = @($msg)
        }
        return (New-Object psobject -Property @{
            ExitCode = 1
            Lines    = $copied
        })
    } finally {
        if ($contextCleared) {
            [System.Threading.SynchronizationContext]::SetSynchronizationContext($prevContext)
        }
        if ($null -ne $writer) {
            try {
                $writer.Flush()
                $writer.Dispose()
            } catch { }
        }
        if ($null -ne $proc) {
            try { $proc.Dispose() } catch { }
        }
    }
}

function Find-Python {
    param([Parameter(Mandatory = $true)][string]$Root)

    Write-Host 'Looking for Python (py, then python)...'
    foreach ($name in @('py', 'python')) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if (-not $cmd) { continue }
        $exe = $cmd.Source
        if ($exe -like '*\WindowsApps\*') {
            Write-Host "$name is the Microsoft Store stub, not a real Python. Skipping it."
            continue
        }
        $probe = Invoke-Native -FileName $exe -ArgumentList @('-c', 'import sys') -WorkingDirectory $Root -Quiet
        if ($probe.ExitCode -eq 0) {
            Write-Host "Using $name ($exe)"
            return (New-Object psobject -Property @{
                Exe  = $exe
                Name = $name
            })
        }
        Write-Host "$name was found but did not run. Trying the next one."
        foreach ($line in @($probe.Lines | Select-Object -Last 5)) {
            if ($line) { Write-Host $line }
        }
    }

    Write-Blank
    Write-Host 'Python was not found.'
    Write-Blank
    Write-Host 'Install Python from:'
    Write-Host '  https://www.python.org/downloads/windows/'
    Write-Blank
    Write-Host 'On the first installer page, tick "Add python.exe to PATH".'
    Write-Host 'Then close this window and double-click the .bat file again.'
    Write-Blank
    exit 1
}

function Assert-RepoRoot {
    param([Parameter(Mandatory = $true)][string]$Root)
    $needed = @(
        'platformio.ini',
        'partitions.csv',
        'src\app_config.h',
        'web\manifest.json'
    )
    foreach ($rel in $needed) {
        $parts = $rel.Split('\')
        $path = Join-RepoPath -Root $Root -Parts $parts
        if (-not (Test-Path -LiteralPath $path)) {
            Fail "This folder does not look like the kid-phone project. Missing $rel.`nDouble-click the .bat file that sits next to platformio.ini."
        }
    }
}

function Assert-Pip {
    param(
        [Parameter(Mandatory = $true)]$Python,
        [Parameter(Mandatory = $true)][string]$Root
    )
    $result = Invoke-Native -FileName $Python.Exe -ArgumentList @('-m', 'pip', '--version') -WorkingDirectory $Root -Quiet
    if ($result.ExitCode -ne 0) {
        Fail "Python is installed, but pip is not.`nReinstall Python from https://www.python.org/downloads/windows/ and tick `"pip`" and `"py launcher`"."
    }
}

function Ensure-PipPackage {
    param(
        [Parameter(Mandatory = $true)]$Python,
        [Parameter(Mandatory = $true)][string]$Module,
        [Parameter(Mandatory = $true)][string]$Package,
        [Parameter(Mandatory = $true)][string[]]$ProbeArgs,
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][string]$LogPath
    )
    Write-Host "Checking $Package..."
    $probe = Invoke-Native -FileName $Python.Exe -ArgumentList $ProbeArgs -WorkingDirectory $Root -Quiet
    if ($probe.ExitCode -eq 0) {
        Write-Host "$Package is already installed."
        return
    }
    Write-Blank
    Write-Host "Installing $Package. The first time can take several minutes."
    Write-Host ("Running: {0} -m pip install {1}" -f $Python.Name, $Package)
    Write-Blank
    $inst = Invoke-Native -FileName $Python.Exe -ArgumentList @('-u', '-m', 'pip', 'install', $Package) -WorkingDirectory $Root -LogPath $LogPath
    if ($inst.ExitCode -ne 0) {
        Write-Blank
        Write-Host "pip could not install $Package."
        Write-Host ("The command was: {0} -m pip install {1}" -f $Python.Name, $Package)
        Show-LogTail -LogPath $LogPath
        exit 1
    }
    $again = Invoke-Native -FileName $Python.Exe -ArgumentList $ProbeArgs -WorkingDirectory $Root -Quiet
    if ($again.ExitCode -ne 0) {
        Fail "$Package installed, but $($Python.Name) -m $Module still does not run. See $LogPath"
    }
    Write-Host "$Package is ready."
}

function Remove-Sdkconfig {
    param([Parameter(Mandatory = $true)][string]$Root)
    $sdk = Join-Path $Root 'sdkconfig.esp32s3'
    if (Test-Path -LiteralPath $sdk) {
        Write-Host 'Removing sdkconfig.esp32s3 so this build uses the current settings.'
        try {
            Remove-Item -LiteralPath $sdk -Force -ErrorAction Stop
        } catch {
            Fail "Could not delete sdkconfig.esp32s3. Close any program that has it open, then try again.`n$($_.Exception.Message)"
        }
    } else {
        Write-Host 'sdkconfig.esp32s3 is not there. PlatformIO will write a fresh one.'
    }
}

function Invoke-FirmwareBuild {
    param(
        [Parameter(Mandatory = $true)]$Python,
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][string]$LogPath
    )
    Remove-Sdkconfig -Root $Root
    Write-Blank
    Write-Host 'Building the firmware. The first build can take a long time.'
    Write-Host 'Later builds are quicker. The lines below are the build itself.'
    Write-Host ("Running: {0} -m platformio run" -f $Python.Name)
    Write-Blank
    $result = Invoke-Native -FileName $Python.Exe -ArgumentList @('-u', '-m', 'platformio', 'run') -WorkingDirectory $Root -LogPath $LogPath
    if ($result.ExitCode -ne 0) {
        Write-Blank
        Write-Host 'The build failed.'
        Show-LogTail -LogPath $LogPath
        exit 1
    }
    Write-Blank
    Write-Host 'Build finished.'
}

function Get-FirmwareVersion {
    param([Parameter(Mandatory = $true)][string]$Root)
    $path = Join-RepoPath -Root $Root -Parts @('src', 'app_config.h')
    $text = [System.IO.File]::ReadAllText($path)
    $match = [regex]::Match($text, '#define\s+APP_VERSION\s+"([^"]+)"')
    if (-not $match.Success) {
        Fail 'APP_VERSION was not found in src\app_config.h, so the script cannot name the file.'
    }
    return $match.Groups[1].Value
}

function Get-SdkConfigValue {
    param(
        [string]$Path,
        [string]$Key,
        [string]$Default
    )
    if (-not (Test-Path -LiteralPath $Path)) { return $Default }
    $prefix = $Key + '='
    foreach ($line in [System.IO.File]::ReadAllLines($Path)) {
        if ($line.StartsWith($prefix)) {
            $val = $line.Substring($prefix.Length).Trim()
            if ($val.StartsWith('"') -and $val.EndsWith('"') -and $val.Length -ge 2) {
                $val = $val.Substring(1, $val.Length - 2)
            }
            if ($val.Length -gt 0) { return $val }
        }
    }
    return $Default
}

function Get-PartitionOffset {
    param(
        [Parameter(Mandatory = $true)][string]$CsvPath,
        [Parameter(Mandatory = $true)][string]$Want
    )
    foreach ($line in [System.IO.File]::ReadAllLines($CsvPath)) {
        $hash = $line.IndexOf('#')
        if ($hash -ge 0) { $line = $line.Substring(0, $hash) }
        $line = $line.Trim()
        if ($line.Length -eq 0) { continue }
        $cols = $line.Split(',')
        if ($cols.Length -lt 5) { continue }
        $type = $cols[1].Trim()
        $sub = $cols[2].Trim()
        $off = $cols[3].Trim()
        if ($off.Length -eq 0) { continue }
        if ($Want -eq 'app' -and $type -eq 'app') { return $off }
        if ($Want -eq 'ota' -and $type -eq 'data' -and $sub -eq 'ota') { return $off }
    }
    return $null
}

function Assert-BuildFile {
    param(
        [string]$Path,
        [string]$Label
    )
    if (-not (Test-Path -LiteralPath $Path)) {
        Fail "The build finished, but a file it should have produced is missing.`n  $Label`n  $Path"
    }
}

function Update-ManifestVersion {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Version
    )
    if ($Version -notmatch '^[A-Za-z0-9._+-]+$') {
        Fail "The firmware version '$Version' cannot be written into web\manifest.json."
    }
    $text = [System.IO.File]::ReadAllText($Path)
    $re = [regex]'"version"\s*:\s*"[^"]*"'
    if (-not $re.IsMatch($text)) {
        Fail 'web\manifest.json has no "version" field to update.'
    }
    $replacement = '"version": "' + $Version + '"'
    $updated = $re.Replace($text, $replacement, 1)
    if ($updated -eq $text) {
        Write-Host "web\manifest.json already says version $Version."
        return
    }
    $utf8 = New-Object System.Text.UTF8Encoding $false
    [System.IO.File]::WriteAllText($Path, $updated, $utf8)
    Write-Host "Updated web\manifest.json to version $Version."
}

function Get-EsptoolMergeStyle {
    param(
        [Parameter(Mandatory = $true)]$Python,
        [Parameter(Mandatory = $true)][string]$Root
    )
    $underscore = @{
        Merge = 'merge_bin'
        Mode  = '--flash_mode'
        Freq  = '--flash_freq'
        Size  = '--flash_size'
    }
    $result = Invoke-Native -FileName $Python.Exe -ArgumentList @('-u', '-m', 'esptool', 'version') -WorkingDirectory $Root -Quiet
    if ($result.ExitCode -ne 0) {
        Write-Host 'Could not read the esptool version. The merge will use merge_bin.'
        return $underscore
    }
    $text = [string]::Join("`n", @($result.Lines))
    $major = 4
    if ($text -match '(?i)esptool(?:\.py)?\s+v?(\d+)\.') {
        $major = [int]$Matches[1]
    }
    # esptool 5 renamed merge_bin to merge-bin. The old names still run, with a
    # deprecation warning that looks like a failure in this window. Use the
    # names this install expects. The files and offsets stay the same.
    if ($major -ge 5) {
        return @{
            Merge = 'merge-bin'
            Mode  = '--flash-mode'
            Freq  = '--flash-freq'
            Size  = '--flash-size'
        }
    }
    return $underscore
}
