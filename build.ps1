# build.ps1 - build and test VoiceShield on Windows.
#   .\build.ps1            host harness + simulated calls + the four test runs
#   .\build.ps1 -Arm       also cross-compile the detector for Cortex-M4F and Cortex-M55
#   .\build.ps1 -Codecs    also run the codec tests (needs ffmpeg on PATH)
#   .\build.ps1 -Firmware  also build the Nucleo-F446RE firmware (mic and replay) with PlatformIO
param([switch]$Arm, [switch]$Codecs, [switch]$Firmware)
$ErrorActionPreference = "Stop"
$rt = Join-Path $PSScriptRoot "rt"
Push-Location $rt
try {
    Write-Host "== LPC learning engine (E01) and its tests (T01-T07)"
    g++ -O2 -std=c++17 -Wall -Wextra (Join-Path $PSScriptRoot "lpc.cpp") -o (Join-Path $PSScriptRoot "lpc.exe")
    if ($LASTEXITCODE) { throw "lpc build failed" }
    & (Join-Path $PSScriptRoot "lpc.exe") selftest
    if ($LASTEXITCODE) { throw "lpc selftest failed" }

    Write-Host "== Linux / PC port (stdin PCM)"
    $lx = Join-Path $PSScriptRoot "firmware\linux"
    $cm = Join-Path $PSScriptRoot "firmware\common"
    g++ -O2 -std=c++17 -Wall -Wextra -I . -I $cm (Join-Path $lx "vs_live.cpp") (Join-Path $cm "vs_app.cpp") voiceshield_rt.cpp -o (Join-Path $lx "vs_live.exe")
    if ($LASTEXITCODE) { throw "Linux port build failed" }

    Write-Host "== host build (g++)"
    g++ -O2 -std=c++17 -Wall -Wextra vs_host.cpp vs_call.cpp voiceshield_rt.cpp -o vs_host.exe
    if ($LASTEXITCODE) { throw "host build failed" }

    Write-Host "== simulated calls"
    py -3.11 make_test_calls.py --out calls
    if ($LASTEXITCODE) { throw "make_test_calls.py failed" }

    Write-Host "== simulated call tests (T08-T11, takeover)"
    .\vs_host.exe -H
    foreach ($f in "bot_clean", "bot_codec_noise", "bot_adversarial", "human_like", "takeover") {
        .\vs_host.exe "calls\$f.wav" -s
    }

    Write-Host "== fusion and CUSUM tests (T20-T23)"
    g++ -O2 -std=c++17 -Wall -Wextra -I . tests\test_fusion.cpp voiceshield_rt.cpp -o tests\test_fusion.exe
    if ($LASTEXITCODE) { throw "test build failed" }
    foreach ($seed in 11..15) {     # five 60 s genuine calls widen T20
        py -3.11 make_test_calls.py --out "calls\genuine_s$seed" --seed $seed --dur 60 --only human_like | Out-Null
    }
    .\tests\test_fusion.exe calls @((Get-ChildItem calls\genuine_s*\human_like.wav).FullName)
    if ($LASTEXITCODE) { throw "fusion tests failed" }

    Write-Host "== call layer (E06): two-sided simulated calls (TT07), tests T20, T21, T28, T36, T37"
    py -3.11 make_dialogs.py --out calls\dialogs
    if ($LASTEXITCODE) { throw "make_dialogs.py failed" }
    g++ -O2 -std=c++17 -Wall -Wextra -I . tests\test_call.cpp vs_call.cpp voiceshield_rt.cpp -o tests\test_call.exe
    if ($LASTEXITCODE) { throw "call test build failed" }
    .\tests\test_call.exe calls\dialogs
    if ($LASTEXITCODE) { throw "call layer tests failed" }

    Write-Host "== fixed-point profiles (E17): same tests, and the calls side by side"
    $profiles = [ordered]@{ "float" = @(); "fixed" = @("-DVS_FIXED=1"); "fixed+lite" = @("-DVS_FIXED=1", "-DVS_LITE=1") }
    foreach ($p in $profiles.Keys) {
        $tag = $p -replace '\+', '_'
        g++ -O2 -std=c++17 -Wall -Wextra @($profiles[$p]) -I . tests\test_fusion.cpp voiceshield_rt.cpp -o "tests\test_fusion_$tag.exe"
        g++ -O2 -std=c++17 -Wall -Wextra @($profiles[$p]) vs_host.cpp vs_call.cpp voiceshield_rt.cpp -o "tests\vs_host_$tag.exe"
        if ($LASTEXITCODE) { throw "$p build failed" }
        g++ -O2 -std=c++17 -Wall -Wextra @($profiles[$p]) -I . tests\test_call.cpp vs_call.cpp voiceshield_rt.cpp -o "tests\test_call_$tag.exe"
        if ($LASTEXITCODE) { throw "$p call test build failed" }
        & ".\tests\test_fusion_$tag.exe" calls @((Get-ChildItem calls\genuine_s*\human_like.wav).FullName) | Out-Null
        if ($LASTEXITCODE) { throw "fusion tests failed for $p" }
        & ".\tests\test_call_$tag.exe" calls\dialogs | Out-Null
        if ($LASTEXITCODE) { throw "call layer tests failed for $p" }
        foreach ($f in "bot_clean", "bot_adversarial", "human_like", "takeover") {
            $r = (& ".\tests\vs_host_$tag.exe" "calls\$f.wav" -s) -split ','
            "  {0,-10} {1,-16} {2,-13} alert {3,6} s  jitter {4}%  shimmer {5}%" -f $p, $f, $r[1], $r[3], $r[7], $r[8]
        }
    }

    if ($Arm) {
        Write-Host "== Arm core matrix (T14)"
        & (Join-Path $PSScriptRoot "tools\arm_matrix.ps1")
    }
    if ($Codecs) {
        Write-Host "== codec tests (T15)"
        py -3.11 run_codec_tests.py --csv calls\codec\results.csv
    }
    if ($Firmware) {
        Write-Host "== Nucleo-F446RE firmware (E03)"
        $fw = Join-Path $PSScriptRoot "firmware\nucleo_f446re"
        py -3.11 (Join-Path $fw "tools\wav_to_header.py") calls\bot_clean.wav --seconds 12
        & "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -d $fw
        if ($LASTEXITCODE) { throw "firmware build failed" }
    }
} finally {
    Pop-Location
}
