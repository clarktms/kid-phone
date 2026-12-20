# Build the browser installer image, then open it or flash a COM port.
# Double-click install-new-phone.bat. Requires Windows PowerShell 5.1.
#Requires -Version 5.1

$ErrorActionPreference = 'Continue'

# A terminating error used to kill the window with no text (the .bat then
# only says "Press any key"). Say what happened before exiting.
trap {
    Write-Host ''
    Write-Host 'The script stopped because of an unexpected error.'
    $errText = $null
    if ($_.Exception) { $errText = $_.Exception.Message }
    if (-not $errText) { $errText = $_.ToString() }
    Write-Host $errText
    if ($_.ScriptStackTrace) { Write-Host $_.ScriptStackTrace }
    exit 1
}

$Root = $PSScriptRoot
Set-Location -LiteralPath $Root

$common = Join-Path (Join-Path $Root 'scripts') 'win_common.ps1'
if (-not (Test-Path -LiteralPath $common)) {
    Write-Host 'Missing scripts\win_common.ps1 next to this file.'
    exit 1
}
. $common

Write-Blank
Write-Host 'Kid Phone: set up a new board'
Write-Host 'This builds the firmware and opens the browser installer.'
Write-Host 'A browser install clears saved settings. That is what a new board needs.'
Write-Host 'To update a phone and keep its settings, close this and double-click build-update.bat.'
Write-Blank

Assert-RepoRoot -Root $Root
$Python = Find-Python -Root $Root
Assert-Pip -Python $Python -Root $Root

$outDir = Join-Path $Root 'out'
[void][System.IO.Directory]::CreateDirectory($outDir)
$pipLog = Join-Path $outDir 'install-new-phone-pip.log'

Ensure-PipPackage -Python $Python -Module 'platformio' -Package 'platformio' `
    -ProbeArgs @('-u', '-m', 'platformio', '--version') -Root $Root -LogPath $pipLog
Ensure-PipPackage -Python $Python -Module 'esptool' -Package 'esptool' `
    -ProbeArgs @('-u', '-m', 'esptool', 'version') -Root $Root -LogPath $pipLog

$secrets = Join-RepoPath -Root $Root -Parts @('src', 'secrets.h')
if (Test-Path -LiteralPath $secrets) {
    Write-Blank
    Write-Host 'src\secrets.h is in this folder.'
    Write-Host 'A build copies the Wi-Fi and Twilio details in that file into the firmware.'
    Write-Host 'The browser image would contain those passwords.'
    Write-Blank
    $answer = Read-Host 'Type YES to build anyway, or press Enter to stop'
    if ($answer -cne 'YES') {
        Write-Blank
        Write-Host 'Stopped. Move src\secrets.h aside and double-click this file again.'
        exit 1
    }
}

$buildLog = Join-Path $outDir 'install-new-phone-build.log'
Invoke-FirmwareBuild -Python $Python -Root $Root -LogPath $buildLog

$buildDir = Join-RepoPath -Root $Root -Parts @('.pio', 'build', 'esp32s3')
$bootBin = Join-Path $buildDir 'bootloader.bin'
$partBin = Join-Path $buildDir 'partitions.bin'
$otaBin = Join-Path $buildDir 'ota_data_initial.bin'
$appBin = Join-Path $buildDir 'firmware.bin'
Assert-BuildFile -Path $bootBin -Label '.pio\build\esp32s3\bootloader.bin'
Assert-BuildFile -Path $partBin -Label '.pio\build\esp32s3\partitions.bin'
Assert-BuildFile -Path $otaBin -Label '.pio\build\esp32s3\ota_data_initial.bin'
Assert-BuildFile -Path $appBin -Label '.pio\build\esp32s3\firmware.bin'

$sdk = Join-Path $Root 'sdkconfig.esp32s3'
$flashMode = Get-SdkConfigValue -Path $sdk -Key 'CONFIG_ESPTOOLPY_FLASHMODE' -Default 'dio'
$flashFreq = Get-SdkConfigValue -Path $sdk -Key 'CONFIG_ESPTOOLPY_FLASHFREQ' -Default '80m'
$flashSize = Get-SdkConfigValue -Path $sdk -Key 'CONFIG_ESPTOOLPY_FLASHSIZE' -Default '16MB'
$bootOff = Get-SdkConfigValue -Path $sdk -Key 'CONFIG_BOOTLOADER_OFFSET_IN_FLASH' -Default '0x0'
$ptOff = Get-SdkConfigValue -Path $sdk -Key 'CONFIG_PARTITION_TABLE_OFFSET' -Default '0x8000'

