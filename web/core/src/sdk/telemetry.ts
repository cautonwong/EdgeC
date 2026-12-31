/**
 * iEMS 遥测：只走真实 REST 数据面 `/api/v1/points/latest`（DataHub 进程内
 * point_store 的批量读取），不生成任何模拟/假数据。无数据时返回空值，由页面
 * 显式渲染空态。
 *
 * 句柄是 iEMS 产品本地稠密槽位（device 0）：tag 1003→2、4001→7、4003→9、
 * 8001→10。单位换算按 iEMS 点表：1003/8001 原始为 W，展示为 kW。
 */
import { request } from './http';

export const IEMS_POINT_HANDLES = {
  gridPower: 2,
  batterySoc: 7,
  batteryPower: 9,
  solarPower: 10,
  gridReactive: 14,
  gridApparent: 15,
} as const;

export interface LatestPointItem {
  handle: number;
  found: boolean;
  value?: number | boolean;
  quality?: number;
  flags?: number;
  stale?: boolean;
  server_ts_ns?: number;
}

export interface IemsTelemetry {
  soc: number | null;
  pvPowerKw: number | null;
  gridPowerKw: number | null;
  batteryPowerKw: number | null;
  loadPowerKw: number | null;
  updatedAt: string | null;
  stale: boolean;
  missing: string[];
  hasData: boolean;
}

export function emptyIemsTelemetry(): IemsTelemetry {
  return {
    soc: null,
    pvPowerKw: null,
    gridPowerKw: null,
    batteryPowerKw: null,
    loadPowerKw: null,
    updatedAt: null,
    stale: false,
    missing: ['soc', 'pvPowerKw', 'gridPowerKw', 'batteryPowerKw', 'loadPowerKw'],
    hasData: false,
  };
}

function numericValue(item: LatestPointItem | undefined): number | null {
  if (!item || !item.found) return null;
  if (typeof item.value === 'number' && Number.isFinite(item.value)) return item.value;
  if (typeof item.value === 'boolean') return item.value ? 1 : 0;
  return null;
}

export function mapIemsTelemetry(items: LatestPointItem[]): IemsTelemetry {
  const byHandle = new Map<number, LatestPointItem>();
  for (const item of items) byHandle.set(Number(item.handle), item);
  const missing: string[] = [];
  const at = (name: string, handle: number): number | null => {
    const value = numericValue(byHandle.get(handle));
    if (value === null) missing.push(name);
    return value;
  };
  const gridW = at('gridPowerKw', IEMS_POINT_HANDLES.gridPower);
  const pvW = at('pvPowerKw', IEMS_POINT_HANDLES.solarPower);
  const batteryKw = at('batteryPowerKw', IEMS_POINT_HANDLES.batteryPower);
  const soc = at('soc', IEMS_POINT_HANDLES.batterySoc);
  const gridKw = gridW === null ? null : gridW / 1000;
  const pvKw = pvW === null ? null : pvW / 1000;
  // 符号约定：4003 BATTERY_POWER 单位为 kW、正放电负充电
  // （targets/iems/app/iems_microgrid_coordinator.h p_battery_kw 正放电负充电；
  //  iems_app_observe.c 4003 scale=1.0 invert=false；iems_strategy_samples.h
  //  p_load = p_grid + p_pv + p_battery - p_ev）。此处与策略层同号；
  //  UI 无 EV 点位，故无 -p_ev 项。
  const loadKw = gridKw !== null && pvKw !== null && batteryKw !== null
    ? gridKw + pvKw + batteryKw
    : null;
  if (loadKw === null && !missing.includes('loadPowerKw')) missing.push('loadPowerKw');

  let maxTs: number | null = null;
  let stale = false;
  for (const handle of Object.values(IEMS_POINT_HANDLES)) {
    const item = byHandle.get(handle);
    if (!item || !item.found) continue;
    if (item.stale) stale = true;
    if (typeof item.server_ts_ns === 'number' && Number.isFinite(item.server_ts_ns)) {
      maxTs = maxTs === null ? item.server_ts_ns : Math.max(maxTs, item.server_ts_ns);
    }
  }
  const values = [soc, pvKw, gridKw, batteryKw, loadKw];
  return {
    soc,
    pvPowerKw: pvKw,
    gridPowerKw: gridKw,
    batteryPowerKw: batteryKw,
    loadPowerKw: loadKw,
    updatedAt: maxTs !== null ? new Date(maxTs / 1_000_000).toISOString() : null,
    stale,
    missing,
    hasData: values.some((value) => value !== null),
  };
}

export async function fetchIemsTelemetry(): Promise<IemsTelemetry> {
  const handles = Object.values(IEMS_POINT_HANDLES).join(',');
  const result = await request<{ items?: LatestPointItem[] }>(
    `/api/v1/points/latest?handles=${handles}`,
  );
  if (!result || !Array.isArray(result.items)) return emptyIemsTelemetry();
  return mapIemsTelemetry(result.items);
}

export interface TelemetryPoller {
  refresh: () => Promise<void>;
  stop: () => void;
}

/** Poll the real REST telemetry endpoint; consumers own explicit empty/error states. */
export function pollIemsTelemetry(
  onUpdate: (telemetry: IemsTelemetry) => void,
  onError: (message: string) => void,
  intervalMs = 2000,
): TelemetryPoller {
  let stopped = false;
  let timer: ReturnType<typeof setInterval> | null = null;
  async function refresh(): Promise<void> {
    if (stopped) return;
    try {
      const next = await fetchIemsTelemetry();
      if (!stopped) onUpdate(next);
    } catch (err) {
      if (!stopped) onError(err instanceof Error ? err.message : String(err));
    }
  }
  void refresh();
  if (intervalMs > 0) timer = setInterval(() => void refresh(), intervalMs);
  return {
    refresh,
    stop: () => {
      stopped = true;
      if (timer) {
        clearInterval(timer);
        timer = null;
      }
    },
  };
}
