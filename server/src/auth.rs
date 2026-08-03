//! B1's real wallet/keypair format: ed25519 keypairs, wallet address =
//! `0x` + first 20 bytes of SHA-256(ed25519 pubkey) (fits the schema's
//! VARCHAR(42) columns). Chosen because it was already implemented and
//! exercised here from A1 onward and never gave a reason to want
//! something else — no separate curve/format decision needed. The actual
//! B1 gap was never the format, it was that nothing signed real requests
//! with it (see chain/wallet-cli) — DEV_MODE existed to let A2-A5 get
//! built and tested before that piece existed, not because this format
//! was provisional.

use ed25519_dalek::{Signature, Verifier, VerifyingKey};
use sha2::{Digest, Sha256};
use thiserror::Error;

#[derive(Debug, Error)]
pub enum AuthError {
    #[error("malformed public key")]
    MalformedPublicKey,
    #[error("malformed signature")]
    MalformedSignature,
    #[error("wallet_address does not match derived address for the supplied public key")]
    AddressMismatch,
    #[error("signature verification failed")]
    BadSignature,
    #[error("client version {0} is below the minimum required version {1}")]
    ClientTooOld(String, String),
}

pub fn derive_wallet_address(pubkey: &VerifyingKey) -> String {
    let hash = Sha256::digest(pubkey.as_bytes());
    format!("0x{}", hex::encode(&hash[..20]))
}

/// Verify that `wallet_address` really is derived from `public_key_hex`, and
/// that `signature_hex` is a valid ed25519 signature over `message` under
/// that key. Returns Ok(()) only if both checks pass.
///
/// DEV-MODE BYPASS: if `RENDER_POOL_AUTH_DEV_MODE=1` is set in the server's
/// environment, this always succeeds and trusts `wallet_address` as given,
/// with a warning logged on every call. This exists because hand-rolling
/// ed25519 signing in C++ is a real crypto primitive that's genuinely
/// risky to get right without a vetted library — cpu-client/gpu-client
/// instead shell out to chain/wallet-cli (a real Rust ed25519-dalek
/// keypair/signing tool) when given a `--wallet-key` path, which is what
/// actually lets this flag be unset. Never enable this outside local
/// development.
pub fn verify_signed_request(
    wallet_address: &str,
    public_key_hex: &str,
    signature_hex: &str,
    message: &[u8],
) -> Result<(), AuthError> {
    if std::env::var("RENDER_POOL_AUTH_DEV_MODE").as_deref() == Ok("1") {
        tracing::warn!(
            wallet_address,
            "RENDER_POOL_AUTH_DEV_MODE=1: skipping real signature verification, trusting wallet_address as given"
        );
        return Ok(());
    }

    let pubkey_bytes = hex::decode(public_key_hex.trim_start_matches("0x"))
        .map_err(|_| AuthError::MalformedPublicKey)?;
    let pubkey_arr: [u8; 32] = pubkey_bytes
        .as_slice()
        .try_into()
        .map_err(|_| AuthError::MalformedPublicKey)?;
    let verifying_key =
        VerifyingKey::from_bytes(&pubkey_arr).map_err(|_| AuthError::MalformedPublicKey)?;

    let expected_address = derive_wallet_address(&verifying_key);
    if !expected_address.eq_ignore_ascii_case(wallet_address) {
        return Err(AuthError::AddressMismatch);
    }

    let sig_bytes = hex::decode(signature_hex.trim_start_matches("0x"))
        .map_err(|_| AuthError::MalformedSignature)?;
    let sig_arr: [u8; 64] = sig_bytes
        .as_slice()
        .try_into()
        .map_err(|_| AuthError::MalformedSignature)?;
    let signature = Signature::from_bytes(&sig_arr);

    verifying_key
        .verify(message, &signature)
        .map_err(|_| AuthError::BadSignature)
}

/// Version-check on connect/task-poll (§7.6): reject clients below the
/// configured minimum. Versions are plain `major.minor.patch` strings;
/// no external semver dependency needed for this comparison.
pub fn check_min_version(client_version: &str, min_version: &str) -> Result<(), AuthError> {
    fn parse(v: &str) -> Option<(u32, u32, u32)> {
        let mut parts = v.split('.');
        let major = parts.next()?.parse().ok()?;
        let minor = parts.next()?.parse().ok()?;
        let patch = parts.next()?.parse().ok()?;
        Some((major, minor, patch))
    }

    let client = parse(client_version).ok_or(AuthError::ClientTooOld(
        client_version.to_string(),
        min_version.to_string(),
    ))?;
    let min = parse(min_version).expect("min_client_version in config must be valid semver");

    if client < min {
        return Err(AuthError::ClientTooOld(
            client_version.to_string(),
            min_version.to_string(),
        ));
    }
    Ok(())
}
