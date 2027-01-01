# An empty CL_ARCH keeps the managed interpreter available on targets
# without native interpreter assembly.
set(CL_ARCH "")
set(CL_AARCH64 OFF)
set(CL_X86_64 OFF)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64|ARM64)$")
    set(CL_ARCH aarch64)
    set(CL_AARCH64 ON)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(CL_ARCH x86_64)
    set(CL_X86_64 ON)
endif()
