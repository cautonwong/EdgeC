// lang-ts: TypeScript source for the script-profile .eapp seed.
// Packaging strips types with tools/ts_eapp_strip.py; the device receives only
// the deterministic stripped main.js inside a signed .eapp package.
//
// Domain logic: four-sample sliding-window average of voltage readings (the
// fake host returns 220.0, 221.0, 220.5, 222.5 -> average 221.0 V), bounded
// and published to app.lang-ts.value, then logged and reported healthy.

interface PointSample {
  readonly value: number;
  readonly quality: string;
  readonly source_ts: number;
}

interface ResolvedPoint {
  readonly handle: number;
  readonly access: string;
}

interface MovingAverage {
  push(sample: number): number;
  size(): number;
}

type WindowValues = number[];

class SlidingWindowAverage {
  private readonly capacity: number;
  private readonly window: WindowValues = [];

  constructor(capacity: number) {
    this.capacity = capacity;
  }

  public push(sample: number): number {
    if (this.window.length >= this.capacity) {
      this.window.shift();
    }
    this.window.push(sample);
    let sum: number = 0.0;
    for (const value of this.window) {
      sum += value;
    }
    return sum / this.window.length;
  }

  public size(): number {
    return this.window.length;
  }
}

function clamp<T extends number>(value: T, low: number, high: number): number {
  if (value < low) return low;
  if (value > high) return high;
  return value as number;
}

function run(): void {
  const readPoint: ResolvedPoint = edgeos.point_resolve("U_A") as ResolvedPoint;
  if (readPoint.access !== "read") {
    throw new Error("U_A is not readable");
  }
  const readHandle: number = readPoint.handle!;
  const publishPoint: ResolvedPoint =
    edgeos.point_resolve("app.lang-ts.value") as ResolvedPoint;
  if (publishPoint.access !== "publish") {
    throw new Error("app.lang-ts.value is not publishable");
  }
  const publishHandle: number = publishPoint.handle!;

  const average: SlidingWindowAverage = new SlidingWindowAverage(4);
  let smoothed: number = 0.0;
  for (let i: number = 0; i < 4; i++) {
    const sample: PointSample = edgeos.point_read(readHandle) as PointSample;
    smoothed = average.push(sample.value as number);
  }
  const bounded: number = clamp<number>(smoothed, 0.0, 300.0);
  edgeos.point_publish(publishHandle, bounded, "good", 0);
  edgeos.log(
    "info",
    `lang-ts published ${bounded.toFixed(1)} from ${average.size()} samples`,
  );
  edgeos.health_report("online", 0, null);
}

run();
