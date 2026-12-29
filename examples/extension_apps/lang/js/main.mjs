#!/usr/bin/env node
// lang-js: minimal JS .eapp sample (ABI v2).
// One-shot smoke app: hello -> resolve -> read -> publish(read+1.0) -> log.
// CI runs it against the fake host in catalog/eapp_harness.py.
// The JS SDK dispatches app_on_event itself but leaves hello to the app,
// so the hello frame is read and acked before constructing AppSdk.
import net from "node:net";

import { AppSdk } from "../../../../sdk/js/edge_app_sdk.mjs";

function readHello(socket) {
  return new Promise((resolve, reject) => {
    let buffer = Buffer.alloc(0);
    const onData = (chunk) => {
      buffer = Buffer.concat([buffer, chunk]);
      if (buffer.length < 4) return;
      const size = buffer.readUInt32BE(0);
      if (buffer.length < 4 + size) return;
      socket.off("data", onData);
      const request = JSON.parse(buffer.subarray(4, 4 + size).toString("utf8"));
      if (request.fn !== "hello") {
        reject(new Error(`expected hello, got ${request.fn}`));
        return;
      }
      const body = Buffer.from(
        JSON.stringify({ id: request.id, ok: true, result: { abi: "1.0.0" } }),
        "utf8",
      );
      const prefix = Buffer.alloc(4);
      prefix.writeUInt32BE(body.length, 0);
      socket.write(Buffer.concat([prefix, body]));
      resolve();
    };
    socket.on("data", onData);
    socket.once("error", reject);
  });
}

async function main() {
  let fd = 3;
  const args = process.argv.slice(2);
  for (let i = 0; i + 1 < args.length; i++) {
    if (args[i] === "--fd") fd = Number(args[i + 1]);
  }
  const socket = new net.Socket({ fd });
  await readHello(socket);
  const sdk = new AppSdk(socket);
  const { handle } = await sdk.pointResolve("app.lang-js.value");
  if (handle !== 7) throw new Error(`handle ${handle} != 7`);
  const sample = await sdk.pointRead(handle);
  if (sample.value !== 220.5 || sample.quality !== "good") {
    throw new Error(`read ${JSON.stringify(sample)}`);
  }
  await sdk.pointPublish(handle, sample.value + 1.0);
  await sdk.log("info", "lang-js published 221.5");
  sdk.close();
}

main().catch((err) => {
  console.error(`lang-js: ${err.message}`);
  process.exit(1);
});
