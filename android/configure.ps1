# Configure the ARM64 Android build (uses only sources already on disk). -pgo gen: recording build; -pgo use: optimised with toolchain/pgo/rumble.profdata; default: use when that file exists.
param($pgo = '')
$r = Split-Path $PSScriptRoot -Parent; $n = 'D:\AndroidSDK\SDK\ndk\28.2.13676358'; $d = "$r/toolchain/b-run/_deps".Replace('\','/')
$cm = (Get-ChildItem "$r\toolchain\cmake" -Directory | Select-Object -First 1).FullName + '\bin\cmake.exe'
$root = $r.Replace('\','/')
$prof = "$root/toolchain/pgo/rumble.profdata"
if (-not $pgo -and (Test-Path $prof)) { $pgo = 'use' }
$cxx = '-ffp-contract=off -mtune=cortex-a78 -g0 -fno-stack-protector'
$ld = '-Wl,-Bsymbolic'
if ($pgo -ne 'gen') { $cxx += ' -flto=thin'; $ld += ' -flto=thin -Wl,--thinlto-jobs=14 -Wl,--lto-O2 -Wl,--thinlto-cache-dir=lto-cache' } # whole-program optimisation
if ($pgo -eq 'gen') { $cxx += ' -fprofile-generate' }
if ($pgo -eq 'use') { $cxx += " \`"-fprofile-use=$prof\`" -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin" }
& $cm -S "$r\vendor\wf\PS2Recomp" -B "$r\toolchain\b-android" -G "Unix Makefiles" "-DCMAKE_MAKE_PROGRAM=$n\prebuilt\windows-x86_64\bin\make.exe" "-DCMAKE_TOOLCHAIN_FILE=$n\build\cmake\android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 "-DCMAKE_SHARED_LINKER_FLAGS=$ld" -DANDROID_STL=c++_static "-DCMAKE_CXX_FLAGS=$cxx" -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O2 -DNDEBUG" "-DCMAKE_C_FLAGS_RELWITHDEBINFO=-O2 -DNDEBUG" -DPS2X_ENABLE_SCCACHE=OFF -DPS2X_ENABLE_DILIGENT_GS=ON -DPS2X_ENABLE_DEBUG_UI=OFF -DPS2X_ENABLE_FFMPEG=ON "-DPS2X_FFMPEG_ANDROID_ROOT=$root/toolchain/ffmpeg-android" -DPS2X_ENABLE_RUNTIME_LOGS=ON -DDILIGENT_NO_OPENGL=ON "-DCMAKE_POLICY_VERSION_MINIMUM=3.10" -DFETCHCONTENT_FULLY_DISCONNECTED=ON "-DFETCHCONTENT_SOURCE_DIR_SSE2NEON=$root/android/shim" "-DFETCHCONTENT_SOURCE_DIR_RAYLIB=$d/raylib-src" "-DFETCHCONTENT_SOURCE_DIR_DILIGENTCORE=$d/diligentcore-src" "-DFETCHCONTENT_SOURCE_DIR_ABSEIL-CPP=$d/abseil-cpp-src" "-DPS2X_DEFAULT_BOOT_ELF=/storage/emulated/0/RumbleRacing/disc/SLUS_201.74"
"EXIT $LASTEXITCODE"
