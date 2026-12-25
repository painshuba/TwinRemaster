# Builds TwinRemaster.apk on Windows. Needs Android Studio, opened once so that it has installed its SDK.
# Right-click > Run with PowerShell, or: powershell -ExecutionPolicy Bypass -File build-apk.ps1
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
try {
    $sdk = @($env:ANDROID_HOME, "$env:LOCALAPPDATA\Android\Sdk") | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if (-not $sdk) { throw 'The Android SDK was not found. Install Android Studio and open it once, then run this again.' }
    $jdk = @("$env:ProgramFiles\Android\Android Studio\jbr", "$env:LOCALAPPDATA\Programs\Android Studio\jbr", $env:JAVA_HOME) | Where-Object { $_ -and (Test-Path "$_\bin\java.exe") } | Select-Object -First 1
    if (-not $jdk) { throw "Android Studio's Java was not found. Install Android Studio, then run this again." }
    $env:JAVA_HOME = $jdk; $env:ANDROID_HOME = $sdk
    # Gradle 8.14.3, from its makers, kept outside the project
    $gradleDir = "$env:LOCALAPPDATA\TwinRemaster-build"; $gradle = "$gradleDir\gradle-8.14.3\bin\gradle.bat"
    if (-not (Test-Path $gradle)) {
        New-Item -ItemType Directory -Force $gradleDir | Out-Null
        Write-Host 'Downloading Gradle 8.14.3 (about 130 MB)...'
        $ProgressPreference = 'SilentlyContinue'
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest 'https://services.gradle.org/distributions/gradle-8.14.3-bin.zip' -OutFile "$gradleDir\gradle.zip" -UseBasicParsing
        Expand-Archive "$gradleDir\gradle.zip" $gradleDir -Force
        Remove-Item "$gradleDir\gradle.zip"
    }
    Write-Host 'Building. The first build also downloads Android build tools and takes a while...'
    & $gradle --no-daemon -p "$here\android" assembleRelease
    if ($LASTEXITCODE -ne 0) { throw 'The build failed. The lines above say why: copy them all when asking for help.' }
    Copy-Item "$here\android\app\build\outputs\apk\release\app-release.apk" "$here\TwinRemaster.apk" -Force
    Write-Host "`nDone: $here\TwinRemaster.apk" -ForegroundColor Green
} catch { Write-Host "`n$_" -ForegroundColor Red }
Read-Host 'Press Enter to close'
