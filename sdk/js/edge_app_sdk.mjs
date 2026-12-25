import net from "node:net";

import {
  FN_LOG,
  FN_NOW,
  FN_POINT_PUBLISH,
  FN_POINT_READ,
  FN_POINT_RESOLVE,
  FN_POINT_SUBSCRIBE,
} from "./edge_app_abi.mjs";
import {
  FN_ACTION_ACK,
  FN_ALARM_CLEAR,
  FN_ALARM_RAISE,
  FN_COMMAND_ACK,
  FN_COMMAND_SUBMIT,
  FN_HEALTH_REPORT,
  FN_KV_DELETE,
  FN_KV_GET,
  FN_KV_SET,
  FN_POINT_HISTORY_QUERY,
  FN_POINT_LIST,
  FN_POINT_PUBLISH_BATCH,
  FN_POINT_READ_BATCH,
  FN_SECRET_GET,
  FN_STREAM_ACK,
  FN_STREAM_PULL,
} from "./edge_app_abi_v2.mjs";

export const ABI_VERSION = "1.0.0";

export class SdkError extends Error {
  constructor(code) {
    super(code);
    this.code = code;
  }
}

export function encodeValue(value) {
  if (typeof value === "boolean") return { boolean: value };
  if (typeof value === "number") {
    return Number.isInteger(value) ? { integer: value } : { float: value };
  }
  if (typeof value === "string") return { text: value };
  throw new TypeError(`unsupported point value: ${typeof value}`);
}

export function decodeValue(encoded) {
  for (const kind of ["float", "integer", "boolean", "text"]) {
    if (kind in encoded) return encoded[kind];
  }
  throw new SdkError("protocol");
}

export class AppSdk {
  constructor(socket) {
    this.socket = socket;
    this.nextId = 1;
    this.pending = new Map();
    this.exports = {};
    this.events = [];
    this.draining = false;
    this.buffer = Buffer.alloc(0);
    socket.on("data", (chunk) => this._onData(chunk));
    socket.on("error", (err) => this._fail(err));
    socket.on("close", () => this._fail(new SdkError("transport")));
  }

  static connect(path) {
    return new Promise((resolve, reject) => {
      const socket = net.connect(path, () => resolve(new AppSdk(socket)));
      socket.once("error", reject);
    });
  }

  close() {
    this.socket.end();
  }

  _fail(err) {
    for (const pending of this.pending.values()) pending.reject(err);
    this.pending.clear();
  }

  _onData(chunk) {
    this.buffer = Buffer.concat([this.buffer, chunk]);
    while (this.buffer.length >= 4) {
      const size = this.buffer.readUInt32BE(0);
      if (size === 0 || size > (1 << 20)) {
        this.buffer = Buffer.alloc(0);
        this._fail(new SdkError("protocol"));
        this.socket.destroy();
        return;
      }
      if (this.buffer.length < 4 + size) break;
      const payload = this.buffer.subarray(4, 4 + size);
      this.buffer = this.buffer.subarray(4 + size);

      let response;
      try {
        response = JSON.parse(payload.toString("utf8"));
      } catch {
        this._fail(new SdkError("protocol"));
        this._drainEvents();
        return;
      }
      // Host event ids and call ids are independent sequences; match by fn.
      if (response.fn === "app_on_event") {
        if (this.events.length === 16) this.events.shift();
        this.events.push(response);
        continue;
      }
      const pending = this.pending.get(response.id);
      if (!pending) continue;
      this.pending.delete(response.id);
      if (response.ok) pending.resolve(response.result ?? {});
      else pending.reject(new SdkError(response.code ?? "internal"));
    }
    this._drainEvents();
  }

  _sendAck(id) {
    if (this.socket.destroyed) return;
    const body = Buffer.from(JSON.stringify({ id }), "utf8");
    const prefix = Buffer.alloc(4);
    prefix.writeUInt32BE(body.length, 0);
    this.socket.write(Buffer.concat([prefix, body]));
  }

  async _drainEvents() {
    if (this.draining) return;
    this.draining = true;
    try {
      while (this.events.length > 0) {
        const event = this.events.shift();
        const result = this.exports.onEvent?.(event.args ?? {});
        this._sendAck(event.id);
        if (result && typeof result.then === "function") await result;
      }
    } catch (err) {
      this._fail(err);
    } finally {
      this.draining = false;
      if (this.events.length > 0) this._drainEvents();
    }
  }

