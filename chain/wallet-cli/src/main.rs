// Self-custodial wallet CLI for this network's real ed25519 wallet format
// (server/src/auth.rs). Stands in for B2's physical secure-element
// appliance (see appliance/README.md) with a software equivalent -- same
// identity/signing role, no hardware to fabricate in this repo. Holds a
// private key on local disk (protect that file yourself -- this is not a
// hardened keystore, no OS-keychain integration here) and signs whatever
// byte string a caller (a human, or cpu-client/gpu-client via subprocess)
// hands it.
//
// Address derivation duplicates server/src/auth.rs::derive_wallet_address
// exactly (0x + first 20 bytes of SHA-256(pubkey)) -- these two must never
// drift from each other. Not shared via a crate: it's 3 lines, and a
// cross-project Cargo dependency for that would be more risk (workspace
// coupling between two otherwise-independent builds) than the duplication
// it avoids. If this function is ever touched, so must the other.

use ed25519_dalek::{Signer, SigningKey, VerifyingKey};
use sha2::{Digest, Sha256};
use std::env;
use std::fs;
use std::path::Path;
use std::process::ExitCode;

fn derive_wallet_address(pubkey: &VerifyingKey) -> String {
    let hash = Sha256::digest(pubkey.as_bytes());
    format!("0x{}", hex::encode(&hash[..20]))
}

fn load_key(path: &Path) -> Result<SigningKey, String> {
    let bytes = fs::read(path).map_err(|e| format!("could not read key file {}: {e}", path.display()))?;
    let arr: [u8; 32] = bytes.as_slice().try_into().map_err(|_| {
        format!(
            "key file {} is not a 32-byte ed25519 seed (got {} bytes)",
            path.display(),
            bytes.len()
        )
    })?;
    Ok(SigningKey::from_bytes(&arr))
}

fn cmd_generate(out: &Path) -> Result<(), String> {
    if out.exists() {
        return Err(format!(
            "{} already exists -- refusing to overwrite a wallet key",
            out.display()
        ));
    }
    let mut csprng = rand::rngs::OsRng;
    let signing_key = SigningKey::generate(&mut csprng);
    fs::write(out, signing_key.to_bytes()).map_err(|e| format!("could not write {}: {e}", out.display()))?;
    let address = derive_wallet_address(&signing_key.verifying_key());
    println!("wallet-cli: generated new key at {}", out.display());
    println!("wallet-cli: this file IS your private key -- back it up, never share it, protect its file permissions yourself");
    println!("address: {address}");
    Ok(())
}

fn cmd_address(key_path: &Path) -> Result<(), String> {
    let signing_key = load_key(key_path)?;
    println!("{}", derive_wallet_address(&signing_key.verifying_key()));
    Ok(())
}

fn cmd_sign(key_path: &Path, message: &[u8]) -> Result<(), String> {
    let signing_key = load_key(key_path)?;
    let signature = signing_key.sign(message);
    let address = derive_wallet_address(&signing_key.verifying_key());
    let out = serde_json::json!({
        "wallet_address": address,
        "public_key_hex": hex::encode(signing_key.verifying_key().as_bytes()),
        "signature": hex::encode(signature.to_bytes()),
    });
    println!("{out}");
    Ok(())
}

fn cmd_balance(key_path: &Path, host: &str, port: u16) -> Result<(), String> {
    let signing_key = load_key(key_path)?;
    let address = derive_wallet_address(&signing_key.verifying_key());
    let url = format!("http://{host}:{port}/wallet/{address}/balance");
    let body = ureq::get(&url)
        .call()
        .map_err(|e| format!("request to {url} failed: {e}"))?
        .into_string()
        .map_err(|e| format!("bad response body: {e}"))?;
    println!("{body}");
    Ok(())
}

// Reads the response body out of either a successful ureq::Response or an
// ureq::Error::Status -- a 400 (e.g. "insufficient balance") is a normal,
// expected outcome to report clearly, not just an opaque request failure.
fn body_of(result: Result<ureq::Response, ureq::Error>) -> Result<String, String> {
    match result {
        Ok(resp) => resp.into_string().map_err(|e| format!("bad response body: {e}")),
        Err(ureq::Error::Status(code, resp)) => {
            let body = resp.into_string().unwrap_or_default();
            Err(format!("server rejected the request (HTTP {code}): {body}"))
        }
        Err(e) => Err(format!("request failed: {e}")),
    }
}

