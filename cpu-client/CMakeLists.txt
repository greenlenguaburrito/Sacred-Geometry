cmake_minimum_required(VERSION 3.20)
project(cpu_architect_client CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(cpu-client
    src/main.cpp
    ../shared/http_client.cpp
    ../shared/spirv_compile.cpp
    ../shared/subprocess.cpp
    ../shared/wallet_signer.cpp
)

target_include_directories(cpu-client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../shared)

find_package(Threads REQUIRED)
target_link_libraries(cpu-client PRIVATE Threads::Threads)

if(WIN32)
    target_link_libraries(cpu-client PRIVATE winhttp)
else()
    message(FATAL_ERROR
        "shared/http_client.cpp uses WinHTTP and is Windows-only for now. "
        "Porting to libcurl (Linux/macOS build machines) is a follow-up, not done in this scaffold pass.")
endif()

# ../shared/spirv_compile.cpp shells out to glslangValidator.exe for
# self-validation before upload (sdf_genome.h) — no Vulkan headers/lib
# needed here, just the compiler subprocess, so no find_package(Vulkan).
