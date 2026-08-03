#pragma once

// Shared Windows subprocess launcher: runs a full command line, waits for
// exit, and captures combined stdout+stderr. Extracted out of
// spirv_compile.cpp (which used this to shell out to glslangValidator)
// once wallet_signer.h needed the exact same "launch, wait, capture
// output" behavior for shelling out to wallet-cli — better to share the
// ~50 lines of pipe/handle plumbing than risk the two independently
// hand-rolled copies drifting apart.

#include <string>
#include <windows.h>

bool run_process_and_wait(const std::string& commandLine, DWORD& exitCode, std::string& output);
