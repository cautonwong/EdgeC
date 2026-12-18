#!/usr/bin/env node
import assert from "node:assert/strict";
import fs from "node:fs";
import net from "node:net";
import os from "node:os";
import path from "node:path";

import { AppSdk } from "./edge_app_sdk.mjs";

function encodeFrame(message) {
  const body = Buffer.from(JSON.stringify(message), "utf8");
  const prefix = Buffer.alloc(4);
  prefix.writeUInt32BE(body.length, 0);
  return Buffer.concat([prefix, body]);
}

async function main() {
  const socketPath = path.join(os.tmpdir(), `edge-sdk-events-${process.pid}.sock`);
  let hostError = null;
  let finishHost;
  const hostFinished = new Promise((resolve, reject) => {
    finishHost = { resolve, reject };
  });

  const server = net.createServer((socket) => {
    let buffer = Buffer.alloc(0);
    let phase = "request";
    let acks = 0;
    const handle = (frame) => {
      if (phase === "request") {
        assert.equal(frame.fn, "point_read");
        socket.write(
          encodeFrame({
            id: 101,
            fn: "app_on_event",
            args: { kind: "point_change", point: 7, payload: "first" },
          }),
        );
        socket.write(
          encodeFrame({
            id: 102,
            fn: "app_on_event",
            args: { kind: "tick", point: null, payload: "second" },
          }),
        );
        socket.write(
          encodeFrame({
            id: frame.id,
            ok: true,
            result: { value: { float: 2.5 }, quality: "good", source_ts: 9 },
          }),
        );
        phase = "acks";
      } else if (phase === "acks") {
        assert.equal(frame.id, acks === 0 ? 101 : 102);
        acks++;
        if (acks === 2) phase = "second";
      } else if (phase === "second") {
        assert.equal(frame.fn, "now");
        socket.write(
          encodeFrame({
            id: frame.id,
            ok: true,
            result: { now_ms: 123 },
          }),
        );
        phase = "done";
        finishHost.resolve();
      } else {
        throw new Error(`unexpected frame ${JSON.stringify(frame)}`);
      }
    };
    socket.on("data", (chunk) => {
      buffer = Buffer.concat([buffer, chunk]);
      while (buffer.length >= 4) {
        const size = buffer.readUInt32BE(0);
        if (buffer.length < 4 + size) return;
        const payload = buffer.subarray(4, 4 + size);
        buffer = buffer.subarray(4 + size);
        try {
          handle(JSON.parse(payload.toString("utf8")));
        } catch (err) {
          hostError = err;
          finishHost.reject(err);
        }
      }
    });
    socket.on("error", (err) => {
      hostError = err;
      finishHost.reject(err);
    });
  });

  await new Promise((resolve, reject) => {
    server.once("error", reject);
    server.listen(socketPath, resolve);
  });

  try {
    const sdk = await AppSdk.connect(socketPath);
    const events = [];
    sdk.setExports({ onEvent: (event) => events.push(event) });

    const sample = await sdk.pointRead(7);
    assert.deepEqual(sample, { value: 2.5, quality: "good", source_ts: 9 });
    assert.equal(await sdk.now(), 123);
    await Promise.race([
      hostFinished,
      new Promise((_, reject) =>
        setTimeout(() => reject(new Error("fake host did not finish")), 3000),
      ),
    ]);
    if (hostError) throw hostError;
    assert.deepEqual(events, [
      { kind: "point_change", point: 7, payload: "first" },
      { kind: "tick", point: null, payload: "second" },
    ]);
    sdk.close();
  } finally {
    await new Promise((resolve) => server.close(resolve));
    try {
      fs.unlinkSync(socketPath);
    } catch {
      // already removed
    }
  }
  console.log("PASS interleaved events (js)");
}

await main();
