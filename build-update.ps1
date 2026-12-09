# Build firmware.bin for the setup-page update. Does not flash and does not erase NVS.
# Double-click build-update.bat. Requires Windows PowerShell 5.1.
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
Write-Host 'Kid Phone: build an update that keeps settings'
Write-Host 'This builds the firmware and puts the update file in the out folder.'
Write-Host 'It does not connect to the phone, and it does not erase NVS.'
Write-Host 'Saved Wi-Fi, Twilio, buttons, and uploaded sounds stay on the phone.'
Write-Host 'You choose the file from the phone setup page, Update firmware.'
Write-Blank

Assert-RepoRoot -Root $Root
$Python = Find-Python -Root $Root
Assert-Pip -Python $Python -Root $Root

$outDir = Join-Path $Root 'out'
[void][System.IO.Directory]::CreateDirectory($outDir)
$pipLog = Join-Path $outDir 'build-update-pip.log'
Ensure-PipPackage -Python $Python -Module 'platformio' -Package 'platformio' `
    -ProbeArgs @('-u', '-m', 'platformio', '--version') -Root $Root -LogPath $pipLog

$secrets = Join-RepoPath -Root $Root -Parts @('src', 'secrets.h')
if (Test-Path -LiteralPath $secrets) {
    Write-Host 'Note: src\secrets.h is present, so its Wi-Fi and Twilio details are compiled into this update.'
    Write-Blank
}

$buildLog = Join-Path $outDir 'build-update-build.log'
Invoke-FirmwareBuild -Python $Python -Root $Root -LogPath $buildLog

$appBin = Join-RepoPath -Root $Root -Parts @('.pio', 'build', 'esp32s3', 'firmware.bin')
Assert-BuildFile -Path $appBin -Label '.pio\build\esp32s3\firmware.bin'

$version = Get-FirmwareVersion -Root $Root
if ($version -notmatch '^[A-Za-z0-9._+-]+$') {
    Fail "The firmware version '$version' cannot be used in a file name."
}
$destName = 'kid-phone-update-' + $version + '.bin'
$dest = Join-Path $outDir $destName
Copy-Item -LiteralPath $appBin -Destination $dest -Force
$item = Get-Item -LiteralPath $dest

Write-Blank
Write-Host 'The update file is ready:'
Write-Host ("  out\{0}" -f $destName)
Write-Host ("  {0} bytes, version {1}" -f $item.Length, $version)
Write-Host 'This file is the application only. Saved settings stay on the phone.'

# explorer /select wants one argument, including the comma. A path with spaces
# has to be quoted inside that argument. Calling explorer directly avoids
# Start-Process splitting the string on spaces (Windows PowerShell 5.1).
$selectArg = '/select,"' + $dest + '"'
try {
    & explorer.exe $selectArg
} catch {
    Write-Host 'Explorer did not open. The file is still here:'
    Write-Host "  $dest"
}

Write-Blank
Write-Host 'On the phone:'
Write-Host '  1. Open http://kidphone.local/ in a browser on the same Wi-Fi.'
Write-Host '     If that name does not open, use the phone IP address.'
Write-Host '  2. Choose Update firmware.'
Write-Host ("  3. Pick {0} from the folder that just opened." -f $destName)
Write-Host '  4. Wait for the phone to restart and come back.'
Write-Blank
Write-Host 'Use install-new-phone.bat only for a new board, or when you mean to clear settings.'
exit 0