  _call(fn, args) {
    const id = this.nextId++;
    const body = Buffer.from(JSON.stringify({ id, fn, args }), "utf8");
    const prefix = Buffer.alloc(4);
    prefix.writeUInt32BE(body.length, 0);
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.socket.write(Buffer.concat([prefix, body]));
    });
  }

  setExports({ init, onEvent, stop } = {}) {
    this.exports = { init, onEvent, stop };
  }

  async dispatch(request) {
    const { id = 0, fn, args = {} } = request;
    switch (fn) {
      case "hello":
        return { id, ok: true, result: { abi: ABI_VERSION } };
      case "app_init":
        this.exports.init?.();
        break;
      case "app_on_event":
        await this.exports.onEvent?.(args);
        break;
      case "app_stop":
        this.exports.stop?.();
        break;
      default:
        return { id, ok: false, code: "not_found" };
    }
    return { id, ok: true, result: {} };
  }

  async pointResolve(name) {
    const result = await this._call(FN_POINT_RESOLVE, { name });
    return { handle: result.handle, access: result.access };
  }

  async pointRead(handle) {
    const result = await this._call(FN_POINT_READ, { handle });
    return {
      value: decodeValue(result.value),
      quality: result.quality,
      source_ts: result.source_ts ?? 0,
    };
  }

  async pointSubscribe(handle, deadband = 0, minIntervalMs = 0, maxIntervalMs = 0) {
    const result = await this._call(FN_POINT_SUBSCRIBE, {
      handle,
      deadband,
      min_interval_ms: minIntervalMs,
      max_interval_ms: maxIntervalMs,
    });
    return result.subscription;
  }

  async pointPublish(handle, value, quality = "good", sourceTs = 0) {
    await this._call(FN_POINT_PUBLISH, {
      handle,
      sample: { value: encodeValue(value), quality, source_ts: sourceTs },
    });
  }

  async log(level, message) {
    await this._call(FN_LOG, { level, message });
  }

  async now() {
    return (await this._call(FN_NOW, {})).now_ms;
  }

  async call(fn, args) {
    return await this._call(fn, args);
  }

  // edgeos:app@2.0.0 host-v2 methods (additive over frozen v1).
  async pointPublishBatch(items) {
    return (await this._call(FN_POINT_PUBLISH_BATCH, { items })).count;
  }

  async healthReport(status, errorCount, detail = null) {
    await this._call(FN_HEALTH_REPORT, {
      status,
      error_count: errorCount,
      detail,
    });
  }

  async commandAck(ack) {
    await this._call(FN_COMMAND_ACK, { ack });
  }

  async commandSubmit(handle, value, reqId) {
    const result = await this._call(FN_COMMAND_SUBMIT, {
      handle,
      value: encodeValue(value),
      req_id: reqId,
    });
    return result.req_id;
  }

  async streamPull(afterCursor, limit) {
    const result = await this._call(FN_STREAM_PULL, {
      after_cursor: afterCursor,
      limit,
    });
    return result.records ?? [];
  }

  async streamAck(cursor) {
    await this._call(FN_STREAM_ACK, { cursor });
  }

  async secretGet(key) {
    return (await this._call(FN_SECRET_GET, { key })).value;
  }

  async alarmRaise(code, severity, detail) {
    await this._call(FN_ALARM_RAISE, { code, severity, detail });
  }

  async alarmClear(code) {
    await this._call(FN_ALARM_CLEAR, { code });
  }

  async pointHistoryQuery(handle, startMs, endMs, maxRows) {
    const result = await this._call(FN_POINT_HISTORY_QUERY, {
      handle,
      start_ms: startMs,
      end_ms: endMs,
      max_rows: maxRows,
    });
    return result.rows ?? [];
  }

  async actionAck(ack) {
    await this._call(FN_ACTION_ACK, { ack });
  }

  // v2.1 typed wrappers (point_read_batch / point_list / KV).
  async pointReadBatch(handles) {
    const result = await this._call(FN_POINT_READ_BATCH, { handles });
    return (result.items ?? []).map((item) => ({
      handle: item.handle,
      value: decodeValue(item.sample?.value ?? {}),
      quality: item.sample?.quality ?? "",
      source_ts: item.sample?.source_ts ?? 0,
    }));
  }

  async pointList(offset, limit) {
    const result = await this._call(FN_POINT_LIST, { offset, limit });
    return result.points ?? [];
  }

  async kvGet(key) {
    return (await this._call(FN_KV_GET, { key })).value;
  }

  async kvSet(key, value) {
    await this._call(FN_KV_SET, { key, value });
  }

  async kvDelete(key) {
    await this._call(FN_KV_DELETE, { key });
  }
}
