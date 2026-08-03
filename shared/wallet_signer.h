#pragma once

// Shells out to chain/wallet-cli (a real Rust ed25519-dalek keypair/signing
// tool -- see chain/README.md) so cpu-client and gpu-client can sign real
// requests without hand-rolling ed25519 in C++, which server/src/auth.rs's
// doc comment on RENDER_POOL_AUTH_DEV_MODE explicitly calls out as a real
// crypto primitive too risky to hand-write here. Same subprocess pattern
// spirv_compile.cpp already uses for glslangValidator (see subprocess.h).

#include <optional>
#include <string>

namespace wallet_signer {

struct SignedRequest {
    std::string wallet_address;
    std::string public_key_hex;
    std::string signature;
};

// Runs `<walletCliPath> address --key <keyPath>`. Returns nullopt with
// `error` set if the subprocess couldn't be launched or exited non-zero.
std::optional<std::string> get_address(const std::string& walletCliPath, const std::string& keyPath,
                                        std::string& error);

// Writes `message` to a temp file and runs
// `<walletCliPath> sign --key <keyPath> --message-file <tempfile>`,
// parsing its single-line JSON stdout. Goes through a file rather than a
// --message argument because a message to sign (gpu-client's submit signs
// task_id:pixels_base64) can be far larger than a Windows command line
// can hold and may contain arbitrary bytes -- no restrictions on
// `message`'s content or size.
std::optional<SignedRequest> sign(const std::string& walletCliPath, const std::string& keyPath,
                                   const std::string& message, std::string& error);

} // namespace wallet_signer
