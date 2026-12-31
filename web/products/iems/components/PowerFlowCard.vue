<script setup lang="ts">
/** iEMS 能流卡片（Dashboard Widget）：读取真实 REST 遥测，无数据显式空态。 */
import { computed, onBeforeUnmount, onMounted, ref } from 'vue';
import {
  emptyIemsTelemetry,
  pollIemsTelemetry,
  type IemsTelemetry,
  type TelemetryPoller,
} from '@edgeos/web-core/sdk';
import { UiMetricCard, UiBanner } from '@edgeos/web-core/ui';

const telemetry = ref<IemsTelemetry>(emptyIemsTelemetry());
const loading = ref(true);
const error = ref('');
let poller: TelemetryPoller | null = null;

const hasData = computed(() => telemetry.value.hasData);
const valueOrDash = (value: number | null) =>
  value === null || !Number.isFinite(value) ? '—' : value.toFixed(1);

onMounted(() => {
  poller = pollIemsTelemetry(
    (next) => {
      telemetry.value = next;
      loading.value = false;
      error.value = '';
    },
    (message) => {
      telemetry.value = emptyIemsTelemetry();
      loading.value = false;
      error.value = message;
    },
    2000,
  );
});
onBeforeUnmount(() => {
  poller?.stop();
  poller = null;
});
</script>

<template>
  <div class="power-flow">
    <UiBanner v-if="error" tone="danger" title="读取失败">{{ error }}</UiBanner>
    <p v-else-if="loading && !hasData" class="power-flow__empty">加载中…</p>
    <UiBanner v-else-if="!hasData" tone="info" title="暂无遥测数据" data-testid="power-flow-empty">
      设备尚未上报 iEMS 实时点位。
    </UiBanner>
    <template v-else>
      <UiMetricCard title="光伏 → 负荷" :value="valueOrDash(telemetry.pvPowerKw)" unit="kW" hint="能流卡片（Pack Widget）" />
      <UiMetricCard title="电池 SOC" :value="valueOrDash(telemetry.soc)" unit="%" />
      <UiMetricCard title="负荷" :value="valueOrDash(telemetry.loadPowerKw)" unit="kW" />
    </template>
  </div>
</template>

<style scoped>
.power-flow {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(160px, 1fr));
  gap: var(--space-3);
}
.power-flow__empty {
  color: var(--text-secondary);
}
</style>
