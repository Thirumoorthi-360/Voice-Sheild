# arm_matrix.ps1 - compile the detector (rt/voiceshield_rt.cpp) for a range of Arm cores and
# report code size, detector RAM and how floating point is done. Cores without an FPU are also
# built with the fixed-point profiles (VS_FIXED, VS_FIXED + VS_LITE).
# Needs the Arm GNU toolchain (arm-none-eabi-g++) on PATH. AArch64 needs aarch64-none-elf-g++.
$ErrorActionPreference = "Stop"
$rt = Join-Path $PSScriptRoot "..\rt"
$src = Join-Path $rt "voiceshield_rt.cpp"
$out = Join-Path $env:TEMP "vs_arm_matrix"
New-Item -ItemType Directory -Force $out | Out-Null
$common = "-O2", "-std=c++17", "-fno-math-errno", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra", "-Wdouble-promotion"
$targets = @(
    @{ n = "Cortex-M0+ (Armv6-M, no FPU)";       f = "-mcpu=cortex-m0plus", "-mthumb", "-mfloat-abi=soft"; soft = $true },
    @{ n = "Cortex-M3 (Armv7-M, no FPU)";        f = "-mcpu=cortex-m3", "-mthumb", "-mfloat-abi=soft"; soft = $true },
    @{ n = "Cortex-M23 (Armv8-M base, no FPU)";  f = "-mcpu=cortex-m23", "-mthumb", "-mfloat-abi=soft"; soft = $true },
    @{ n = "Cortex-M4F (Armv7E-M, SP FPU)";      f = "-mcpu=cortex-m4", "-mthumb", "-mfpu=fpv4-sp-d16", "-mfloat-abi=hard" },
    @{ n = "Cortex-M7 (Armv7E-M, DP FPU)";       f = "-mcpu=cortex-m7", "-mthumb", "-mfpu=fpv5-d16", "-mfloat-abi=hard" },
    @{ n = "Cortex-M33 (Armv8-M main, FPU)";     f = "-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=hard" },
    @{ n = "Cortex-M55 (Armv8.1-M, Helium)";     f = "-mcpu=cortex-m55", "-mthumb", "-mfloat-abi=hard" },
    @{ n = "Cortex-M85 (Armv8.1-M, Helium)";     f = "-mcpu=cortex-m85", "-mthumb", "-mfloat-abi=hard" },
    @{ n = "Cortex-A7 (Armv7-A, 32-bit, NEON)";  f = "-mcpu=cortex-a7", "-marm", "-mfpu=neon-vfpv4", "-mfloat-abi=hard" },
    @{ n = "Cortex-A53 (Armv8-A, 32-bit, NEON)"; f = "-mcpu=cortex-a53", "-marm", "-mfpu=neon-fp-armv8", "-mfloat-abi=hard" }
)
$profiles = [ordered]@{ "float" = @(); "fixed" = @("-DVS_FIXED=1"); "fixed+lite" = @("-DVS_FIXED=1", "-DVS_LITE=1") }

# detector RAM per profile, from a host build (same 32-bit layout)
$ram = @{}
foreach ($p in $profiles.Keys) {
    $probe = Join-Path $out "sizeof.cpp"
    Set-Content -Encoding ascii $probe "#include `"voiceshield_rt.h`"`n#include <cstdio>`nint main(){std::printf(`"%u`",(unsigned)sizeof(VSDetector));}"
    & g++ -std=c++17 @($profiles[$p]) -I $rt $probe -o (Join-Path $out "sizeof.exe") 2>&1 | Out-Null
    $ram[$p] = & (Join-Path $out "sizeof.exe")
}

"{0,-36} {1,-11} {2,9} {3,9} {4,10}  {5}" -f "core", "profile", "code (B)", "RAM (B)", "call (B)", "floating point"
$callSrc = Join-Path $rt "vs_call.cpp"      # the call layer (E06), on top of the detector
foreach ($t in $targets) {
    $plist = if ($t.soft) { $profiles.Keys } else { @("float") }
    foreach ($p in $plist) {
        $obj = Join-Path $out ((($t.n -split " ")[0]) + "_" + ($p -replace '\+', '_') + ".o")
        & arm-none-eabi-g++ @($t.f) @common @($profiles[$p]) -c $src -o $obj 2>&1 | Out-Null
        if ($LASTEXITCODE) { "{0,-36} {1,-11} {2,9}" -f $t.n, $p, "FAILED"; continue }
        $text = ((& arm-none-eabi-size $obj)[1] -split "\s+")[1]
        $softFns = @(& arm-none-eabi-nm -u $obj | Select-String -Pattern "__aeabi_f|__aeabi_d|sf3|df3|sf2|si2sf|sf2si")
        $fp = if ($softFns.Count) { "software ($($softFns.Count) helpers)" } else { "hardware" }
        $cobj = $obj -replace '\.o$', '_call.o'
        & arm-none-eabi-g++ @($t.f) @common @($profiles[$p]) -I $rt -c $callSrc -o $cobj 2>&1 | Out-Null
        $ctext = if ($LASTEXITCODE) { "FAILED" } else { ((& arm-none-eabi-size $cobj)[1] -split "\s+")[1] }
        "{0,-36} {1,-11} {2,9} {3,9} {4,10}  {5}" -f $t.n, $p, $text, $ram[$p], $ctext, $fp
    }
}
"RAM is the detector alone; the call layer adds about 230 bytes (sizeof(VSCall) - sizeof(VSDetector))."
