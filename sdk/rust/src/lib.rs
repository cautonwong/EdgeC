//! Thin std-only client for the EdgeC edgeos:app@2.0.0 wire protocol.
pub mod abi_v2;
pub mod json;

use std::collections::VecDeque;
use std::io::{ErrorKind, Read, Write};
use std::os::unix::io::{AsRawFd, RawFd};
use std::os::unix::net::UnixStream;

use json::{parse, write, Json};

const EVENT_QUEUE_CAP: usize = 16;
const MAX_FRAME_BYTES: usize = 1 << 20;

struct BlockingRestore<'a>(&'a UnixStream);

impl Drop for BlockingRestore<'_> {
    fn drop(&mut self) {
        let _ = self.0.set_nonblocking(false);
    }
}

fn take_frame_from(rx_buf: &mut Vec<u8>) -> Result<Option<String>, String> {
    if rx_buf.len() < 4 {
        return Ok(None);
    }
    let len = u32::from_be_bytes([rx_buf[0], rx_buf[1], rx_buf[2], rx_buf[3]]) as usize;
    if len == 0 || len > MAX_FRAME_BYTES {
        rx_buf.clear();
        return Err("protocol".to_string());
    }
    let total = 4 + len;
    if rx_buf.len() < total {
        return Ok(None);
    }
    let payload = rx_buf[4..total].to_vec();
    rx_buf.drain(..total);
    String::from_utf8(payload).map(Some).map_err(|_| "protocol".to_string())
}

fn frame_need_from(rx_buf: &mut Vec<u8>) -> Result<usize, String> {
    if rx_buf.len() < 4 {
        return Ok(4 - rx_buf.len());
    }
    let len = u32::from_be_bytes([rx_buf[0], rx_buf[1], rx_buf[2], rx_buf[3]]) as usize;
    if len == 0 || len > MAX_FRAME_BYTES {
        rx_buf.clear();
        return Err("protocol".to_string());
    }
    let total = 4 + len;
    if rx_buf.len() >= total {
        return Ok(0);
    }
    Ok(total - rx_buf.len())
}

fn collect_nonblocking_frames(
    mut stream: &UnixStream,
    rx_buf: &mut Vec<u8>,
) -> Result<(Vec<String>, bool), String> {
    let mut frames = Vec::new();
    let mut chunk = [0u8; 8192];
    loop {
        while let Some(frame) = take_frame_from(rx_buf)? {
            frames.push(frame);
        }
        match stream.read(&mut chunk) {
            Ok(0) => return Ok((frames, true)),
            Ok(n) => rx_buf.extend_from_slice(&chunk[..n]),
            Err(e) if e.kind() == ErrorKind::WouldBlock => return Ok((frames, false)),
            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
            Err(_) => return Err("transport".to_string()),
        }
    }
}

struct QueuedEvent {
    id: u64,
    args: Json,
}

pub struct Client {
    stream: UnixStream,
    next_id: u64,
    event_handler: Option<Box<dyn FnMut(&Json)>>,
    events: VecDeque<QueuedEvent>,
    rx_buf: Vec<u8>,
}

impl AsRawFd for Client {
    fn as_raw_fd(&self) -> RawFd {
        self.stream.as_raw_fd()
    }
}

impl Client {
    pub fn new(stream: UnixStream) -> Client {
        Client {
            stream,
            next_id: 1,
            event_handler: None,
            events: VecDeque::new(),
            rx_buf: Vec::new(),
        }
    }

