//! Placeholder wallet-address auth (A1). Real funds movement never happens
//! here — just identity, per §2 A1: "no funds movement yet, just identity."
//!
//! Address derivation is deliberately a stand-in: `0x` + first 20 bytes of
//! SHA-256(ed25519 pubkey), sized to fit the spec's VARCHAR(42) columns.
//! B1 (Track B) hasn't settled this network's real wallet/address format or
//! curve yet (§3 note, §7.11a) — swap this module out once it does.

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

pub fn derive_placeholder_address(pubkey: &VerifyingKey) -> String {
    let hash = Sha256::digest(pubkey.as_bytes());
    format!("0x{}", hex::encode(&hash[..20]))
}

/// Verify that `wallet_address` really is derived from `public_key_hex`, and
/// that `signature_hex` is a valid ed25519 signature over `message` under
/// that key. Returns Ok(()) only if both checks pass.
///
/// DEV-MODE BYPASS: if `RENDER_POOL_AUTH_DEV_MODE=1` is set in the server's
/// environment, this always succeeds and trusts `wallet_address` as given,
/// with a warning logged on every call. This exists because the reference
/// C++ clients in this scaffold do not hand-roll ed25519 signing (a crypto
/// primitive that's genuinely risky to hand-write without a compiler
/// available to test against) — real client-side signing needs a vetted
/// library (e.g. libsodium) wired into cpu-client/gpu-client before this
/// flag is ever unset in a real deployment. Never enable this outside
/// local development.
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

    let expected_address = derive_placeholder_address(&verifying_key);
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
