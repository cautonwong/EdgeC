//! lang-rust: minimal Rust .eapp sample (ABI v2 native).
//!
//! One-shot smoke app: hello -> resolve -> read -> publish(read+1.0) -> log.
//! CI runs it against the fake host in catalog/eapp_harness.py.

use std::os::unix::io::FromRawFd;
use std::os::unix::net::UnixStream;

use edgeos_app_sdk::json::Json;
use edgeos_app_sdk::Client;

fn run(fd: i32) -> Result<(), String> {
    // SAFETY: fd is the inherited host socketpair end passed by the
    // launcher (fd 3) or by the CI harness (--fd N); ownership moves here.
    let stream = unsafe { UnixStream::from_raw_fd(fd) };
    let mut client = Client::new(stream);
    // poll_step dispatches and ACKs the host hello frame.
    let mut dispatched = 0;
    for _ in 0..100 {
        dispatched = client.poll_step()?;
        if dispatched > 0 {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
    if dispatched == 0 {
        return Err("hello not received".to_string());
    }
    let resolved = client.call(
        "point_resolve",
        &Json::obj(vec![("name", Json::Str("app.lang-rust.value".into()))]),
    )?;
    let handle = match resolved.get("handle") {
        Some(Json::Num(n)) if *n == 7.0 => 7.0,
        other => return Err(format!("handle mismatch: {other:?}")),
    };
    let sample = client.call(
        "point_read",
        &Json::obj(vec![("handle", Json::Num(handle))]),
    )?;
    let value = match sample.get("value").and_then(|v| v.get("float")) {
        Some(Json::Num(n)) if *n == 220.5 => *n,
        other => return Err(format!("read value mismatch: {other:?}")),
    };
    client.call(
        "point_publish",
        &Json::obj(vec![
            ("handle", Json::Num(handle)),
            (
                "sample",
                Json::obj(vec![
                    (
                        "value",
                        Json::obj(vec![("float", Json::Num(value + 1.0))]),
                    ),
                    ("quality", Json::Str("good".into())),
                    ("source_ts", Json::Num(0.0)),
                ]),
            ),
        ]),
    )?;
    client.call(
        "log",
        &Json::obj(vec![
            ("level", Json::Str("info".into())),
            ("message", Json::Str("lang-rust published 221.5".into())),
        ]),
    )?;
    Ok(())
}

fn main() {
    let mut fd = 3;
    let args: Vec<String> = std::env::args().collect();
    for pair in args.windows(2) {
        if pair[0] == "--fd" {
            fd = pair[1].parse().unwrap_or(3);
        }
    }
    if let Err(err) = run(fd) {
        eprintln!("lang-rust: {err}");
        std::process::exit(1);
    }
}
