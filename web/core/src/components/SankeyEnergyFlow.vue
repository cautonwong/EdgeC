<script setup lang="ts">
/**
 * 动态能流：数据来自真实 REST 遥测（iEMS point_store 批量读取）。
 * 无数据时显式渲染空态；不生成模拟波形的假数据。
 */
import { computed } from 'vue';
import { useIemsTelemetry } from '../app/composables/useIemsTelemetry';

const { telemetry, loading, error } = useIemsTelemetry(2000);

const hasData = computed(() => telemetry.value.hasData);
const pvPower = computed(() => telemetry.value.pvPowerKw ?? 0);
const gridPower = computed(() => telemetry.value.gridPowerKw ?? 0);
const essPower = computed(() => telemetry.value.batteryPowerKw ?? 0);
const essSoc = computed(() => telemetry.value.soc ?? 0);
const loadPower = computed(() => telemetry.value.loadPowerKw ?? 0);
const evPower = computed(() => 0); // iEMS 点位模型暂未提供 EV 功率遥测

function kwText(value: number | null, digits = 1): string {
  return value === null || !Number.isFinite(value) ? '—' : value.toFixed(digits);
}

function getStrokeWidth(kw: number): number {
  return Math.min(10, Math.max(3, kw / 15));
}

function getSpeed(kw: number): string {
  const duration = Math.max(0.6, 3.5 - (kw / 40));
  return `${duration.toFixed(2)}s`;
}
</script>