$csv = Join-Path $Root 'partitions.csv'
$appOff = Get-PartitionOffset -CsvPath $csv -Want 'app'
$otaOff = Get-PartitionOffset -CsvPath $csv -Want 'ota'
if (-not $appOff) {
    Fail 'partitions.csv has no app partition with an offset, so the browser image cannot be merged.'
}
if (-not $otaOff) {
    Fail 'partitions.csv has no otadata partition, so the browser image cannot be merged.'
}

$webFirm = Join-RepoPath -Root $Root -Parts @('web', 'firmware')
[void][System.IO.Directory]::CreateDirectory($webFirm)
$merged = Join-Path $webFirm 'kid_phone.bin'
$style = Get-EsptoolMergeStyle -Python $Python -Root $Root

Write-Blank
Write-Host 'Merging the browser image.'
Write-Host "Flash $flashMode, $flashFreq, $flashSize."
Write-Host "Bootloader $bootOff, partition table $ptOff, otadata $otaOff, app $appOff."
Write-Host ("Running: {0} -m esptool {1}" -f $Python.Name, $style.Merge)
Write-Blank

$mergeArgs = @(
    '-u', '-m', 'esptool',
    '--chip', 'esp32s3',
    $style.Merge,
    '-o', $merged,
    $style.Mode, $flashMode,
    $style.Freq, $flashFreq,
    $style.Size, $flashSize,
    $bootOff, $bootBin,
    $ptOff, $partBin,
    $otaOff, $otaBin,
    $appOff, $appBin
)
$mergeLog = Join-Path $outDir 'install-new-phone-merge.log'
$merge = Invoke-Native -FileName $Python.Exe -ArgumentList $mergeArgs -WorkingDirectory $Root -LogPath $mergeLog
if ($merge.ExitCode -ne 0) {
    Write-Blank
    Write-Host 'esptool could not merge the browser image.'
    Show-LogTail -LogPath $mergeLog
    exit 1
}
if (-not (Test-Path -LiteralPath $merged)) {
    Fail "esptool finished, but web\firmware\kid_phone.bin was not written."
}

$version = Get-FirmwareVersion -Root $Root
$manifest = Join-RepoPath -Root $Root -Parts @('web', 'manifest.json')
Update-ManifestVersion -Path $manifest -Version $version
$mergedItem = Get-Item -LiteralPath $merged
Write-Host ("Browser image: web\firmware\kid_phone.bin ({0} bytes, version {1})" -f $mergedItem.Length, $version)

Write-Blank
Write-Host 'How should this go onto the board?'
Write-Host '  1  Browser, Chrome or Edge. Usual choice for a new phone. Clears saved settings.'
Write-Host '  2  USB from this window. No browser. Leaves saved settings on the chip.'
Write-Host '  3  Stop here. The image is already built.'
Write-Blank

$choice = ''
while ($true) {
    $choice = Read-Host 'Type 1, 2, or 3 and press Enter (Enter alone means 1)'
    if ([string]::IsNullOrWhiteSpace($choice)) { $choice = '1' }
    $choice = $choice.Trim()
    if ($choice -eq '1' -or $choice -eq '2' -or $choice -eq '3') { break }
    Write-Host 'Please type 1, 2, or 3.'
}

if ($choice -eq '3') {
    Write-Blank
    Write-Host 'The image is ready at web\firmware\kid_phone.bin.'
    Write-Host 'Double-click this file again when you want the browser page or a USB flash.'
    exit 0
}

