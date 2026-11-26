# PlatformIO pre-script: link with the same hard-float ABI the sources are compiled with
# (build_flags reach the compiler but not the linker).
Import("env")  # noqa: F821  (provided by PlatformIO)

env.Append(LINKFLAGS=["-mfpu=fpv4-sp-d16", "-mfloat-abi=hard"])  # noqa: F821
