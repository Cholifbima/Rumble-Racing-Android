# Build Android targets. usage: build.ps1 [target] (default: whole game library)
param($target = 'ps2EntryRunner', $jobs = 14)
$env:MSYS_NO_PATHCONV = "1"  # Git sh must not rewrite the /storage path
$r = Split-Path $PSScriptRoot -Parent
& 'D:\AndroidSDK\SDK\ndk\28.2.13676358\prebuilt\windows-x86_64\bin\make.exe' -C "$r\toolchain\b-android" "-j$jobs" -k $target
"EXIT $LASTEXITCODE"
