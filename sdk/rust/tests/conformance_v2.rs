use std::io::{Read, Write};
use std::os::unix::io::AsRawFd;
use std::os::unix::net::UnixStream;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use edgeos_app_sdk::json::{parse, write, Json};
use edgeos_app_sdk::Client;

fn vectors_path() -> PathBuf {
    if let Ok(root) = std::env::var("EDGEC_SOURCE_DIR") {
        let candidate = PathBuf::from(root).join("sdk/conformance/vectors_v2.json");
        if candidate.exists() {
            return candidate;
        }
    }
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../conformance/vectors_v2.json")
}

fn write_frame(stream: &mut UnixStream, payload: &str) {
    let bytes = payload.as_bytes();
    let len = u32::try_from(bytes.len()).unwrap();
    stream.write_all(&len.to_be_bytes()).unwrap();
    stream.write_all(bytes).unwrap();
}

fn read_frame(stream: &mut UnixStream) -> Result<String, String> {
    let mut header = [0u8; 4];
    stream.read_exact(&mut header).map_err(|e| e.to_string())?;
    let len = u32::from_be_bytes(header) as usize;
    let mut payload = vec![0u8; len];
    stream.read_exact(&mut payload).map_err(|e| e.to_string())?;
    String::from_utf8(payload).map_err(|e| e.to_string())
}

fn run_vector(vector: &Json) -> Result<(), String> {
    let steps = vector.get("steps").and_then(Json::as_arr).ok_or("missing steps")?;
    let (app, mut host) = UnixStream::pair().map_err(|e| e.to_string())?;
    let host_steps: Vec<Json> = steps.to_vec();
    let host = thread::spawn(move || -> Result<(), String> {
        for (index, step) in host_steps.iter().enumerate() {
            let frame = read_frame(&mut host)?;
            let request = parse(&frame)?;
            let want_fn = step.get("fn").and_then(Json::as_str).ok_or("missing fn")?;
            let got_fn = request.get("fn").and_then(Json::as_str).unwrap_or("");
            if got_fn != want_fn {
                return Err(format!("step {index} fn got {got_fn} want {want_fn}"));
            }
            let want_args = step.get("args").ok_or("missing args")?;
            let got_args = request.get("args").ok_or("missing request args")?;
            if got_args != want_args {
                return Err(format!(
                    "step {index} args got {} want {}",
                    write(got_args),
                    write(want_args)
                ));
            }
            let expect = step.get("expect").ok_or("missing expect")?;
            let response = if expect.get("ok").and_then(Json::as_bool) == Some(true) {
                Json::obj(vec![
                    ("id", request.get("id").cloned().unwrap_or(Json::Null)),
                    ("ok", Json::Bool(true)),
                    (
                        "result",
                        expect.get("result").cloned().unwrap_or(Json::Obj(Default::default())),
                    ),
                ])
            } else {
                Json::obj(vec![
                    ("id", request.get("id").cloned().unwrap_or(Json::Null)),
                    ("ok", Json::Bool(false)),
                    (
                        "code",
                        expect.get("code").cloned().unwrap_or(Json::Str("internal".to_string())),
                    ),
                ])
            };
            write_frame(&mut host, &write(&response));
        }
        Ok(())
    });

    let mut client = Client::new(app);
    for (index, step) in steps.iter().enumerate() {
        let fn_name = step.get("fn").and_then(Json::as_str).ok_or("missing fn")?;
        let args = step.get("args").ok_or("missing args")?;
        let expect = step.get("expect").ok_or("missing expect")?;
        let result = client.call(fn_name, args);
        if expect.get("ok").and_then(Json::as_bool) == Some(true) {
            let want = expect.get("result").cloned().unwrap_or(Json::Obj(Default::default()));
            match result {
                Ok(got) if got == want => {}
                Ok(got) => {
                    return Err(format!(
                        "step {index} {fn_name} result got {} want {}",
                        write(&got),
                        write(&want)
                    ))
                }
                Err(err) => return Err(format!("step {index} {fn_name} failed: {err}")),
            }
        } else {
            let want_code = expect.get("code").and_then(Json::as_str).ok_or("missing code")?;
            match result {
                Err(code) if code == want_code => {}
                Err(code) => {
                    return Err(format!("step {index} {fn_name} code got {code} want {want_code}"))
                }
                Ok(got) => {
                    return Err(format!(
                        "step {index} {fn_name} expected {want_code}, got {}",
                        write(&got)
                    ))
                }
            }
        }
    }
    drop(client);
    host.join().map_err(|_| "host thread panicked".to_string())??;
    Ok(())
}

