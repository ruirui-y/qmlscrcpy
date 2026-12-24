param(
    [string]$Sdk = $env:ANDROID_HOME,
    [string]$Platform = 'android-34',
    [string]$BuildTools = '34.0.0'
)
$ErrorActionPreference = 'Stop'
$classes = Join-Path $PSScriptRoot '../../build/direct/classes'
$platformJar = Join-Path $Sdk "platforms/$Platform/android.jar"
$d8 = Join-Path $Sdk "build-tools/$BuildTools/lib/d8.jar"
$output = Join-Path $PSScriptRoot 'qsc-direct.jar'
New-Item -ItemType Directory -Force -Path $classes | Out-Null
$sources = Get-ChildItem -File -Path "$PSScriptRoot/*.java"
& javac -encoding UTF-8 --release 8 -g:none -cp $platformJar -d $classes $sources.FullName
if ($LASTEXITCODE) { throw 'javac failed' }
$files = Get-ChildItem -File -Path "$classes/qsc/direct/*.class"
& java -cp $d8 com.android.tools.r8.D8 --release --min-api 26 --lib $platformJar --output $output $files.FullName
if ($LASTEXITCODE) { throw 'D8 failed' }