    /// Install the app's app_on_event consumer. The handler receives the event
    /// `args` object; events are dispatched and ACKed while `call()` waits or
    /// during `poll_step()`.
    pub fn set_event_handler<F: FnMut(&Json) + 'static>(&mut self, handler: F) {
        self.event_handler = Some(Box::new(handler));
    }

    pub fn into_inner(self) -> UnixStream {
        self.stream
    }

    /// Non-blocking reactor step sharing the incremental receive buffer with
    /// `call()`. Returns the number of host frames dispatched and ACKed, 0 when
    /// no complete frame is available, or "eof"/"protocol"/"transport".
    pub fn poll_step(&mut self) -> Result<usize, String> {
        let frames;
        let eof;
        {
            let _restore = BlockingRestore(&self.stream);
            self.stream
                .set_nonblocking(true)
                .map_err(|_| "transport".to_string())?;
            (frames, eof) = collect_nonblocking_frames(&self.stream, &mut self.rx_buf)?;
        }
        let mut dispatched = 0usize;
        for frame in &frames {
            self.dispatch_poll_frame(frame)?;
            dispatched += 1;
        }
        if eof && dispatched == 0 {
            return Err("eof".to_string());
        }
        Ok(dispatched)
    }

    fn take_frame(&mut self) -> Result<Option<String>, String> {
        take_frame_from(&mut self.rx_buf)
    }

    fn frame_need(&mut self) -> Result<usize, String> {
        frame_need_from(&mut self.rx_buf)
    }

    fn dispatch_poll_frame(&mut self, frame: &str) -> Result<(), String> {
        let request = parse(frame).map_err(|_| "protocol".to_string())?;
        let fn_name = request
            .get("fn")
            .and_then(Json::as_str)
            .ok_or_else(|| "protocol".to_string())?;
        let id = match request.get("id") {
            Some(Json::Num(value)) if *value >= 0.0 => *value as u64,
            _ => 0,
        };
        match fn_name {
            "app_on_event" => {
                let args = request
                    .get("args")
                    .cloned()
                    .unwrap_or(Json::Obj(Default::default()));
                if let Some(handler) = self.event_handler.as_mut() {
                    handler(&args);
                }
                let ack = Json::obj(vec![("id", Json::Num(id as f64))]);
                self.write_frame(&write(&ack))?;
            }
            "hello" => {
                let result = Json::obj(vec![("abi", Json::Str("1.0.0".to_string()))]);
                let response = Json::obj(vec![
                    ("id", Json::Num(id as f64)),
                    ("ok", Json::Bool(true)),
                    ("result", result),
                ]);
                self.write_frame(&write(&response))?;
            }
            "app_init" | "app_stop" => {
                let response = Json::obj(vec![
                    ("id", Json::Num(id as f64)),
                    ("ok", Json::Bool(true)),
                    ("result", Json::obj(Vec::new())),
                ]);
                self.write_frame(&write(&response))?;
            }
            _ => {
                let response = Json::obj(vec![
                    ("id", Json::Num(id as f64)),
                    ("ok", Json::Bool(false)),
                    ("code", Json::Str("not_found".to_string())),
                ]);
                self.write_frame(&write(&response))?;
            }
        }
        Ok(())
    }

    fn write_frame(&mut self, payload: &str) -> Result<(), String> {
        let bytes = payload.as_bytes();
        if bytes.len() > MAX_FRAME_BYTES {
            return Err("protocol".to_string());
        }
        let len = u32::try_from(bytes.len()).map_err(|_| "protocol".to_string())?;
        self.stream
            .write_all(&len.to_be_bytes())
            .and_then(|_| self.stream.write_all(bytes))
            .map_err(|_| "transport".to_string())
    }

    fn read_frame(&mut self) -> Result<String, String> {
        loop {
            if let Some(frame) = self.take_frame()? {
                return Ok(frame);
            }
            let need = self.frame_need()?;
            if need == 0 {
                return Err("protocol".to_string());
            }
            let mut chunk = vec![0u8; need];
            self.stream
                .read_exact(&mut chunk)
                .map_err(|_| "transport".to_string())?;
            self.rx_buf.extend_from_slice(&chunk);
        }
    }

    /// Call a host function (v1 or v2); returns the decoded result or the host
    /// error code ("denied_scope", "protocol", "transport", ...).
    pub fn call(&mut self, fn_name: &str, args: &Json) -> Result<Json, String> {
        self.stream
            .set_nonblocking(false)
            .map_err(|_| "transport".to_string())?;
        let id = self.next_id;
        self.next_id += 1;
        let request = Json::obj(vec![
            ("id", Json::Num(id as f64)),
            ("fn", Json::Str(fn_name.to_string())),
            ("args", args.clone()),
        ]);
        self.write_frame(&write(&request))?;
        loop {
            let payload = self.read_frame()?;
            let response = parse(&payload).map_err(|_| "protocol".to_string())?;
            if response.get("fn").and_then(Json::as_str) == Some("app_on_event") {
                let event_id = match response.get("id") {
                    Some(Json::Num(value)) if *value >= 0.0 => *value as u64,
                    _ => 0,
                };
                let args = response
                    .get("args")
                    .cloned()
                    .unwrap_or(Json::Obj(Default::default()));
                if self.events.len() == EVENT_QUEUE_CAP {
                    self.events.pop_front();
                }
                self.events.push_back(QueuedEvent { id: event_id, args });
                continue;
            }
            if response.get("id") != Some(&Json::Num(id as f64)) {
                return Err("protocol".to_string());
            }
            while let Some(event) = self.events.pop_front() {
                if let Some(handler) = self.event_handler.as_mut() {
                    handler(&event.args);
                }
                let ack = Json::obj(vec![("id", Json::Num(event.id as f64))]);
                self.write_frame(&write(&ack))?;
            }
            match response.get("ok").and_then(Json::as_bool) {
                Some(true) => {
                    return Ok(response.get("result").cloned().unwrap_or(Json::Obj(Default::default())))
                }
                Some(false) => {
                    return Err(response
                        .get("code")
                        .and_then(Json::as_str)
                        .unwrap_or("protocol")
                        .to_string())
                }
                None => return Err("protocol".to_string()),
            }
        }
    }
}
