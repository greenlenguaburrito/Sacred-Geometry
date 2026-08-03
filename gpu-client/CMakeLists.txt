cmake_minimum_required(VERSION 3.20)
project(gpu_worker_client CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Vulkan REQUIRED)

add_executable(gpu-client
    src/main.cpp
    src/vulkan_compute.cpp
    ../shared/spirv_compile.cpp
    ../shared/http_client.cpp
    ../shared/subprocess.cpp
    ../shared/wallet_signer.cpp
)

target_include_directories(gpu-client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../shared)
target_link_libraries(gpu-client PRIVATE Vulkan::Vulkan)

if(WIN32)
    target_link_libraries(gpu-client PRIVATE winhttp)
else()
    message(FATAL_ERROR
        "shared/http_client.cpp uses WinHTTP and is Windows-only for now. "
        "Porting to libcurl (Linux/macOS build machines) is a follow-up, not done in this scaffold pass.")
endif()

# spirv_compile.cpp shells out to glslangValidator.exe at runtime (see its
# doc comment for why) rather than linking glslang/shaderc directly — no
# extra CMake target needed for that, just Vulkan SDK's bin/ on PATH when
# gpu-client actually runs.
