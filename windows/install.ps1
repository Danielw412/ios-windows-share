# Install or update the iOS Windows Share tray app for the current Windows user.
#
#   irm https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.ps1 | iex
#
# It installs to %LOCALAPPDATA%\Programs\iOS Windows Share, adds a Start menu
# entry, turns on Start with Windows, and starts the app. On first start the
# app opens its Settings window for the relay URL and Windows token.
#
# Remove it again:
#   & ([scriptblock]::Create((irm https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.ps1))) -Uninstall
param(
    [string]$Version = 'latest',
    [string]$Source,     # install a local ios-windows-share.exe instead of downloading
    [switch]$NoLaunch,
    [switch]$Uninstall
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$repo = 'Danielw412/ios-windows-share'
$name = 'iOS Windows Share'
$dir = Join-Path $env:LOCALAPPDATA "Programs\$name"
$exe = Join-Path $dir 'ios-windows-share.exe'
$lnk = Join-Path ([Environment]::GetFolderPath('Programs')) "$name.lnk"
$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'

function Stop-Tray {
    Get-Process ios-windows-share -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -eq $exe } |
        Stop-Process -Force
    Start-Sleep -Milliseconds 300
}

if ($Uninstall) {
    Stop-Tray
    Remove-ItemProperty -Path $run -Name $name -ErrorAction SilentlyContinue
    # -LiteralPath: the '*' key is the all-file-types class, not a wildcard.
    Remove-Item -LiteralPath 'HKCU:\Software\Classes\*\shell\iOSWindowsShare' -Recurse -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath 'HKCU:\Software\iOS Windows Share' -Recurse -ErrorAction SilentlyContinue
    & { $ErrorActionPreference = 'Continue'; cmdkey "/delete:$name/Relay" *> $null }
    Remove-Item $lnk, $dir -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $env:LOCALAPPDATA 'iOSWindowsShare') -Recurse -Force -ErrorAction SilentlyContinue
    Write-Host "Removed $name. Received files remain in your Downloads\$name folder."
    return
}

New-Item -ItemType Directory -Force -Path $dir | Out-Null
$download = "$exe.download"
if ($Source) {
    Copy-Item -LiteralPath $Source -Destination $download -Force
} else {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $base = if ($Version -eq 'latest') { "https://github.com/$repo/releases/latest/download" } else { "https://github.com/$repo/releases/download/$Version" }
    Write-Host "Downloading ios-windows-share.exe ($Version)..."
    Invoke-WebRequest "$base/ios-windows-share.exe" -OutFile $download -UseBasicParsing
    $sums = Join-Path $env:TEMP "ios-windows-share-SHA256SUMS"
    Invoke-WebRequest "$base/SHA256SUMS" -OutFile $sums -UseBasicParsing
    $line = Get-Content $sums | Where-Object { $_ -match ' [ *]?ios-windows-share\.exe$' } | Select-Object -First 1
    Remove-Item $sums
    $expected = if ($line) { ($line -split '\s+')[0].ToLower() } else { '' }
    $actual = (Get-FileHash $download -Algorithm SHA256).Hash.ToLower()
    if (-not $expected -or $expected -ne $actual) {
        Remove-Item $download
        throw 'The downloaded file does not match its published checksum.'
    }
}

Stop-Tray
Move-Item -Force $download $exe

$shell = New-Object -ComObject WScript.Shell
$shortcut = $shell.CreateShortcut($lnk)
$shortcut.TargetPath = $exe
$shortcut.Description = 'Clipboard and file sharing with your iPhone'
$shortcut.Save()
# Create the Run key only when missing: New-Item -Force on an existing key
# would delete the other programs' startup entries.
if (-not (Test-Path $run)) { New-Item -Path $run | Out-Null }
Set-ItemProperty -Path $run -Name $name -Value "`"$exe`""

Write-Host "Installed $name to $dir."
if (-not $NoLaunch) {
    Start-Process $exe
    Write-Host 'It is running in the notification area. If the Settings window opened, paste your relay URL and Windows token.'
}
