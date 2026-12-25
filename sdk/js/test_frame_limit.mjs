#!/usr/bin/env node
import assert from "node:assert/strict";
import fs from "node:fs";
import net from "node:net";
import os from "node:os";
import path from "node:path";

import { AppSdk, SdkError } from "./edge_app_sdk.mjs";

async function checkSize(size) {
  const socketPath = path.join(
    os.tmpdir(),
    `edge-sdk-frame-limit-${process.pid}-${size}.sock`,
  );
  let serverSocket = null;
  const server = net.createServer((socket) => {
    serverSocket = socket;
    socket.once("data", () => {
      const header = Buffer.alloc(4);
      header.writeUInt32BE(size, 0);
      socket.write(header);
    });
  });
  await new Promise((resolve, reject) => {
    server.once("error", reject);
    server.listen(socketPath, resolve);
  });
  try {
    const sdk = await AppSdk.connect(socketPath);
    await assert.rejects(
      sdk.now(),
      (err) => err instanceof SdkError && err.code === "protocol",
    );
    sdk.close();
  } finally {
    if (serverSocket) serverSocket.destroy();
    await new Promise((resolve) => server.close(resolve));
    try {
      fs.unlinkSync(socketPath);
    } catch {
      // already removed
    }
  }
}

await checkSize(0);
await checkSize((1 << 20) + 1);
console.log("PASS frame limits (js)");