#[test]
fn interleaved_events_are_queued_dispatched_and_acked() {
    let (app, mut host) = UnixStream::pair().unwrap();
    let host_thread = thread::spawn(move || -> Result<(), String> {
        let req1 = parse(&read_frame(&mut host)?)?;
        if req1.get("fn").and_then(Json::as_str) != Some("point_read") {
            return Err("first request was not point_read".to_string());
        }
        write_frame(
            &mut host,
            "{\"id\":201,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"point_change\",\"payload\":\"a\"}}",
        );
        write_frame(
            &mut host,
            "{\"id\":202,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"tick\",\"payload\":\"b\"}}",
        );
        let response = Json::obj(vec![
            ("id", req1.get("id").cloned().unwrap_or(Json::Null)),
            ("ok", Json::Bool(true)),
            (
                "result",
                Json::obj(vec![
                    (
                        "value",
                        Json::obj(vec![("float", Json::Num(2.5))]),
                    ),
                    ("quality", Json::Str("good".to_string())),
                    ("source_ts", Json::Num(9.0)),
                ]),
            ),
        ]);
        write_frame(&mut host, &write(&response));
        for want in [201.0, 202.0] {
            let ack = parse(&read_frame(&mut host)?)?;
            if ack.get("id") != Some(&Json::Num(want)) {
                return Err(format!("ack id got {} want {want}", write(&ack)));
            }
        }
        let req2 = parse(&read_frame(&mut host)?)?;
        if req2.get("fn").and_then(Json::as_str) != Some("now") {
            return Err("second request was not now".to_string());
        }
        let response2 = Json::obj(vec![
            ("id", req2.get("id").cloned().unwrap_or(Json::Null)),
            ("ok", Json::Bool(true)),
            ("result", Json::obj(vec![("now_ms", Json::Num(123.0))])),
        ]);
        write_frame(&mut host, &write(&response2));
        Ok(())
    });

    let mut client = Client::new(app);
    let seen = Arc::new(Mutex::new(Vec::new()));
    let sink = seen.clone();
    client.set_event_handler(move |args| {
        sink.lock().unwrap().push(write(args));
    });
    let sample = client
        .call(
            "point_read",
            &Json::obj(vec![("handle", Json::Num(7.0))]),
        )
        .expect("point_read");
    assert_eq!(sample.get("quality").and_then(Json::as_str), Some("good"));
    let now = client.call("now", &Json::obj(Vec::new())).expect("now");
    assert_eq!(now.get("now_ms"), Some(&Json::Num(123.0)));
    host_thread.join().unwrap().expect("host");
    let events = seen.lock().unwrap();
    assert_eq!(events.len(), 2);
    assert!(events[0].contains("point_change"));
    assert!(events[1].contains("tick"));
}

#[test]
fn poll_step_partial_writes_dispatch_ack_and_eof() {
    let (app, mut host) = UnixStream::pair().unwrap();
    host.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
    let raw_fd = app.as_raw_fd();
    let mut client = Client::new(app);
    assert_eq!(client.as_raw_fd(), raw_fd);
    let seen = Arc::new(Mutex::new(Vec::new()));
    let sink = seen.clone();
    client.set_event_handler(move |args| {
        sink.lock().unwrap().push(write(args));
    });
    assert_eq!(client.poll_step(), Ok(0));

    let body = "{\"id\":501,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"point_change\",\"payload\":\"partial\"}}";
    let mut wire = Vec::from((body.len() as u32).to_be_bytes());
    wire.extend_from_slice(body.as_bytes());
    host.write_all(&wire[..2]).unwrap();
    assert_eq!(client.poll_step(), Ok(0));
    host.write_all(&wire[2..6]).unwrap();
    assert_eq!(client.poll_step(), Ok(0));
    host.write_all(&wire[6..]).unwrap();
    assert_eq!(client.poll_step(), Ok(1));
    let ack = parse(&read_frame(&mut host).unwrap()).unwrap();
    assert_eq!(ack.get("id"), Some(&Json::Num(501.0)));
    assert_eq!(client.poll_step(), Ok(0));
    let events = seen.lock().unwrap();
    assert_eq!(events.len(), 1);
    assert!(events[0].contains("point_change"));
    assert!(events[0].contains("partial"));

    let mut too_big = UnixStream::pair().unwrap();
    let mut bad_client = Client::new(too_big.0);
    too_big
        .1
        .write_all(&((1u32 << 20) + 1).to_be_bytes())
        .unwrap();
    assert_eq!(bad_client.poll_step().unwrap_err(), "protocol");
    drop(too_big.1);
    assert_eq!(bad_client.poll_step().unwrap_err(), "eof");
}