if ($choice -eq '2') {
    Write-Blank
    Write-Host 'Serial ports on this computer:'
    Write-Blank
    $listLog = Join-Path $outDir 'install-new-phone-ports.log'
    $listed = Invoke-Native -FileName $Python.Exe -ArgumentList @('-u', '-m', 'platformio', 'device', 'list') -WorkingDirectory $Root -LogPath $listLog
    if ($listed.ExitCode -ne 0) {
        Write-Blank
        Write-Host 'The port list failed. You can still type a port such as COM5.'
        Show-LogTail -LogPath $listLog
    }
    Write-Blank
    Write-Host 'Plug in the board COM port and close any serial monitor first.'
    $port = ''
    while ($true) {
        $port = Read-Host 'Type the port (for example COM5) and press Enter'
        if ($null -eq $port) { $port = '' }
        $port = $port.Trim().ToUpperInvariant()
        if ($port -match '^COM[0-9]+$') { break }
        Write-Host 'A port looks like COM3 or COM5.'
    }
    Write-Blank
    Write-Host "Flashing $port. Saved settings stay on the chip. This does not erase NVS."
    Write-Host ("Running: {0} -m platformio run -t upload --upload-port {1}" -f $Python.Name, $port)
    Write-Host 'If it cannot connect, hold BOOT, tap RST, release BOOT, and run this again.'
    Write-Blank
    $uploadLog = Join-Path $outDir 'install-new-phone-upload.log'
    $upload = Invoke-Native -FileName $Python.Exe -ArgumentList @(
        '-u', '-m', 'platformio', 'run', '-t', 'upload', '--upload-port', $port
    ) -WorkingDirectory $Root -LogPath $uploadLog
    if ($upload.ExitCode -ne 0) {
        Write-Blank
        Write-Host "The USB flash to $port failed."
        Show-LogTail -LogPath $uploadLog
        exit 1
    }
    Write-Blank
    Write-Host "The firmware is on $port. Saved settings were left on the chip."
    Write-Host 'A USB flash does not ask for Wi-Fi. A new board with no saved network'
    Write-Host 'still needs the browser installer (run this again and choose 1).'
    Write-Host 'A phone that already has Wi-Fi can open http://kidphone.local/ .'
    exit 0
}

# Choice 1: local browser installer.
$web = Join-Path $Root 'web'
$busy = $false
$listener = $null
try {
    $listener = New-Object System.Net.Sockets.TcpListener ([System.Net.IPAddress]::Loopback, 8000)
    $listener.Start()
} catch {
    $busy = $true
} finally {
    if ($null -ne $listener) {
        try { $listener.Stop() } catch { }
    }
}
if ($busy) {
    Fail "Port 8000 is already in use, so the installer page cannot start.`nClose the other window that is serving it, or open http://localhost:8000 if that page is already this installer."
}

foreach ($unsafe in @($Python.Exe, $web)) {
    if ($unsafe.Contains('"')) {
        Fail "A path contains a quote, so the server window cannot be started.`n$unsafe"
    }
}

# cmd.exe expands % even inside quotes. A path with % would be corrupted.
$webCmd = $web.Replace('%', '%%')
$pythonCmd = $Python.Exe.Replace('%', '%%')
$serve = Join-Path $outDir 'serve-installer.cmd'
$serveLines = @(
    '@echo off',
    'title Kid Phone installer page',
    'echo Leave this window open. Closing it stops http://localhost:8000',
    'echo.',
    ('cd /d "' + $webCmd + '"'),
    ('"' + $pythonCmd + '" -u -m http.server 8000'),
    'echo.',
    'echo The installer page has stopped. You can close this window.',
    'pause'
)
$ansi = [System.Text.Encoding]::Default
[System.IO.File]::WriteAllLines($serve, $serveLines, $ansi)

Write-Blank
Write-Host 'Starting the installer page in a second window.'
Write-Host 'Leave that window open. Closing it stops the page.'
try {
    Start-Process -FilePath $serve | Out-Null
} catch {
    Fail "The installer page could not be started.`n$($_.Exception.Message)"
}
Start-Sleep -Seconds 1
try {
    Start-Process 'http://localhost:8000' | Out-Null
} catch {
    Write-Host 'The browser did not open on its own. Open this address yourself:'
    Write-Host '  http://localhost:8000'
}

Write-Blank
Write-Host 'Next steps:'
Write-Host '  1. Use Chrome or Edge. A phone, Safari, and Firefox cannot flash the board.'
Write-Host '     If another browser opened, copy http://localhost:8000 into Chrome or Edge.'
Write-Host '  2. Plug the board COM port into this computer.'
Write-Host '  3. Close any serial monitor that is using that port.'
Write-Host '  4. On the page, press Install Kid Phone.'
Write-Host '  5. Choose the port (it may say USB Serial or CH343), then Connect and Install.'
Write-Host '  6. When asked, type the Wi-Fi name and password.'
Write-Blank
Write-Host 'The browser image clears saved settings. That is right for a new board.'
Write-Host 'You can close THIS window after the page is open. Leave the server window open'
Write-Host 'until the phone has joined Wi-Fi.'
exit 0