fn cmd_send(key_path: &Path, to: &str, amount: &str, host: &str, port: u16) -> Result<(), String> {
    let signing_key = load_key(key_path)?;
    let address = derive_wallet_address(&signing_key.verifying_key());
    // §3 routes/wallet.rs::transfer signs over "transfer:{to_address}:{amount}".
    let message = format!("transfer:{to}:{amount}");
    let signature = signing_key.sign(message.as_bytes());

    let body = serde_json::json!({
        "wallet_address": address,
        "public_key_hex": hex::encode(signing_key.verifying_key().as_bytes()),
        "signature": hex::encode(signature.to_bytes()),
        "client_version": "0.1.0",
        "to_address": to,
        "amount": amount,
    });

    let url = format!("http://{host}:{port}/wallet/transfer");
    let result = ureq::post(&url).set("Content-Type", "application/json").send_string(&body.to_string());
    body_of(result)?;
    println!("wallet-cli: sent {amount} Fruit from {address} to {to}");
    Ok(())
}

fn print_usage() {
    eprintln!("wallet-cli: self-custodial ed25519 wallet for this render pool network");
    eprintln!();
    eprintln!("USAGE:");
    eprintln!("  wallet-cli generate --out <path>");
    eprintln!("  wallet-cli address --key <path>");
    eprintln!("  wallet-cli sign --key <path> --message <string>");
    eprintln!("  wallet-cli sign --key <path> --message-file <path>   (required for large messages -- e.g.");
    eprintln!("                                                        gpu-client's submit signs task_id:pixels_base64,");
    eprintln!("                                                        which blows past a command-line argument's length");
    eprintln!("                                                        limit for anything but a tiny tile)");
    eprintln!("  wallet-cli balance --key <path> [--host <host>] [--port <port>]");
    eprintln!("  wallet-cli send --key <path> --to <address> --amount <fruit> [--host <host>] [--port <port>]");
}

fn flag<'a>(args: &'a [String], name: &str) -> Option<&'a str> {
    args.iter()
        .position(|a| a == name)
        .and_then(|i| args.get(i + 1))
        .map(|s| s.as_str())
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().collect();
    if args.len() < 2 {
        print_usage();
        return ExitCode::FAILURE;
    }

    let rest = &args[2..].to_vec();
    let result = match args[1].as_str() {
        "generate" => match flag(rest, "--out") {
            Some(out) => cmd_generate(Path::new(out)),
            None => Err("generate requires --out <path>".into()),
        },
        "address" => match flag(rest, "--key") {
            Some(key) => cmd_address(Path::new(key)),
            None => Err("address requires --key <path>".into()),
        },
        "sign" => match flag(rest, "--key") {
            None => Err("sign requires --key <path>".into()),
            Some(key) => match (flag(rest, "--message"), flag(rest, "--message-file")) {
                (Some(_), Some(_)) => Err("sign takes --message or --message-file, not both".into()),
                (Some(message), None) => cmd_sign(Path::new(key), message.as_bytes()),
                (None, Some(message_file)) => match fs::read(message_file) {
                    Ok(bytes) => cmd_sign(Path::new(key), &bytes),
                    Err(e) => Err(format!("could not read --message-file {message_file}: {e}")),
                },
                (None, None) => Err("sign requires --message <string> or --message-file <path>".into()),
            },
        },
        "balance" => match flag(rest, "--key") {
            Some(key) => {
                let host = flag(rest, "--host").unwrap_or("127.0.0.1");
                let port: u16 = flag(rest, "--port").unwrap_or("8080").parse().unwrap_or(8080);
                cmd_balance(Path::new(key), host, port)
            }
            None => Err("balance requires --key <path>".into()),
        },
        "send" => match (flag(rest, "--key"), flag(rest, "--to"), flag(rest, "--amount")) {
            (Some(key), Some(to), Some(amount)) => {
                let host = flag(rest, "--host").unwrap_or("127.0.0.1");
                let port: u16 = flag(rest, "--port").unwrap_or("8080").parse().unwrap_or(8080);
                cmd_send(Path::new(key), to, amount, host, port)
            }
            _ => Err("send requires --key <path> --to <address> --amount <fruit>".into()),
        },
        other => Err(format!("unknown command '{other}'")),
    };

    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("wallet-cli: error: {e}");
            ExitCode::FAILURE
        }
    }
}