#[test]
fn poll_step_rejects_zero_length_and_restores_blocking() {
    let (app, mut host) = UnixStream::pair().unwrap();
    host.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
    let mut client = Client::new(app);
    host.write_all(&0u32.to_be_bytes()).unwrap();
    assert_eq!(client.poll_step().unwrap_err(), "protocol");

    let host_thread = thread::spawn(move || -> Result<(), String> {
        let request = parse(&read_frame(&mut host)?)?;
        let id = request
            .get("id")
            .and_then(|v| match v {
                Json::Num(n) => Some(*n),
                _ => None,
            })
            .ok_or("missing id")?;
        let response = Json::obj(vec![
            ("id", Json::Num(id)),
            ("ok", Json::Bool(true)),
            ("result", Json::obj(vec![("now_ms", Json::Num(77.0))])),
        ]);
        write_frame(&mut host, &write(&response));
        Ok(())
    });
    let now = client.call("now", &Json::obj(Vec::new())).expect("blocking call");
    assert_eq!(now.get("now_ms"), Some(&Json::Num(77.0)));
    host_thread.join().unwrap().expect("host");
}

#[test]
fn poll_step_and_call_share_incremental_rx_buffer() {
    let (app, mut host) = UnixStream::pair().unwrap();
    host.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
    let mut client = Client::new(app);
    let seen = Arc::new(Mutex::new(Vec::new()));
    let sink = seen.clone();
    client.set_event_handler(move |args| {
        sink.lock().unwrap().push(write(args));
    });

    let body = "{\"id\":601,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"tick\"}}";
    let mut wire = Vec::from((body.len() as u32).to_be_bytes());
    wire.extend_from_slice(body.as_bytes());
    host.write_all(&wire[..2]).unwrap();
    assert_eq!(client.poll_step(), Ok(0));

    let host_thread = thread::spawn(move || -> Result<(), String> {
        host.write_all(&wire[2..]).map_err(|e| e.to_string())?;
        let request = parse(&read_frame(&mut host)?)?;
        if request.get("fn").and_then(Json::as_str) != Some("now") {
            return Err("expected now request".to_string());
        }
        let id_raw = request
            .get("id")
            .and_then(|v| match v {
                Json::Num(n) => Some(*n),
                _ => None,
            })
            .ok_or("missing id")?;
        let response = Json::obj(vec![
            ("id", Json::Num(id_raw)),
            ("ok", Json::Bool(true)),
            ("result", Json::obj(vec![("now_ms", Json::Num(321.0))])),
        ]);
        write_frame(&mut host, &write(&response));
        let ack = parse(&read_frame(&mut host)?)?;
        if ack.get("id") != Some(&Json::Num(601.0)) {
            return Err(format!("ack id mismatch: {}", write(&ack)));
        }
        Ok(())
    });

    let now = client.call("now", &Json::obj(Vec::new())).expect("now");
    assert_eq!(now.get("now_ms"), Some(&Json::Num(321.0)));
    host_thread.join().unwrap().expect("host");
    let events = seen.lock().unwrap();
    assert_eq!(events.len(), 1);
    assert!(events[0].contains("tick"));
}

#[test]
fn replays_v2_conformance_vectors() {
    assert_eq!(edgeos_app_sdk::abi_v2::ABI_VERSION, "2.0.0");
    let text = std::fs::read_to_string(vectors_path()).expect("read vectors_v2.json");
    let root = parse(&text).expect("parse vectors_v2.json");
    let vectors = root.get("vectors").and_then(Json::as_arr).expect("vectors array");
    assert!(!vectors.is_empty());
    for vector in vectors {
        let name = vector.get("name").and_then(Json::as_str).unwrap_or("unnamed");
        if let Err(err) = run_vector(vector) {
            panic!("vector {name} failed: {err}");
        }
    }
}