<template>
  <div class="bg-slate-900/90 rounded-3xl p-6 lg:p-8 shadow-2xl border border-slate-800/90 relative overflow-hidden backdrop-blur-md flex flex-col">
    <!-- Header -->
    <div class="flex flex-col sm:flex-row justify-between items-start sm:items-center gap-4 mb-6 z-10">
      <div class="flex items-center gap-3">
        <div class="p-2.5 rounded-2xl bg-blue-500/10 border border-blue-500/20 text-blue-400">
          <span class="text-xl">⚡</span>
        </div>
        <div>
          <h2 class="text-xl font-black tracking-tight">
            动态能流
          </h2>
          <p class="text-xs text-slate-400">
            源-网-荷-储-车 五节点微网拓扑 · 实时遥测
          </p>
        </div>
      </div>

      <div class="flex items-center gap-2 text-xs font-mono text-slate-400">
        <span v-if="telemetry.updatedAt">更新：{{ telemetry.updatedAt }}</span>
        <span v-if="telemetry.stale" class="text-amber-400">数据已过期</span>
      </div>
    </div>

    <div v-if="error" class="mb-4 rounded-xl border border-rose-500/30 bg-rose-500/10 p-4 text-sm text-rose-300" data-testid="energy-flow-error">
      读取遥测失败：{{ error }}
    </div>
    <div v-else-if="loading && !hasData" class="py-16 text-center text-sm text-slate-400" data-testid="energy-flow-loading">
      正在读取遥测…
    </div>
    <div v-else-if="!hasData" class="py-16 text-center text-sm text-slate-400" data-testid="energy-flow-empty">
      暂无遥测数据：设备尚未上报 iEMS 实时点位（/api/v1/points/latest）。
    </div>

    <!-- SVG Sankey Canvas -->
    <div v-if="hasData" class="relative w-full h-[420px] flex items-center justify-center">
      <svg role="img" aria-label="数据图表"
        viewBox="0 0 900 420"
        class="w-full h-full preserve-3d"
        preserveAspectRatio="xMidYMid meet"
      >
        <defs>
          <!-- Flow Line Gradients -->
          <linearGradient id="grad-pv" x1="0%" y1="0%" x2="100%" y2="0%">
            <stop offset="0%" stop-color="var(--chart-1)" stop-opacity="0.8" />
            <stop offset="100%" stop-color="var(--chart-1)" stop-opacity="0.9" />
          </linearGradient>
          <linearGradient id="grad-grid" x1="0%" y1="0%" x2="100%" y2="0%">
            <stop offset="0%" stop-color="var(--chart-4)" stop-opacity="0.8" />
            <stop offset="100%" stop-color="var(--chart-4)" stop-opacity="0.9" />
          </linearGradient>
          <linearGradient id="grad-ess" x1="0%" y1="0%" x2="100%" y2="0%">
            <stop offset="0%" stop-color="var(--chart-3)" stop-opacity="0.8" />
            <stop offset="100%" stop-color="var(--chart-3)" stop-opacity="0.9" />
          </linearGradient>
          <linearGradient id="grad-load" x1="0%" y1="0%" x2="100%" y2="0%">
            <stop offset="0%" stop-color="var(--chart-6)" stop-opacity="0.8" />
            <stop offset="100%" stop-color="var(--chart-6)" stop-opacity="0.9" />
          </linearGradient>
          <linearGradient id="grad-ev" x1="0%" y1="0%" x2="100%" y2="0%">
            <stop offset="0%" stop-color="var(--chart-4)" stop-opacity="0.8" />
            <stop offset="100%" stop-color="var(--chart-4)" stop-opacity="0.9" />
          </linearGradient>

          <!-- Glow Filter -->
          <filter id="glow" x="-20%" y="-20%" width="140%" height="140%">
            <feGaussianBlur stdDeviation="3" result="blur" />
            <feComposite in="SourceGraphic" in2="blur" operator="over" />
          </filter>
        </defs>

        <!-- Static Background Guideline Tracks -->
        <g stroke="var(--border-default)" stroke-width="6" fill="none" stroke-linecap="round">
          <!-- Solar PV -> Bus (Left-Top -> Center) -->
          <path d="M 170 100 C 310 100, 340 210, 450 210" />
          <!-- Grid -> Bus (Left-Mid -> Center) -->
          <path d="M 170 210 L 450 210" />
          <!-- ESS -> Bus (Left-Bottom -> Center) -->
          <path d="M 170 320 C 310 320, 340 210, 450 210" />
          <!-- Bus -> Load (Center -> Right-Top) -->
          <path d="M 450 210 C 560 210, 590 120, 730 120" />
          <!-- Bus -> EV Charger (Center -> Right-Bottom) -->
          <path d="M 450 210 C 560 210, 590 300, 730 300" />
        </g>

        <!-- Dynamic Animated Flow Streams -->
        <g fill="none" stroke-linecap="round">
          <!-- Solar PV Flow Stream -->
          <path
            v-if="pvPower > 0.1"
            d="M 170 100 C 310 100, 340 210, 450 210"
            stroke="url(#grad-pv)"
            :stroke-width="getStrokeWidth(pvPower)"
            class="flow-stream flow-forward"
            :style="{ animationDuration: getSpeed(pvPower) }"
            filter="url(#glow)"
          />

          <!-- Grid Flow Stream (Bidirectional) -->
          <path
            v-if="Math.abs(gridPower) > 0.1"
            d="M 170 210 L 450 210"
            stroke="url(#grad-grid)"
            :stroke-width="getStrokeWidth(Math.abs(gridPower))"
            :class="['flow-stream', gridPower >= 0 ? 'flow-forward' : 'flow-reverse']"
            :style="{ animationDuration: getSpeed(Math.abs(gridPower)) }"
            filter="url(#glow)"
          />

          <!-- ESS Battery Flow Stream (Bidirectional) -->
          <path
            v-if="Math.abs(essPower) > 0.1"
            d="M 170 320 C 310 320, 340 210, 450 210"
            stroke="url(#grad-ess)"
            :stroke-width="getStrokeWidth(Math.abs(essPower))"
            :class="['flow-stream', essPower >= 0 ? 'flow-forward' : 'flow-reverse']"
            :style="{ animationDuration: getSpeed(Math.abs(essPower)) }"
            filter="url(#glow)"
          />

          <!-- Facility Load Stream -->
          <path
            v-if="loadPower > 0.1"
            d="M 450 210 C 560 210, 590 120, 730 120"
            stroke="url(#grad-load)"
            :stroke-width="getStrokeWidth(loadPower)"
            class="flow-stream flow-forward"
            :style="{ animationDuration: getSpeed(loadPower) }"
            filter="url(#glow)"
          />

          <!-- EV Charger Stream -->
          <path
            v-if="evPower > 0.1"
            d="M 450 210 C 560 210, 590 300, 730 300"
            stroke="url(#grad-ev)"
            :stroke-width="getStrokeWidth(evPower)"
            class="flow-stream flow-forward"
            :style="{ animationDuration: getSpeed(evPower) }"
            filter="url(#glow)"
          />
        </g>

        <!-- Node 1: Solar PV (Left-Top) -->
        <g transform="translate(70, 60)" class="cursor-pointer">
          <rect width="100" height="80" rx="16" fill="var(--bg-surface)" stroke="var(--chart-1)" stroke-width="2" />
          <text x="50" y="28" text-anchor="middle" fill="var(--chart-1)" font-family="Edge Sans, sans-serif" font-weight="600" font-size="12">光伏</text>
          <text x="50" y="52" text-anchor="middle" fill="var(--text-primary)" font-family="Edge Mono, Edge Sans, monospace" font-weight="600" font-size="16">{{ kwText(telemetry.pvPowerKw) }}</text>
          <text x="50" y="68" text-anchor="middle" fill="var(--chart-1)" font-family="Edge Mono, Edge Sans, monospace" font-weight="bold" font-size="12">kW</text>
        </g>

        <!-- Node 2: Utility Grid (Left-Mid) -->
        <g transform="translate(70, 170)" class="cursor-pointer">
          <rect width="100" height="80" rx="16" fill="var(--bg-surface)" stroke="var(--chart-4)" stroke-width="2" />
          <text x="50" y="28" text-anchor="middle" fill="var(--chart-4)" font-family="Edge Sans, sans-serif" font-weight="600" font-size="12">电网</text>
          <text x="50" y="52" text-anchor="middle" fill="var(--text-primary)" font-family="Edge Mono, Edge Sans, monospace" font-weight="600" font-size="16">{{ telemetry.gridPowerKw === null ? '—' : (gridPower >= 0 ? '+' : '') + kwText(telemetry.gridPowerKw) }}</text>
          <text x="50" y="68" text-anchor="middle" fill="var(--chart-4)" font-family="Edge Mono, Edge Sans, monospace" font-weight="bold" font-size="12">{{ gridPower >= 0 ? '购电' : '售电' }}</text>
        </g>

        <!-- Node 3: ESS BESS (Left-Bottom) -->
        <g transform="translate(70, 280)" class="cursor-pointer">
          <rect width="100" height="80" rx="16" fill="var(--bg-surface)" stroke="var(--chart-3)" stroke-width="2" />
          <text x="50" y="26" text-anchor="middle" fill="var(--chart-3)" font-family="Edge Sans, sans-serif" font-weight="600" font-size="12">储能</text>
          <text x="50" y="48" text-anchor="middle" fill="var(--text-primary)" font-family="Edge Mono, Edge Sans, monospace" font-weight="600" font-size="15">{{ kwText(telemetry.batteryPowerKw) }} kW</text>
          <text x="50" y="66" text-anchor="middle" fill="var(--chart-3)" font-family="Edge Mono, Edge Sans, monospace" font-weight="bold" font-size="12">SOC {{ telemetry.soc === null ? '—' : essSoc.toFixed(0) }}%</text>
        </g>

        <!-- Node 4: Central Microgrid Bus (Center) -->
        <g transform="translate(390, 160)">
          <rect width="120" height="100" rx="20" fill="var(--bg-surface)" stroke="var(--chart-1)" stroke-width="2.5" filter="url(#glow)" />
          <circle cx="60" cy="22" r="4" fill="var(--chart-1)" />
          <text x="60" y="38" text-anchor="middle" fill="var(--chart-1)" font-family="Edge Sans, sans-serif" font-weight="600" font-size="12">母线</text>
          <text x="60" y="64" text-anchor="middle" fill="var(--text-primary)" font-family="Edge Mono, Edge Sans, monospace" font-weight="600" font-size="18">{{ kwText(telemetry.loadPowerKw) }}</text>
          <text x="60" y="82" text-anchor="middle" fill="var(--text-secondary)" font-family="Edge Mono, Edge Sans, monospace" font-size="12">380V / 50.00Hz</text>
        </g>

        <!-- Node 5: Facility Load (Right-Top) -->
        <g transform="translate(730, 80)" class="cursor-pointer">
          <rect width="100" height="80" rx="16" fill="var(--bg-surface)" stroke="var(--chart-6)" stroke-width="2" />
          <text x="50" y="28" text-anchor="middle" fill="var(--chart-6)" font-family="Edge Sans, sans-serif" font-weight="600" font-size="12">负荷</text>
          <text x="50" y="52" text-anchor="middle" fill="var(--text-primary)" font-family="Edge Mono, Edge Sans, monospace" font-weight="600" font-size="16">{{ kwText(telemetry.loadPowerKw) }}</text>
          <text x="50" y="68" text-anchor="middle" fill="var(--chart-6)" font-family="Edge Mono, Edge Sans, monospace" font-weight="bold" font-size="12">kW</text>
        </g>

        <!-- Node 6: EV Fast Charger (Right-Bottom) -->
        <g transform="translate(730, 260)" class="cursor-pointer">
          <rect width="100" height="80" rx="16" fill="var(--bg-surface)" stroke="var(--chart-4)" stroke-width="2" />
          <text x="50" y="28" text-anchor="middle" fill="var(--chart-4)" font-family="Edge Sans, sans-serif" font-weight="600" font-size="12">充电桩</text>
          <text x="50" y="52" text-anchor="middle" fill="var(--text-primary)" font-family="Edge Mono, Edge Sans, monospace" font-weight="600" font-size="16">—</text>
          <text x="50" y="68" text-anchor="middle" fill="var(--chart-4)" font-family="Edge Mono, Edge Sans, monospace" font-weight="bold" font-size="12">未接入遥测</text>
        </g>
      </svg>
    </div>

    <!-- Microgrid Power Balance Balance Sheet Bar -->
    <div v-if="hasData" class="mt-4 pt-4 border-t border-slate-800 flex flex-wrap justify-between items-center text-xs font-mono text-slate-400">
      <div class="flex items-center gap-6">
        <span>发电：<strong class="text-blue-400">{{ kwText(telemetry.pvPowerKw) }} kW</strong></span>
        <span>储能：<strong class="text-emerald-400">{{ kwText(telemetry.batteryPowerKw) }} kW</strong></span>
        <span>电网：<strong class="text-purple-400">{{ kwText(telemetry.gridPowerKw) }} kW</strong></span>
        <span>用电：<strong class="text-amber-400">{{ kwText(telemetry.loadPowerKw) }} kW</strong></span>
      </div>
      <div class="text-xs text-slate-500">
        功率缺额：<strong class="text-slate-200">{{ telemetry.loadPowerKw === null || telemetry.pvPowerKw === null || telemetry.gridPowerKw === null || telemetry.batteryPowerKw === null ? '—' : Math.abs((pvPower + gridPower + essPower) - loadPower).toFixed(2) }} kW</strong>
      </div>
    </div>
  </div>
</template>

<style scoped>
/* GPU hardware-accelerated flow animations */
.flow-stream {
  stroke-dasharray: 10 8;
  will-change: stroke-dashoffset;
}

.flow-forward {
  animation: flowForward linear infinite;
}

.flow-reverse {
  animation: flowReverse linear infinite;
}

@keyframes flowForward {
  from {
    stroke-dashoffset: 36;
  }
  to {
    stroke-dashoffset: 0;
  }
}

@keyframes flowReverse {
  from {
    stroke-dashoffset: 0;
  }
  to {
    stroke-dashoffset: 36;
  }
}
</style>
