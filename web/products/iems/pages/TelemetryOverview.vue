<script setup lang="ts">
/** iEMS 能流概览：只组合 core-ui（Pack 不得引入未经批准的第三方 UI 库）。 */
import { onBeforeUnmount, onMounted, ref } from 'vue';
import {
  emptyIemsTelemetry,
  pollIemsTelemetry,
  type IemsTelemetry,
  type TelemetryPoller,
} from '@edgeos/web-core/sdk';
import { UiMetricCard, UiBanner, UiStatusBadge, UiButton } from '@edgeos/web-core/ui';

const data = ref<IemsTelemetry>(emptyIemsTelemetry());
const loading = ref(true);
const error = ref('');
let poller: TelemetryPoller | null = null;

function valueOrDash(value: number | null, digits = 1): string {
  return value === null || !Number.isFinite(value) ? '—' : value.toFixed(digits);
}

onMounted(() => {
  poller = pollIemsTelemetry(
    (next) => {
      data.value = next;
      loading.value = false;
      error.value = '';
    },
    (message) => {
      data.value = emptyIemsTelemetry();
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
  <section>
    <header class="head">
      <div>
        <h1>能流概览</h1>
        <p class="head__hint">
          数据来自真实 DataHub / REST 遥测（/api/v1/points/latest），受 iems.telemetry:read 与设备能力双重约束。
        </p>
      </div>
      <UiButton variant="ghost" size="sm" data-testid="iems-telemetry-refresh" @click="poller?.refresh()">
        刷新
      </UiButton>
    </header>

    <UiBanner v-if="error" tone="danger" title="读取失败" data-testid="iems-telemetry-error">{{ error }}</UiBanner>
    <UiBanner v-else-if="data.stale && data.hasData" tone="warning" title="数据已过期">
      遥测点位超过刷新窗口未更新，以下数值可能不再反映现场。
    </UiBanner>

    <div v-if="loading && !data.hasData" class="loading" data-testid="iems-telemetry-loading">加载中…</div>
    <UiBanner
      v-else-if="!data.hasData"
      tone="info"
      title="暂无遥测数据"
      data-testid="iems-telemetry-empty"
    >
      设备尚未上报 iEMS 实时点位（SOC、光伏、电网、负荷）。请确认采集任务已启动且 /api/v1/points/latest 有点位值。
    </UiBanner>

    <div v-else class="grid" data-testid="iems-telemetry">
      <UiMetricCard
        title="电池 SOC"
        :value="valueOrDash(data.soc)"
        unit="%"
        :updated-at="data.updatedAt ?? undefined"
        :stale="data.stale"
      />
      <UiMetricCard
        title="光伏出力"
        :value="valueOrDash(data.pvPowerKw)"
        unit="kW"
        :updated-at="data.updatedAt ?? undefined"
        :stale="data.stale"
      />
      <UiMetricCard
        title="电网交换"
        :value="valueOrDash(data.gridPowerKw)"
        unit="kW"
        hint="负值表示上网"
        :updated-at="data.updatedAt ?? undefined"
        :stale="data.stale"
      />
      <UiMetricCard
        title="负荷"
        :value="valueOrDash(data.loadPowerKw)"
        unit="kW"
        :updated-at="data.updatedAt ?? undefined"
        :stale="data.stale"
      >
        <template #status><UiStatusBadge status="normal" label="运行中" /></template>
      </UiMetricCard>
    </div>
  </section>
</template>

<style scoped>
.head {
  display: flex;
  flex-wrap: wrap;
  align-items: flex-start;
  justify-content: space-between;
  gap: var(--space-3);
  margin-bottom: var(--space-4);
}
.head h1 {
  margin: 0 0 var(--space-1);
  font-size: var(--font-size-xl);
}
.head__hint {
  margin: 0;
  color: var(--text-secondary);
  font-size: var(--font-size-sm);
}
.grid {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(220px, 1fr));
  gap: var(--space-4);
}
.loading {
  color: var(--text-secondary);
}
</style>
