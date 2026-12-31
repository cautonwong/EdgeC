<template>
  <div class="bg-slate-900/90 rounded-3xl p-6 lg:p-8 shadow-2xl border border-slate-800/90 relative overflow-hidden backdrop-blur-md flex flex-col">
    <!-- Header -->
    <div class="flex flex-col sm:flex-row justify-between items-start sm:items-center gap-4 mb-6 z-10">
      <div class="flex items-center gap-3">
        <div class="p-2.5 rounded-2xl bg-sky-500/10 border border-sky-500/20 text-sky-400">
          <span class="text-xl">📉</span>
        </div>
        <div>
          <h2 class="text-xl font-black text-white tracking-tight font-mono flex items-center gap-2">
            DEMAND <span class="text-sky-500 font-sans">削峰</span>
          </h2>
          <p class="text-xs font-mono text-slate-400">
            15 分钟滚动需量保护与 500kVA 变压器红线监视
          </p>
        </div>
      </div>

      <div class="flex items-center gap-2">
        <span
          :class="[
            'inline-flex items-center gap-1.5 px-3 py-1 rounded-full text-xs font-mono font-bold border',
            isPeakShavingActive ? 'bg-amber-500/10 border-amber-500/20 text-amber-400 animate-pulse' : 'bg-emerald-500/10 border-emerald-500/20 text-emerald-400'
          ]"
        >
          <span class="w-2 h-2 rounded-full" :class="isPeakShavingActive ? 'bg-amber-400' : 'bg-emerald-400'"></span>
          <span>{{ isPeakShavingActive ? 'SHAVING ACTIVE (+65kW ESS)' : 'DEMAND NORMAL' }}</span>
        </span>
        <span class="px-3 py-1 bg-slate-800 text-slate-300 border border-slate-700 rounded-xl text-xs font-mono font-bold">
          窗口：15min MTT
        </span>
      </div>
    </div>

    <div v-if="error" class="rounded-xl border border-rose-500/30 bg-rose-500/10 p-4 text-sm text-rose-300" data-testid="demand-error">
      读取遥测失败：{{ error }}
    </div>
    <div v-else-if="loading && !hasData" class="py-10 text-center text-sm text-slate-400">正在读取遥测…</div>
    <div v-else-if="!hasData" class="py-10 text-center text-sm text-slate-400" data-testid="demand-empty">
      暂无遥测数据：尚无负荷功率可用于滚动需量。
    </div>

    <template v-if="hasData">
      <!-- Transformer Load Progress Bar & Redline Visualizer -->
      <div class="space-y-4 mb-6">
        <div class="flex justify-between items-end text-xs font-mono">
          <div>
            <div class="text-slate-400 text-xs font-bold">15 分钟滚动需量</div>
            <div class="text-2xl font-black text-white font-mono mt-0.5">
              {{ rollingDemand.toFixed(1) }} <span class="text-xs text-slate-400">kW</span>
            </div>
          </div>
          <div class="text-right">
            <div class="text-slate-400 text-xs font-bold">变压器负载率</div>
            <div
              :class="[
                'text-2xl font-black font-mono mt-0.5',
                loadRate > 85 ? 'text-rose-400' : (loadRate > 75 ? 'text-amber-400' : 'text-emerald-400')
              ]"
            >
              {{ loadRate.toFixed(1) }}%
            </div>
          </div>
        </div>

        <!-- Linear Multi-Zone Gauge Bar -->
        <div class="relative w-full h-7 bg-slate-950 rounded-xl overflow-hidden border border-slate-800 p-1 flex items-center">
          <!-- Safe Zone (0 - 350kW: 70%) -->
          <div class="absolute left-0 top-0 bottom-0 w-[70%] bg-emerald-500/10 border-r border-emerald-500/20"></div>
          <!-- Warning Zone (350 - 400kW: 70% - 80%) -->
          <div class="absolute left-[70%] top-0 bottom-0 w-[10%] bg-amber-500/10 border-r border-amber-500/20"></div>
          <!-- Critical Zone (400 - 500kW: 80% - 100%) -->
          <div class="absolute left-[80%] top-0 bottom-0 w-[20%] bg-rose-500/10"></div>

          <!-- 400kW Redline Target Marker -->
          <div class="absolute left-[80%] top-0 bottom-0 w-0.5 bg-rose-500 shadow-[0_0_6px_var(--color-danger)] z-10">
            <span class="absolute -top-6 -translate-x-1/2 bg-rose-950/80 border border-rose-500/40 text-rose-300 text-xs font-mono px-1 rounded">
              限值：400kW
            </span>
          </div>

          <!-- Active Load Level Bar -->
          <div
            class="h-full rounded-lg transition duration-500 relative z-0 flex items-center justify-end pr-2"
            :style="{
              width: `${Math.min(100, (rollingDemand / 500) * 100)}%`,
              backgroundColor: loadRate > 80 ? 'var(--color-warning)' : 'var(--chart-3)'
            }"
          >
            <span class="w-1.5 h-1.5 rounded-full bg-white"></span>
          </div>
        </div>

        <!-- Scale Markers -->
        <div class="flex justify-between text-xs font-mono text-slate-500 px-1">
          <span>0 kW</span>
          <span>250 kW（50%）</span>
          <span class="text-rose-400 font-bold">400 kW（80% 红线）</span>
          <span>500 kVA（上限）</span>
        </div>
      </div>

      <!-- Mini History 15-min Intervals Histogram -->
      <div class="bg-slate-950/60 border border-slate-800 p-4 rounded-2xl">
        <div class="text-xs font-mono text-slate-400 font-bold mb-3 flex justify-between items-center">
          <span>今日 15 分钟需量历史（峰值区间）</span>
          <span class="text-emerald-400">{{ historyDemand.length }} 个采样</span>
        </div>

        <div v-if="historyDemand.length === 0" class="py-6 text-center text-xs font-mono text-slate-500">
          暂无历史采样
        </div>
        <div v-else class="h-16 flex items-end gap-1.5 w-full">
          <div
            v-for="(val, idx) in historyDemand"
            :key="idx"
            class="flex-1 bg-slate-800 hover:bg-sky-500 rounded-t transition group relative cursor-pointer"
            :style="{
              height: `${Math.max(4, (val / 500) * 100)}%`,
              backgroundColor: val > 390 ? 'var(--color-warning)' : (val > 350 ? 'var(--chart-1)' : 'var(--border-default)')
            }"
          >
            <!-- Tooltip -->
            <div class="opacity-0 group-hover:opacity-100 transition-opacity absolute -top-7 left-1/2 -translate-x-1/2 bg-slate-900 border border-slate-700 px-1.5 py-0.5 rounded text-xs font-mono text-white whitespace-nowrap z-20 pointer-events-none">
              {{ val.toFixed(1) }}kW
            </div>
          </div>
        </div>
      </div>
    </template>
  </div>
</template>

<script setup lang="ts">
import { computed, ref, watch } from 'vue';
import { useIemsTelemetry } from '../app/composables/useIemsTelemetry';

const { telemetry, loading, error } = useIemsTelemetry(2000);

const transformerCapacity = 500.0; // kVA, configuration
const peakLimit = 400.0; // kW (80% redline), configuration
const hasData = computed(() => telemetry.value.loadPowerKw !== null);
const rollingDemand = computed(() => telemetry.value.loadPowerKw ?? 0);
const loadRate = computed(() => (rollingDemand.value / transformerCapacity) * 100);
const isPeakShavingActive = computed(
  () => hasData.value && rollingDemand.value >= (peakLimit - 25),
);

// 真实遥测采样缓冲；无数据时为空数组，页面显示空态。
const historyDemand = ref<number[]>([]);
watch(
  () => telemetry.value,
  (next) => {
    if (next.loadPowerKw === null) return;
    historyDemand.value = [...historyDemand.value, next.loadPowerKw].slice(-16);
  },
);
</script>
