# Installs VIBE CODE for Windows x86-64: the app (vibe-ui.exe and WebView2Loader.dll) and a Start menu shortcut.
# It takes the app from the newest release's index.json ("app_windows") and checks its SHA-256 first.
#
#   powershell -ExecutionPolicy Bypass -Command "irm https://github.com/nhanfu/vibecode/releases/latest/download/install.ps1 | iex"
#   powershell -ExecutionPolicy Bypass -File install.ps1 -Beta      the newest beta instead of the prod release
#
# Parameters:
#   -Beta             the newest beta (a prerelease tagged v<X.Y.Z>-beta.<N>) instead of the prod release
#   -Prefix PATH      where the app goes (default %LOCALAPPDATA%\Programs\VIBE CODE)
#
# Environment:
#   VIBE_INDEX_URL    the index.json the app is taken from (default: the prod or beta release's)
#
# Needs Windows PowerShell 5.1 or PowerShell 7. The app needs the Microsoft Edge WebView2 Runtime for web panels
# (Windows 11 has it; on Windows 10 it may need installing). The shell has no plugins for Windows yet.
param(
    [switch]$Beta,
    [string]$Prefix = (Join-Path $env:LOCALAPPDATA 'Programs\VIBE CODE')
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 } catch { }

$repo = 'nhanfu/vibecode'

function Log([string]$message) { Write-Host "==> $message" }

$tmp = Join-Path ([IO.Path]::GetTempPath()) ('vibe-install-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null
try {
    # ------------------------------------------------------------ which release
    if ($env:VIBE_INDEX_URL) {
        $indexUrl = $env:VIBE_INDEX_URL
    } elseif ($Beta) {
        # the newest prerelease whose tag is a beta; the API lists the newest first
        $releases = Invoke-RestMethod -Uri "https://api.github.com/repos/$repo/releases?per_page=30"
        $beta = $releases | Where-Object { $_.prerelease -and $_.tag_name -match '-beta\.' } | Select-Object -First 1
        if (-not $beta) { throw 'no beta release yet' }
        Log "beta $($beta.tag_name)"
        $indexUrl = "https://github.com/$repo/releases/download/$($beta.tag_name)/index.json"
    } else {
        $indexUrl = "https://github.com/$repo/releases/latest/download/index.json"
    }

    # ------------------------------------------------------------ the app
    $index = (Invoke-WebRequest -Uri $indexUrl -UseBasicParsing).Content | ConvertFrom-Json
    $app = $index.app_windows
    if (-not $app -or -not $app.url) { throw 'that release has no Windows app: pick another release (-Beta, or wait for the next one)' }
    Log "app $($app.version)"
    $zip = Join-Path $tmp 'app.zip'
    Log "downloading $(Split-Path $app.url -Leaf)"
    Invoke-WebRequest -Uri $app.url -OutFile $zip -UseBasicParsing
    $actual = (Get-FileHash -Path $zip -Algorithm SHA256).Hash
    if ($actual -ine $app.sha256) { throw "sha256 mismatch for the app archive (expected $($app.sha256), got $actual)" }

    # the running app keeps its exe locked: it must be closed before the folder is replaced
    if ($env:OS -eq 'Windows_NT' -and (Get-Process -Name 'vibe-ui' -ErrorAction SilentlyContinue)) {
        throw 'VIBE CODE is running: close it, then run the installer again'
    }
    if (Test-Path $Prefix) { Remove-Item -Path $Prefix -Recurse -Force }
    New-Item -ItemType Directory -Path $Prefix | Out-Null
    Expand-Archive -Path $zip -DestinationPath $Prefix -Force
    $exe = Join-Path $Prefix 'vibe-ui.exe'
    if (-not (Test-Path $exe)) { throw 'no vibe-ui.exe in the archive' }
    Log "installed the app: $exe"

    # ------------------------------------------------------------ the Start menu shortcut
    if ($env:OS -eq 'Windows_NT') {
        $programs = [Environment]::GetFolderPath('Programs')
        $shell = New-Object -ComObject WScript.Shell
        $shortcut = $shell.CreateShortcut((Join-Path $programs 'VIBE CODE.lnk'))
        $shortcut.TargetPath = $exe
        $shortcut.WorkingDirectory = $Prefix
        $shortcut.Description = 'VIBE CODE'
        $shortcut.Save()
        Log 'added the Start menu shortcut: VIBE CODE'
    }

    Log 'done. The shell has no plugins for Windows yet: its panel list is empty until Windows plugins are published.'
    Write-Host "Start VIBE CODE from the Start menu, or run: `"$exe`""
}
finally {
    Remove-Item -Path $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
