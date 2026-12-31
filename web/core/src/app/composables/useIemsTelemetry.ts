/**
 * iEMS 看板遥测组合式函数：轮询真实 REST 数据面并保留显式空态/错误态。
 * 不生成模拟值；请求失败或无点位时 `telemetry.hasData === false`。
 */
import { onBeforeUnmount, onMounted, ref, type Ref } from 'vue';
import {
  emptyIemsTelemetry,
  pollIemsTelemetry,
  type IemsTelemetry,
  type TelemetryPoller,
} from '../../sdk/telemetry';

export function useIemsTelemetry(pollMs = 2000) {
  const telemetry: Ref<IemsTelemetry> = ref(emptyIemsTelemetry());
  const loading = ref(false);
  const error = ref('');
  let poller: TelemetryPoller | null = null;

  async function refresh(): Promise<void> {
    if (!poller) return;
    loading.value = true;
    await poller.refresh();
    loading.value = false;
  }

  onMounted(() => {
    loading.value = true;
    poller = pollIemsTelemetry(
      (next) => {
        telemetry.value = next;
        error.value = '';
        loading.value = false;
      },
      (message) => {
        telemetry.value = emptyIemsTelemetry();
        error.value = message;
        loading.value = false;
      },
      pollMs,
    );
  });
  onBeforeUnmount(() => {
    poller?.stop();
    poller = null;
  });

  return { telemetry, loading, error, refresh };
}
