# Package the built library as an APK (no Gradle) and install it. Release by default; -debug allows run-as (needed by toolchain/hprun.sh).
param([switch]$debug, [switch]$noinstall) # -noinstall: only make the APK
$ErrorActionPreference = 'Stop'
$r = Split-Path $PSScriptRoot -Parent; $sdk = 'D:\AndroidSDK\SDK'; $bt = "$sdk\build-tools\34.0.0"; $o = "$r\toolchain\apk"; $n = "$sdk\ndk\28.2.13676358\toolchains\llvm\prebuilt\windows-x86_64\bin"
$env:JAVA_HOME = 'D:\Android JDK'; $env:Path = "$env:JAVA_HOME\bin;$env:Path"
New-Item -ItemType Directory -Force "$o\lib\arm64-v8a" | Out-Null
& "$n\llvm-strip.exe" --strip-unneeded -o "$o\lib\arm64-v8a\libps2EntryRunner.so" "$r\toolchain\b-android\ps2xRuntime\libps2EntryRunner.so"
foreach ($f in 'avcodec', 'avutil', 'swscale') { & "$n\llvm-strip.exe" --strip-unneeded -o "$o\lib\arm64-v8a\lib$f.so" "$r\toolchain\ffmpeg-android\lib\lib$f.so" } # small FFmpeg for the films (LGPL, see docs/LICENSES.md)
& "$bt\aapt2.exe" compile --dir "$PSScriptRoot\res" -o "$o\res.zip"; if ($LASTEXITCODE) { exit 1 }
& "$bt\aapt2.exe" compile --dir "$r\toolchain\icon" -o "$o\icon.zip" # made by tools/icon.py
if ($LASTEXITCODE) { exit 1 }
& "$bt\aapt2.exe" link -o "$o\raw.apk" "$o\res.zip" "$o\icon.zip" --manifest "$PSScriptRoot\AndroidManifest.xml" $(if ($debug) { '--debug-mode' }) -I "$sdk\platforms\android-34\android.jar"
if ($LASTEXITCODE) { exit 1 }
# The Java classes (the gamepad's motion sensor, the file picker), as classes.dex
Remove-Item -Recurse -Force "$o\java", "$o\dex" -ErrorAction SilentlyContinue; New-Item -ItemType Directory -Force "$o\java", "$o\dex" | Out-Null
& "$env:JAVA_HOME\bin\javac.exe" --release 11 -cp "$sdk\platforms\android-34\android.jar" -d "$o\java" (Get-ChildItem -Recurse "$PSScriptRoot\java" -Filter *.java).FullName; if ($LASTEXITCODE) { exit 1 }
& "$bt\d8.bat" --release --min-api 26 --lib "$sdk\platforms\android-34\android.jar" --output "$o\dex" (Get-ChildItem -Recurse "$o\java" -Filter *.class).FullName; if ($LASTEXITCODE) { exit 1 }
Copy-Item "$o\dex\classes.dex" "$o\classes.dex" -Force
Push-Location $o
# Compressed (extractNativeLibs="true"): a 13 MB download instead of 43; the phone unpacks the libraries once at install.
& "$env:JAVA_HOME\bin\jar.exe" uf raw.apk lib/arm64-v8a/libps2EntryRunner.so lib/arm64-v8a/libavcodec.so lib/arm64-v8a/libavutil.so lib/arm64-v8a/libswscale.so classes.dex
Pop-Location
& "$bt\zipalign.exe" -f -p 4 "$o\raw.apk" "$o\aligned.apk"
& "$bt\apksigner.bat" sign --ks "$env:USERPROFILE\.android\debug.keystore" --ks-pass pass:android --out "$o\rumble.apk" "$o\aligned.apk"
"APK $([math]::Round((Get-Item "$o\rumble.apk").Length/1MB,1)) MB"
if ($noinstall) { exit 0 }
adb shell am force-stop com.rumble.port # otherwise Android relaunches the game after the update and it starts twice
adb install -r "$o\rumble.apk"
