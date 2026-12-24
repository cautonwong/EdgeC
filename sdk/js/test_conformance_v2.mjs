#!/usr/bin/env node
import fs from "node:fs";
import net from "node:net";
import os from "node:os";
import path from "node:path";

import { AppSdk, SdkError, decodeValue } from "./edge_app_sdk.mjs";
import { ABI_VERSION } from "./edge_app_abi_v2.mjs";

function loadVectors() {
  const roots = [];
  if (process.env.EDGEC_SOURCE_DIR) roots.push(process.env.EDGEC_SOURCE_DIR);
  roots.push("", "../", "../../");
  for (const prefix of roots) {
    const file = path.join(prefix, "sdk/conformance/vectors_v2.json");
    if (fs.existsSync(file)) return JSON.parse(fs.readFileSync(file, "utf8"));
  }
  throw new Error("cannot find sdk/conformance/vectors_v2.json");
}

function deepEqual(a, b) {
  if (a === b) return true;
  if (typeof a !== typeof b || a === null || b === null) return false;
  if (Array.isArray(a) || Array.isArray(b)) {
    if (!Array.isArray(a) || !Array.isArray(b) || a.length !== b.length) return false;
    return a.every((value, index) => deepEqual(value, b[index]));
  }
  if (typeof a === "object") {
    const keys = Object.keys(a);
    if (keys.length !== Object.keys(b).length) return false;
    return keys.every((key) => Object.hasOwn(b, key) && deepEqual(a[key], b[key]));
  }
  return false;
}

function sendFrame(socket, message) {
  const body = Buffer.from(JSON.stringify(message), "utf8");
  const prefix = Buffer.alloc(4);
  prefix.writeUInt32BE(body.length, 0);
  socket.write(Buffer.concat([prefix, body]));
}

function listen(socketPath, steps, state) {
  return new Promise((resolve, reject) => {
    const server = net.createServer((socket) => {
      let buffer = Buffer.alloc(0);
      socket.on("data", (chunk) => {
        buffer = Buffer.concat([buffer, chunk]);
        while (buffer.length >= 4) {
          const size = buffer.readUInt32BE(0);
          if (buffer.length < 4 + size) return;
          const payload = buffer.subarray(4, 4 + size);
          buffer = buffer.subarray(4 + size);
          let request;
          try {
            request = JSON.parse(payload.toString("utf8"));
          } catch {
            state.error = new Error("request is not JSON");
            continue;
          }
          const step = steps[state.index];
          if (step === undefined) {
            state.error = new Error(`unexpected extra request ${request.fn}`);
            sendFrame(socket, { id: request.id, ok: false, code: "internal" });
            continue;
          }
          if (request.fn !== step.fn) {
            state.error = new Error(
              `step ${state.index} fn got ${request.fn} want ${step.fn}`,
            );
          } else if (!deepEqual(request.args, step.args)) {
            state.error = new Error(
              `step ${state.index} ${step.fn} args got ${JSON.stringify(request.args)} want ${JSON.stringify(step.args)}`,
            );
          }
          const response = { id: request.id };
          if (step.expect.ok) {
            response.ok = true;
            response.result = step.expect.result;
          } else {
            response.ok = false;
            response.code = step.expect.code;
          }
          sendFrame(socket, response);
          state.index++;
        }
      });
      socket.on("error", (err) => {
        state.error ??= err;
      });
    });
    server.once("error", reject);
    server.listen(socketPath, () => resolve(server));
  });
}

async function callTyped(sdk, step) {
  const { fn, args } = step;
  switch (fn) {
    case "point_publish_batch":
      return { count: await sdk.pointPublishBatch(args.items) };
    case "health_report":
      await sdk.healthReport(args.status, args.error_count, args.detail ?? null);
      return {};
    case "command_ack":
      await sdk.commandAck(args.ack);
      return {};
    case "command_submit":
      return {
        req_id: await sdk.commandSubmit(
          args.handle,
          decodeValue(args.value),
          args.req_id,
        ),
      };
    case "stream_pull":
      return { records: await sdk.streamPull(args.after_cursor, args.limit) };
    case "stream_ack":
      await sdk.streamAck(args.cursor);
      return {};
    case "secret_get":
      return { value: await sdk.secretGet(args.key) };
    case "alarm_raise":
      await sdk.alarmRaise(args.code, args.severity, args.detail);
      return {};
    case "alarm_clear":
      await sdk.alarmClear(args.code);
      return {};
    case "point_history_query":
      return {
        rows: await sdk.pointHistoryQuery(
          args.handle,
          args.start_ms,
          args.end_ms,
          args.max_rows,
        ),
      };
    case "action_ack":
      await sdk.actionAck(args.ack);
      return {};
    default:
      throw new Error(`unknown typed v2 function ${fn}`);
  }
}

async function runVector(vector, socketPath) {
  const state = { index: 0, error: null };
  const server = await listen(socketPath, vector.steps, state);
  const sdk = await AppSdk.connect(socketPath);
  try {
    for (let index = 0; index < vector.steps.length; index++) {
      const step = vector.steps[index];
      const expect = step.expect;
      if (expect.ok) {
        const result = await callTyped(sdk, step);
        if (!deepEqual(result, expect.result)) {
          throw new Error(
            `step ${index} ${step.fn} result got ${JSON.stringify(result)} want ${JSON.stringify(expect.result)}`,
          );
        }
      } else {
        try {
          await callTyped(sdk, step);
          throw new Error(`step ${index} ${step.fn} expected ${expect.code}`);
        } catch (err) {
          if (!(err instanceof SdkError) || err.code !== expect.code) {
            throw new Error(
              `step ${index} ${step.fn} code got ${err.code ?? err.message} want ${expect.code}`,
            );
          }
        }
      }
    }
  } finally {
    if (state.error) throw state.error;
    sdk.close();
    server.close();
  }
}

async function main() {
  if (ABI_VERSION !== "2.0.0") throw new Error(`unexpected ABI ${ABI_VERSION}`);
  const vectors = loadVectors().vectors;
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "edge-sdk-v2-"));
  fs.chmodSync(dir, 0o700);
  let passed = 0;
  for (const vector of vectors) {
    const socketPath = path.join(dir, `${vector.name}.sock`);
    try {
      await runVector(vector, socketPath);
      passed++;
      console.log(`PASS v2 ${vector.name}`);
    } catch (err) {
      console.log(`FAIL v2 ${vector.name}: ${err.message}`);
    }
  }
  fs.rmSync(dir, { recursive: true, force: true });
  console.log(`sdk v2 conformance (js): ${passed}/${vectors.length} vectors passed`);
  process.exit(passed === vectors.length ? 0 : 1);
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
