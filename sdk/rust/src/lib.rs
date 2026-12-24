//! Thin std-only client for the EdgeC edgeos:app@2.0.0 wire protocol.
pub mod abi_v2;
pub mod json;

use std::collections::VecDeque;
use std::io::{Read, Write};
use std::os::unix::net::UnixStream;

use json::{parse, write, Json};

const EVENT_QUEUE_CAP: usize = 16;

struct QueuedEvent {
    id: u64,
    args: Json,
}

pub struct Client {
    stream: UnixStream,
    next_id: u64,
    event_handler: Option<Box<dyn FnMut(&Json)>>,
    events: VecDeque<QueuedEvent>,
}

impl Client {
    pub fn new(stream: UnixStream) -> Client {
        Client { stream, next_id: 1, event_handler: None, events: VecDeque::new() }
    }

    /// Install the app's app_on_event consumer. The handler receives the event
    /// `args` object; events are dispatched and ACKed while `call()` waits.
    pub fn set_event_handler<F: FnMut(&Json) + 'static>(&mut self, handler: F) {
        self.event_handler = Some(Box::new(handler));
    }

    pub fn into_inner(self) -> UnixStream {
        self.stream
    }

    fn write_frame(&mut self, payload: &str) -> Result<(), String> {
        let bytes = payload.as_bytes();
        let len = u32::try_from(bytes.len()).map_err(|_| "frame too large".to_string())?;
        self.stream
            .write_all(&len.to_be_bytes())
            .and_then(|_| self.stream.write_all(bytes))
            .map_err(|_| "transport".to_string())
    }

    fn read_frame(&mut self) -> Result<String, String> {
        let mut header = [0u8; 4];
        self.stream
            .read_exact(&mut header)
            .map_err(|_| "transport".to_string())?;
        let len = u32::from_be_bytes(header) as usize;
        if len > (1 << 20) {
            return Err("protocol".to_string());
        }
        let mut payload = vec![0u8; len];
        self.stream
            .read_exact(&mut payload)
            .map_err(|_| "transport".to_string())?;
        String::from_utf8(payload).map_err(|_| "protocol".to_string())
    }

    /// Call a host function (v1 or v2); returns the decoded result or the host
    /// error code ("denied_scope", "protocol", "transport", ...).
    pub fn call(&mut self, fn_name: &str, args: &Json) -> Result<Json, String> {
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
