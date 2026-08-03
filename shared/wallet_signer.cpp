#include "wallet_signer.h"
#include "json_min.h"
#include "subprocess.h"

#include <fstream>
#include <sstream>
#include <windows.h>

namespace wallet_signer {

namespace {

// Wraps `arg` in double quotes for a Windows command line. Does not
// escape embedded quotes or backslashes -- fine here because every
// caller-supplied path this scaffold builds a command line from (the
// wallet-cli binary path, key path, temp message-file path) is guaranteed
// quote-free; a real general-purpose implementation needs full Windows
// arg-quoting rules (CommandLineToArgvW's escaping), not attempted here.
std::string quote_arg(const std::string& arg) {
    return "\"" + arg + "\"";
}

std::string trim_trailing_whitespace(const std::string& s) {
    size_t end = s.find_last_not_of(" \t\r\n");
    return end == std::string::npos ? "" : s.substr(0, end + 1);
}

// Same GetTempFileNameA dance spirv_compile.cpp uses. A message to sign
// (e.g. gpu-client's task_id:pixels_base64) can be far larger than a
// Windows command line can hold (~32K chars) and may contain arbitrary
// bytes -- passing it through a temp file sidesteps both the length limit
// and any argv-quoting concerns entirely, rather than passing it as a
// --message argument.
std::string get_temp_file_path(const char* prefix, const char* extension) {
    char tempDir[MAX_PATH];
    GetTempPathA(MAX_PATH, tempDir);
    char tempFile[MAX_PATH];
    GetTempFileNameA(tempDir, prefix, 0, tempFile);
    DeleteFileA(tempFile);
    return std::string(tempFile) + extension;
}

} // namespace

std::optional<std::string> get_address(const std::string& walletCliPath, const std::string& keyPath,
                                        std::string& error) {
    std::ostringstream cmd;
    cmd << quote_arg(walletCliPath) << " address --key " << quote_arg(keyPath);

    DWORD exitCode = 1;
    std::string output;
    if (!run_process_and_wait(cmd.str(), exitCode, output)) {
        error = output;
        return std::nullopt;
    }
    if (exitCode != 0) {
        error = "wallet-cli address failed (exit " + std::to_string(exitCode) + "): " + output;
        return std::nullopt;
    }

    std::string address = trim_trailing_whitespace(output);
    if (address.empty()) {
        error = "wallet-cli address produced empty output";
        return std::nullopt;
    }
    return address;
}

std::optional<SignedRequest> sign(const std::string& walletCliPath, const std::string& keyPath,
                                   const std::string& message, std::string& error) {
    std::string messagePath = get_temp_file_path("wcs", ".msg");
    {
        std::ofstream f(messagePath, std::ios::binary);
        if (!f) {
            error = "failed to write temp message file at " + messagePath;
            return std::nullopt;
        }
        f.write(message.data(), static_cast<std::streamsize>(message.size()));
    }

    std::ostringstream cmd;
    cmd << quote_arg(walletCliPath) << " sign --key " << quote_arg(keyPath) << " --message-file "
        << quote_arg(messagePath);

    DWORD exitCode = 1;
    std::string output;
    bool launched = run_process_and_wait(cmd.str(), exitCode, output);
    DeleteFileA(messagePath.c_str());

    if (!launched) {
        error = output;
        return std::nullopt;
    }
    if (exitCode != 0) {
        error = "wallet-cli sign failed (exit " + std::to_string(exitCode) + "): " + output;
        return std::nullopt;
    }

    SignedRequest result;
    result.wallet_address = json_min::extract_string_field(output, "wallet_address");
    result.public_key_hex = json_min::extract_string_field(output, "public_key_hex");
    result.signature = json_min::extract_string_field(output, "signature");

    if (result.wallet_address.empty() || result.public_key_hex.empty() || result.signature.empty()) {
        error = "could not parse wallet-cli sign output: " + output;
        return std::nullopt;
    }
    return result;
}

} // namespace wallet_signer
