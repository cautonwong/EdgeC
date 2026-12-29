<script setup lang="ts">
/**
 * 应用商店：实时合并 /api/v1/apps 注册表与本地目录，支持签名 .eapp 上传、
 * 启停、升级、回滚以及 keep/purge 卸载，并可选导入签名 catalog.json。
 */
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue';
import UiButton from '../../ui/components/Button.vue';
import { useAuthz } from '../../app/composables/useAuthz';
import { useDialogA11y } from '../../app/composables/useDialogA11y';
import { ApiRequestError, request } from '../../sdk/http';
import { APPS, CATEGORY_LABELS, type AppCategory, type StoreApp } from './catalog';

type ServerState = 'uninstalled' | 'installed' | 'running' | 'stopped' | 'faulted';
type Notice = { tone: 'success' | 'danger'; text: string };
type ServerApp = {
  id: string;
  name?: string;
  version?: string;
  author?: string;
  abi?: number;
  capabilities?: Record<string, unknown>;
  health?: string;
  data_dir_usage_bytes?: number;
  data_dir_quota_kb?: number;
  restart_count?: number;
  state?: number;
  trigger_tag?: number;
  execution_profile?: string;
  fault_policy?: string;
  prev_version?: string;
};
type AppCard = StoreApp & {
  source: 'catalog' | 'live';
  serverState?: ServerState;
  abi?: number;
  capabilities?: string[];
  health?: string;
  dataDirUsageBytes?: number;
  dataDirQuotaKb?: number;
  restartCount?: number;
  prevVersion?: string;
  executionProfile?: string;
};
type CatalogEntry = {
  id?: unknown;
  name?: unknown;
  version?: unknown;
  author?: unknown;
  description?: unknown;
  versionTag?: unknown;
};

const APP_ID_PATTERN = /^[a-z][a-z0-9-]{0,62}$/;
const MAX_EAPP_BYTES = 3 * 1024 * 1024;
const MAX_CATALOG_BYTES = 512 * 1024;

const CATEGORY_TONES: Record<AppCategory, string> = {
  power: 'var(--color-warning)',
  protect: 'var(--color-danger)',
  energy: 'var(--color-success)',
  protocol: 'var(--color-primary)',
  diagnostics: 'var(--color-info)',
  security: 'var(--color-offline)',
};

const CAPABILITY_LABELS: Record<string, string> = {
  'device_io': 'device_io 设备通道',
  'command.handle': 'command.handle 命令处理',
  'command.submit': 'command.submit 命令提交',
  'stream.read': 'stream.read 北向流',
  'egress': 'egress 外联',
  'secrets.read': 'secrets.read 密钥',
  'alarms.emit': 'alarms.emit 告警',
  'history.read': 'history.read 历史',
  'schedule.cron': 'schedule.cron 定时任务',
  'ui.pages': 'ui.pages 页面',
  'mcp.tools': 'mcp.tools MCP 工具',
  'actions': 'actions 操作',
  'tags': 'tags 点位读取',
  'points': 'points 点位发布',
  'kv': 'kv 键值存储',
  'log': 'log 日志',
};

const authz = useAuthz();
const serverApps = ref<ServerApp[]>([]);
const importedCatalog = ref<AppCard[]>([]);
const query = ref('');
const category = ref<AppCategory | 'all'>('all');
const view = ref<'all' | 'installed' | 'tombstones'>('all');
const selectedId = ref<string | null>(null);
const uploadingId = ref<string | null>(null);
const notice = ref<Notice | null>(null);
const drawerRef = ref<HTMLElement | null>(null);
const fileInput = ref<HTMLInputElement | null>(null);
const catalogInput = ref<HTMLInputElement | null>(null);
const uploadMode = ref<'install' | 'upgrade'>('install');
const uploadTargetId = ref<string | null>(null);

let noticeTimer: ReturnType<typeof setTimeout> | undefined;

const canInstall = computed(() => authz.can('core.app:execute'));

function mapServerState(state?: number): ServerState {
  switch (state) {
    case 0:
      return 'uninstalled';
    case 1:
      return 'installed';
    case 2:
      return 'running';
    case 3:
      return 'stopped';
    case 4:
      return 'faulted';
    default:
      return 'faulted';
  }
}

function capabilityList(caps?: Record<string, unknown>): string[] {
  if (!caps || typeof caps !== 'object') return [];
  const result: string[] = [];
  for (const [key, value] of Object.entries(caps)) {
    if (Array.isArray(value)) {
      if (value.length > 0) result.push(CAPABILITY_LABELS[key] ?? key);
    } else if (value && typeof value === 'object') {
      result.push(CAPABILITY_LABELS[key] ?? key);
    } else if (value === true) {
      result.push(CAPABILITY_LABELS[key] ?? key);
    }
  }
  return result;
}

function categoryFor(executionProfile: string | undefined, caps?: Record<string, unknown>): AppCategory {
  if (caps && (caps['device_io'] || caps['command.handle'] || caps['stream.read'] || caps['egress'])) {
    return 'protocol';
  }
  return executionProfile === 'native' ? 'protocol' : 'diagnostics';
}

function liveAppFromServer(row: ServerApp): AppCard {
  const caps = capabilityList(row.capabilities);
  const glyph = row.id
    .split('-')
    .map((part) => part.charAt(0))
    .join('')
    .slice(0, 2)
    .toUpperCase() || 'EX';
  const profile = row.execution_profile ?? '';
  return {
    id: row.id,
    name: row.name && row.name.trim() ? row.name : row.id,
    subtitle: profile ? `${profile} 扩展应用` : '扩展应用',
    tagline: `签名包 ${row.id} 已接入本机注册表`,
    description: `来自 /api/v1/apps 的扩展应用，声明能力：${caps.join('、') || '基础运行'}。`,
    category: categoryFor(profile, row.capabilities),
    version: row.version || '1.0.0',
    author: row.author || '—',
    sizeKb: 0,
    rating: 0,
    deployments: 0,
    glyph,
    protocols: caps.length ? caps : [profile || 'App ABI'],
    grants: [],
    triggerTag: typeof row.trigger_tag === 'number' ? String(row.trigger_tag) : '—',
    heapKb: 0,
    timeoutMs: 0,
    faultPolicy: row.fault_policy === 'isolate_and_alarm' ? 'isolate' : 'auto-restart',
    highlights: [],
    changelog: [],
    source: 'live',
    serverState: mapServerState(row.state),
    abi: typeof row.abi === 'number' ? row.abi : 1,
    capabilities: caps,
    health: row.health || 'unknown',
    dataDirUsageBytes: row.data_dir_usage_bytes ?? 0,
    dataDirQuotaKb: row.data_dir_quota_kb,
    restartCount: row.restart_count ?? 0,
    prevVersion: row.prev_version || '',
    executionProfile: profile,
  };
}

const liveApps = computed<AppCard[]>(() => {
  const rows = Array.isArray(serverApps.value) ? serverApps.value : [];
  const seen = new Set<string>();
  const result: AppCard[] = [];
  for (const row of rows) {
    if (!row || typeof row.id !== 'string' || !APP_ID_PATTERN.test(row.id)) continue;
    if (seen.has(row.id)) continue;
    seen.add(row.id);
    result.push(liveAppFromServer(row));
  }
  return result;
});

const allApps = computed<AppCard[]>(() => {
  const live = liveApps.value;
  const liveIds = new Set(live.map((app) => app.id));
  const catalog = APPS.filter((app) => !liveIds.has(app.id)).map(
    (app) => ({ ...app, source: 'catalog' as const }),
  );
  const imported = importedCatalog.value.filter(
    (app) => !liveIds.has(app.id) && !APPS.some((base) => base.id === app.id),
  );
  return [...live, ...catalog, ...imported];
});

const installedCount = computed(
  () => liveApps.value.filter((app) => app.serverState !== 'uninstalled').length,
);
const featured = computed<AppCard>(
  () => allApps.value.find((app) => app.featured) ?? allApps.value[0] ?? {
    ...APPS[0],
    source: 'catalog' as const,
  },
);
const selectedApp = computed<AppCard | null>(
  () => allApps.value.find((app) => app.id === selectedId.value) ?? null,
);
const drawerOpen = computed(() => selectedApp.value !== null);

const categoryEntries = computed(() => [
  { id: 'all' as const, label: '全部', count: allApps.value.length },
  ...(Object.entries(CATEGORY_LABELS) as [AppCategory, string][]).map(([id, label]) => ({
    id,
    label,
    count: allApps.value.filter((app) => app.category === id).length,
  })),
]);

const visibleApps = computed(() => {
  const needle = query.value.trim().toLowerCase();
  return allApps.value.filter((app) => {
    if (view.value === 'installed') {
      if (!app.serverState || app.serverState === 'uninstalled') return false;
    }
    if (view.value === 'tombstones' && app.serverState !== 'uninstalled') return false;
    if (category.value !== 'all' && app.category !== category.value) return false;
    if (!needle) return true;
    return [app.name, app.subtitle, app.id, app.triggerTag, ...app.protocols].some((value) =>
      value.toLowerCase().includes(needle),
    );
  });
});

useDialogA11y(drawerOpen, drawerRef, closeDrawer);

watch(drawerOpen, (open) => {
  document.body.style.overflow = open ? 'hidden' : '';
});

onMounted(() => {
  void refreshApps();
});

onBeforeUnmount(() => {
  if (noticeTimer) clearTimeout(noticeTimer);
  document.body.style.overflow = '';
});

function formatBytes(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes <= 0) return '0 B';
  if (bytes >= 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
  if (bytes >= 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${Math.round(bytes)} B`;
}

function stateOf(app: AppCard): ServerState | undefined {
  return app.source === 'live' ? app.serverState : undefined;
}

function stateLabel(app: AppCard): string {
  switch (stateOf(app)) {
    case 'running':
      return '运行中';
    case 'stopped':
      return '已停止';
    case 'installed':
      return '已安装';
    case 'faulted':
      return '故障';
    case 'uninstalled':
      return '已卸载';
    default:
      return '可安装';
  }
}

function stateClass(app: AppCard): string {
  const state = stateOf(app);
  return state ? `is-${state}` : 'is-available';
}

function healthLabel(health?: string): string {
  switch (health) {
    case 'online':
      return '在线';
    case 'degraded':
      return '降级';
    case 'offline':
      return '离线';
    default:
      return '未知';
  }
}

function categoryTone(value: AppCategory): string {
  return CATEGORY_TONES[value];
}

function formatSize(sizeKb: number): string {
  return sizeKb >= 1024 ? `${(sizeKb / 1024).toFixed(1)} MB` : `${sizeKb} KB`;
}

function formatDeployments(count: number): string {
  return count.toLocaleString('zh-CN');
}

function notify(tone: Notice['tone'], text: string): void {
  if (noticeTimer) clearTimeout(noticeTimer);
  notice.value = { tone, text };
  noticeTimer = setTimeout(() => {
    notice.value = null;
  }, 4000);
}

function openApp(app: AppCard): void {
  selectedId.value = app.id;
}

function closeDrawer(): void {
  selectedId.value = null;
}

async function refreshApps(): Promise<void> {
  try {
    const payload = await request<ServerApp[] | { apps?: ServerApp[] }>('/api/v1/apps');
    serverApps.value = Array.isArray(payload) ? payload : (payload?.apps ?? []);
  } catch {
    notify('danger', '无法读取已安装应用列表');
  }
}

function bytesToHex(bytes: Uint8Array): string {
  let hex = '';
  for (let i = 0; i < bytes.length; i++) {
    hex += bytes[i].toString(16).padStart(2, '0');
  }
  return hex;
}

function newIdempotencyKey(prefix: string): string {
  const uuid =
    typeof globalThis.crypto?.randomUUID === 'function'
      ? globalThis.crypto.randomUUID()
      : `${Date.now()}-${bytesToHex(globalThis.crypto.getRandomValues(new Uint8Array(16)))}`;
  return `${prefix}-${uuid}`;
}

async function postAction(
  app: AppCard,
  action: string,
  body: Record<string, unknown> = {},
): Promise<boolean> {
  const key = newIdempotencyKey(`${action}-${app.id}`);
  try {
    const result = await request<{ status?: string; reason?: string } | undefined>(
      `/api/v1/apps/${encodeURIComponent(app.id)}/${action}`,
      {
        method: 'POST',
        body: { ...body, idempotency_key: key },
        idempotencyKey: key,
      },
    );
    if (result && result.status === 'error') {
      notify('danger', `${app.name} 操作失败：${result.reason ?? action}`);
      return false;
    }
    await refreshApps();
    return true;
  } catch (error) {
    notify('danger', `${app.name} 操作失败：${error instanceof Error ? error.message : action}`);
    return false;
  }
}

async function start(app: AppCard): Promise<void> {
  if (!canInstall.value) return;
  if (await postAction(app, 'start')) notify('success', `${app.name} 已启动`);
}

async function stop(app: AppCard): Promise<void> {
  if (!canInstall.value) return;
  if (await postAction(app, 'stop')) notify('success', `${app.name} 已停止`);
}

async function rollback(app: AppCard): Promise<void> {
  if (!canInstall.value || !app.prevVersion) return;
  if (await postAction(app, 'rollback')) notify('success', `${app.name} 已回滚到 ${app.prevVersion}`);
}

async function uninstall(app: AppCard, disposition: 'keep' | 'purge'): Promise<void> {
  if (!canInstall.value) return;
  if (await postAction(app, 'uninstall', { disposition })) {
    notify('success', disposition === 'purge'
      ? `${app.name} 已彻底卸载并清除 data_dir`
      : `${app.name} 已卸载（保留 data_dir）`);
  }
}

function openUploadPicker(): void {
  if (!canInstall.value || uploadingId.value) return;
  uploadMode.value = 'install';
  uploadTargetId.value = null;
  fileInput.value?.click();
}

function install(app: AppCard): void {
  if (!canInstall.value || uploadingId.value) return;
  if (app.source !== 'live' || app.serverState === 'uninstalled') {
    notify('danger', `${app.name} 需要从本地上传签名 .eapp 包`);
  }
  openUploadPicker();
}

function pickPackageForUpgrade(app: AppCard): void {
  if (!canInstall.value || uploadingId.value) return;
  uploadMode.value = 'upgrade';
  uploadTargetId.value = app.id;
  fileInput.value?.click();
}

async function onPackageSelected(event: Event): Promise<void> {
  const input = event.target as HTMLInputElement;
  const file = input.files?.[0];
  input.value = '';
  const mode = uploadMode.value;
  const target = uploadTargetId.value;
  uploadMode.value = 'install';
  uploadTargetId.value = null;
  if (!file || !canInstall.value) return;
  if (!file.name.toLowerCase().endsWith('.eapp')) {
    notify('danger', '请选择签名 .eapp 安装包');
    return;
  }
  if (file.size > MAX_EAPP_BYTES) {
    notify('danger', `安装包超过 ${Math.floor(MAX_EAPP_BYTES / (1024 * 1024))} MB 上传限制`);
    return;
  }
  if (mode === 'upgrade' && !target) return;
  uploadingId.value = mode === 'upgrade' ? (target ?? file.name) : file.name;
  try {
    const bytes = new Uint8Array(await file.arrayBuffer());
    const hex = bytesToHex(bytes);
    const key = newIdempotencyKey(`${mode}-${target ?? file.name}`);
    const path = mode === 'upgrade'
      ? `/api/v1/apps/${encodeURIComponent(target ?? '')}/upgrade`
      : '/api/v1/apps';
    const body: Record<string, unknown> = { package_hex: hex, idempotency_key: key };
    if (mode === 'upgrade') body.app_id = target;
    const result = await request<{ status?: string; reason?: string } | undefined>(path, {
      method: 'POST',
      body,
      idempotencyKey: key,
    });
    if (result && result.status === 'error') {
      notify('danger', `安装失败：${result.reason ?? 'package_rejected'}`);
    } else {
      notify('success', mode === 'upgrade'
        ? `${target} 已升级`
        : `${file.name} 已安装到本机`);
      await refreshApps();
    }
  } catch (error) {
    notify('danger', `安装失败：${error instanceof Error ? error.message : '包被拒绝或网络不可用'}`);
  } finally {
    uploadingId.value = null;
  }
}

async function onCatalogSelected(event: Event): Promise<void> {
  const input = event.target as HTMLInputElement;
  const file = input.files?.[0];
  input.value = '';
  if (!file || !canInstall.value) return;
  if (file.size > MAX_CATALOG_BYTES) {
    notify('danger', 'catalog.json 超过 512 KB 限制');
    return;
  }
  try {
    const envelope = JSON.parse(await file.text()) as {
      payload?: unknown;
      signature?: unknown;
    };
    if (!envelope || typeof envelope.payload !== 'string' ||
        typeof envelope.signature !== 'string' || !envelope.signature) {
      notify('danger', 'catalog.json 缺少签名信封（payload/signature）');
      return;
    }
    const verified = await request<{ verified?: boolean; apps?: CatalogEntry[] }>(
      '/api/v1/apps/catalog/verify',
      { method: 'POST', body: envelope },
    );
    if (!verified || verified.verified !== true || !Array.isArray(verified.apps)) {
      notify('danger', 'catalog.json 验签未通过');
      return;
    }
    const cards: AppCard[] = [];
    for (const entry of verified.apps) {
      if (!entry || typeof entry !== 'object' || typeof entry.id !== 'string' ||
          !APP_ID_PATTERN.test(entry.id)) {
        continue;
      }
      const id = entry.id;
      cards.push({
        id,
        name: typeof entry.name === 'string' && entry.name ? entry.name : id,
        subtitle: '签名目录应用',
        tagline: '来自已验签 catalog.json',
        description: typeof entry.description === 'string' ? entry.description : '目录应用',
        category: 'diagnostics',
        version: typeof entry.version === 'string' && entry.version ? entry.version : '1.0.0',
        author: typeof entry.author === 'string' ? entry.author : 'Catalog',
        sizeKb: 0,
        rating: 0,
        deployments: 0,
        glyph: id.slice(0, 2).toUpperCase(),
        protocols: ['Catalog'],
        grants: [],
        triggerTag: '—',
        heapKb: 0,
        timeoutMs: 0,
        faultPolicy: 'auto-restart',
        highlights: [],
        changelog: [],
        source: 'catalog',
      });
    }
    importedCatalog.value = cards;
    notify('success', `已导入 ${cards.length} 个目录应用`);
  } catch (error) {
    if (error instanceof ApiRequestError) {
      if (error.status === 503) notify('danger', 'catalog 验签公钥未配置，已拒绝导入');
      else if (error.status === 403) notify('danger', 'catalog 签名无效或缺失，已拒绝导入');
      else notify('danger', `catalog.json 验签失败：${error.message}`);
    } else {
      notify('danger', 'catalog.json 解析失败');
    }
  }
}

function primaryAction(app: AppCard): void {
  const state = stateOf(app);
  if (!state || state === 'uninstalled') {
    install(app);
    return;
  }
  if (state === 'running') {
    void stop(app);
    return;
  }
  void start(app);
}

function heroAction(): void {
  if (!featured.value) return;
  if (stateOf(featured.value)) {
    openApp(featured.value);
    return;
  }
  install(featured.value);
}

function resetFilters(): void {
  query.value = '';
  category.value = 'all';
  view.value = 'all';
}
</script>

<template>
  <section class="store" data-testid="app-store">
    <header class="store__header">
      <div class="store__intro">
        <h1>应用商店</h1>
        <p>为这台边缘网关安装可运行的能力模块。应用在 WASM 或原生沙箱中执行，按清单申请权限。</p>
      </div>
      <div class="store__tools">
        <label class="store__search">
          <span class="ui-visually-hidden">搜索应用</span>
          <input v-model="query" type="search" data-testid="app-search" placeholder="搜索应用、协议或点位" />
        </label>
        <div class="store__view" role="group" aria-label="应用范围">
          <button type="button" :aria-pressed="view === 'all'" @click="view = 'all'">全部</button>
          <button type="button" :aria-pressed="view === 'installed'" @click="view = 'installed'">
            已安装 <span>{{ installedCount }}</span>
          </button>
          <button type="button" :aria-pressed="view === 'tombstones'" @click="view = 'tombstones'">
            已卸载
          </button>
        </div>
        <input
          ref="fileInput"
          type="file"
          accept=".eapp"
          data-testid="app-upload"
          class="ui-visually-hidden"
          :disabled="!canInstall || !!uploadingId"
          @change="onPackageSelected"
        />
        <input
          ref="catalogInput"
          type="file"
          accept=".json,application/json"
          data-testid="catalog-upload"
          class="ui-visually-hidden"
          :disabled="!canInstall"
          @change="onCatalogSelected"
        />
        <UiButton
          variant="secondary"
          size="sm"
          :disabled="!canInstall || !!uploadingId"
          :title="!canInstall ? '需要 core.app:execute 权限' : undefined"
          data-testid="app-upload-button"
          @click="openUploadPicker"
        >
          上传 .eapp
        </UiButton>
        <UiButton
          variant="secondary"
          size="sm"
          :disabled="!canInstall"
          :title="!canInstall ? '需要 core.app:execute 权限' : undefined"
          data-testid="catalog-import-button"
          @click="catalogInput?.click()"
        >
          导入 catalog.json
        </UiButton>
      </div>
    </header>

    <p v-if="!canInstall" class="store__role-note">
      当前角色只能浏览。安装、启停、升级、回滚和卸载需要 core.app:execute 权限。
    </p>

    <div v-if="notice" class="store__notice" :class="`store__notice--${notice.tone}`" role="status">
      {{ notice.text }}
    </div>

    <section v-if="featured" class="hero" :style="{ '--tile-accent': categoryTone(featured.category) }">
      <div class="hero__identity">
        <div class="app-tile app-tile--hero" aria-hidden="true"><span>{{ featured.glyph }}</span></div>
        <div class="hero__copy">
          <span class="hero__tag">本机推荐</span>
          <h2>{{ featured.name }}</h2>
          <p class="hero__tagline">{{ featured.tagline }}</p>
          <p class="hero__description">{{ featured.description }}</p>
          <div class="hero__meta">
            <span>{{ featured.version }}</span>
            <span>ABI v{{ featured.abi ?? 1 }}</span>
            <span>{{ formatSize(featured.sizeKb) }}</span>
            <span v-if="featured.source === 'live'">重启 {{ featured.restartCount ?? 0 }} 次</span>
            <span v-else-if="featured.rating > 0">评分 {{ featured.rating.toFixed(1) }}</span>
            <span v-else>{{ formatDeployments(featured.deployments) }} 台部署</span>
          </div>
        </div>
      </div>
      <div class="hero__side">
        <dl>
          <div><dt>触发点位</dt><dd>{{ featured.triggerTag }}</dd></div>
          <div><dt>堆上限</dt><dd>{{ featured.heapKb }} KB</dd></div>
          <div><dt>单次超时</dt><dd>{{ featured.timeoutMs }} ms</dd></div>
          <div><dt>故障策略</dt><dd>{{ featured.faultPolicy === 'auto-restart' ? '自动重启' : '隔离告警' }}</dd></div>
        </dl>
        <UiButton
          variant="primary"
          :loading="uploadingId === featured.id"
          :disabled="!canInstall || !!uploadingId"
          :title="!canInstall ? '需要 core.app:execute 权限' : undefined"
          data-testid="hero-install"
          @click="heroAction"
        >
          {{ stateOf(featured) && stateOf(featured) !== 'uninstalled' ? '查看状态' : '上传签名 .eapp' }}
        </UiButton>
        <button type="button" class="hero__details" @click="openApp(featured)">查看应用清单</button>
      </div>
    </section>

    <nav class="store__categories" aria-label="应用分类">
      <button
        v-for="entry in categoryEntries"
        :key="entry.id"
        type="button"
        class="store__chip"
        :class="{ 'store__chip--active': category === entry.id }"
        :aria-pressed="category === entry.id"
        @click="category = entry.id"
      >
        {{ entry.label }} <span>{{ entry.count }}</span>
      </button>
    </nav>

    <div v-if="visibleApps.length" class="store__grid">
      <article
        v-for="(app, index) in visibleApps"
        :key="app.id"
        class="app-card"
        data-testid="app-card"
        :data-app-id="app.id"
        :style="{ '--tile-accent': categoryTone(app.category), '--i': index }"
      >
        <div class="app-card__top">
          <div class="app-tile" aria-hidden="true"><span>{{ app.glyph }}</span></div>
          <div class="app-card__identity">
            <h3>{{ app.name }}</h3>
            <p>{{ app.subtitle }}</p>
          </div>
          <span
            class="app-state"
            :class="stateClass(app)"
            :data-testid="`state-${app.id}`"
            :data-health="app.health"
          >{{ stateLabel(app) }}</span>
        </div>
        <p class="app-card__description">{{ app.description }}</p>
        <div class="app-card__meta">
          <span>{{ app.version }}</span>
          <span>ABI v{{ app.abi ?? 1 }}</span>
          <span v-if="app.source === 'live'">健康 {{ healthLabel(app.health) }}</span>
          <span v-if="app.source === 'live'">data_dir {{ formatBytes(app.dataDirUsageBytes ?? 0) }}</span>
          <span v-if="app.source === 'live'">重启 {{ app.restartCount ?? 0 }}</span>
          <template v-if="app.source !== 'live'">
            <span>{{ formatSize(app.sizeKb) }}</span>
            <span>评分 {{ app.rating.toFixed(1) }}</span>
            <span>{{ formatDeployments(app.deployments) }} 台部署</span>
          </template>
        </div>
        <div class="app-card__actions">
          <button type="button" class="app-card__details" @click="openApp(app)">详情</button>
          <UiButton
            size="sm"
            :variant="stateOf(app) && stateOf(app) !== 'uninstalled' ? 'secondary' : 'primary'"
            :loading="uploadingId === app.id"
            :disabled="!canInstall || (!!uploadingId && uploadingId !== app.id)"
            :title="!canInstall ? '需要 core.app:execute 权限' : undefined"
            :data-testid="`install-${app.id}`"
            @click="primaryAction(app)"
          >
            {{
              stateOf(app) === 'running'
                ? '停止'
                : stateOf(app) && stateOf(app) !== 'uninstalled'
                  ? '启动'
                  : '上传安装'
            }}
          </UiButton>
          <template v-if="app.source === 'live' && app.serverState !== 'uninstalled'">
            <UiButton
              size="sm"
              variant="secondary"
              :disabled="!canInstall || !!uploadingId"
              :loading="uploadingId === app.id"
              :data-testid="`upgrade-${app.id}`"
              @click="pickPackageForUpgrade(app)"
            >升级</UiButton>
            <UiButton
              size="sm"
              variant="secondary"
              :disabled="!canInstall || !app.prevVersion"
              :data-testid="`rollback-${app.id}`"
              @click="rollback(app)"
            >回滚</UiButton>
            <UiButton
              size="sm"
              variant="secondary"
              :disabled="!canInstall"
              :data-testid="`uninstall-keep-${app.id}`"
              @click="uninstall(app, 'keep')"
            >卸载(保留)</UiButton>
            <UiButton
              size="sm"
              variant="danger"
              :disabled="!canInstall"
              :data-testid="`uninstall-purge-${app.id}`"
              @click="uninstall(app, 'purge')"
            >彻底卸载</UiButton>
          </template>
        </div>
      </article>
    </div>

    <div v-else class="store__empty">
      <p>没有匹配的应用。</p>
      <p>试试清空搜索，或切回全部分类。</p>
      <UiButton variant="secondary" size="sm" @click="resetFilters">清空筛选</UiButton>
    </div>

    <Teleport to="body">
      <div v-if="selectedApp" class="drawer__scrim" @click="closeDrawer" />
      <aside
        v-if="selectedApp"
        ref="drawerRef"
        class="drawer"
        role="dialog"
        aria-modal="true"
        :aria-label="`${selectedApp.name} 详情`"
        tabindex="-1"
        data-testid="app-drawer"
      >
        <header class="drawer__head">
          <div class="app-tile app-tile--drawer" :style="{ '--tile-accent': categoryTone(selectedApp.category) }" aria-hidden="true">
            <span>{{ selectedApp.glyph }}</span>
          </div>
          <div class="drawer__identity">
            <p class="drawer__category">{{ CATEGORY_LABELS[selectedApp.category] }}</p>
            <h2>{{ selectedApp.name }}</h2>
            <p>{{ selectedApp.subtitle }}</p>
          </div>
          <button type="button" class="drawer__close" aria-label="关闭应用详情" title="关闭" @click="closeDrawer">✕</button>
        </header>

        <div class="drawer__body">
          <p class="drawer__lede">{{ selectedApp.description }}</p>

          <div class="drawer__actions">
            <UiButton
              v-if="!stateOf(selectedApp) || stateOf(selectedApp) === 'uninstalled'"
              variant="primary"
              :loading="uploadingId === selectedApp.id"
              :disabled="!canInstall || (!!uploadingId && uploadingId !== selectedApp.id)"
              :title="!canInstall ? '需要 core.app:execute 权限' : undefined"
              data-testid="drawer-install"
              @click="install(selectedApp)"
            >
              上传签名 .eapp
            </UiButton>
            <UiButton
              v-else
              variant="primary"
              :disabled="!canInstall"
              :title="!canInstall ? '需要 core.app:execute 权限' : undefined"
              data-testid="drawer-start-stop"
              @click="stateOf(selectedApp) === 'running' ? stop(selectedApp) : start(selectedApp)"
            >
              {{ stateOf(selectedApp) === 'running' ? '停止应用' : '启动应用' }}
            </UiButton>
            <template v-if="selectedApp.source === 'live' && selectedApp.serverState !== 'uninstalled'">
              <UiButton
                variant="secondary"
                :disabled="!canInstall || !!uploadingId"
                data-testid="drawer-upgrade"
                @click="pickPackageForUpgrade(selectedApp)"
              >升级 .eapp</UiButton>
              <UiButton
                variant="secondary"
                :disabled="!canInstall || !selectedApp.prevVersion"
                data-testid="drawer-rollback"
                @click="rollback(selectedApp)"
              >回滚 {{ selectedApp.prevVersion || '' }}</UiButton>
              <UiButton
                variant="secondary"
                :disabled="!canInstall"
                data-testid="drawer-uninstall-keep"
                @click="uninstall(selectedApp, 'keep')"
              >卸载(保留 data_dir)</UiButton>
              <UiButton
                variant="danger"
                :disabled="!canInstall"
                data-testid="drawer-uninstall-purge"
                @click="uninstall(selectedApp, 'purge')"
              >彻底卸载(清除 data_dir)</UiButton>
            </template>
          </div>

          <section class="drawer__section">
            <h3>运行清单</h3>
            <dl class="drawer__specs">
              <div><dt>版本</dt><dd>{{ selectedApp.version }}</dd></div>
              <div><dt>ABI</dt><dd>v{{ selectedApp.abi ?? 1 }}</dd></div>
              <div><dt>执行档</dt><dd>{{ selectedApp.executionProfile || 'wasm' }}</dd></div>
              <div><dt>健康</dt><dd :data-testid="`health-${selectedApp.id}`">{{ healthLabel(selectedApp.health) }}</dd></div>
              <div><dt>作者</dt><dd>{{ selectedApp.author }}</dd></div>
              <div><dt>data_dir</dt><dd>{{ formatBytes(selectedApp.dataDirUsageBytes ?? 0) }}<template v-if="selectedApp.dataDirQuotaKb"> / {{ selectedApp.dataDirQuotaKb }} KB</template></dd></div>
              <div><dt>重启次数</dt><dd>{{ selectedApp.restartCount ?? 0 }}</dd></div>
              <div><dt>触发点位</dt><dd>{{ selectedApp.triggerTag }}</dd></div>
              <div><dt>故障策略</dt><dd>{{ selectedApp.faultPolicy === 'auto-restart' ? '自动重启' : '隔离告警' }}</dd></div>
            </dl>
          </section>

          <section class="drawer__section">
            <h3>能力与权限</h3>
            <ul class="drawer__grants">
              <li v-for="cap in selectedApp.capabilities ?? []" :key="cap">{{ cap }}</li>
              <li v-if="!(selectedApp.capabilities && selectedApp.capabilities.length)">基础运行</li>
            </ul>
            <p class="drawer__hint">能力由清单声明，操作员授权后在沙箱中生效。</p>
          </section>

          <section v-if="selectedApp.highlights.length" class="drawer__section">
            <h3>它能做什么</h3>
            <ul>
              <li v-for="line in selectedApp.highlights" :key="line">{{ line }}</li>
            </ul>
          </section>

          <section v-if="selectedApp.grants.length" class="drawer__section">
            <h3>声明能力</h3>
            <ul class="drawer__grants">
              <li v-for="grant in selectedApp.grants" :key="grant">{{ grant }}</li>
            </ul>
          </section>
        </div>
      </aside>
    </Teleport>
  </section>
</template>

<style scoped>
.store {
  display: flex;
  flex-direction: column;
  gap: var(--space-4);
}
.store__header {
  display: flex;
  flex-wrap: wrap;
  align-items: flex-end;
  justify-content: space-between;
  gap: var(--space-4);
}
.store__intro h1 {
  margin: 0;
  font-size: var(--font-size-2xl);
  font-weight: 600;
  letter-spacing: -0.01em;
}
.store__intro p {
  max-width: 62ch;
  margin: var(--space-1) 0 0;
  color: var(--text-secondary);
  font-size: var(--font-size-sm);
  line-height: 1.55;
}
.store__tools {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: var(--space-2);
}
.store__search input {
  width: 260px;
  height: var(--input-height);
  padding: 0 var(--space-3);
  border: 1px solid var(--border-default);
  border-radius: var(--radius-md);
  background: var(--bg-surface);
  color: var(--text-primary);
  font: inherit;
  font-size: var(--font-size-sm);
}
.store__search input::placeholder {
  color: var(--text-disabled);
}
.store__view {
  display: inline-flex;
  padding: 2px;
  border: 1px solid var(--border-default);
  border-radius: var(--radius-md);
  background: var(--bg-surface);
}
.store__view button {
  min-height: 30px;
  padding: 0 var(--space-3);
  border: 0;
  border-radius: var(--radius-sm);
  background: transparent;
  color: var(--text-secondary);
  font: inherit;
  font-size: var(--font-size-sm);
  cursor: pointer;
}
.store__view button[aria-pressed='true'] {
  background: color-mix(in srgb, var(--color-primary) 12%, transparent);
  color: var(--color-primary);
  font-weight: 600;
}
.store__view span {
  margin-left: 4px;
  font-family: var(--font-mono);
  font-size: var(--font-size-xs);
}
.store__role-note {
  margin: 0;
  padding: var(--space-2) var(--space-3);
  border-left: 2px solid var(--color-warning);
  background: color-mix(in srgb, var(--color-warning) 8%, transparent);
  color: var(--text-primary);
  font-size: var(--font-size-sm);
}
.store__notice {
  padding: var(--space-2) var(--space-3);
  border: 1px solid var(--border-default);
  border-radius: var(--radius-md);
  font-size: var(--font-size-sm);
}
.store__notice--success {
  border-color: color-mix(in srgb, var(--color-success) 35%, transparent);
  background: color-mix(in srgb, var(--color-success) 9%, transparent);
  color: var(--color-success);
}
.store__notice--danger {
  border-color: color-mix(in srgb, var(--color-danger) 35%, transparent);
  background: color-mix(in srgb, var(--color-danger) 9%, transparent);
  color: var(--color-danger);
}
.hero {
  position: relative;
  display: grid;
  grid-template-columns: minmax(0, 1.5fr) minmax(260px, 0.8fr);
  gap: var(--space-6);
  padding: var(--space-6);
  border: 1px solid var(--border-default);
  border-radius: var(--radius-lg);
  background: var(--bg-surface);
  overflow: hidden;
  animation: store-rise 380ms ease both;
}
.hero::before {
  content: '';
  position: absolute;
  inset: 0 auto 0 0;
  width: 4px;
  background: var(--tile-accent);
}
.hero__identity {
  display: flex;
  align-items: flex-start;
  gap: var(--space-4);
  min-width: 0;
}
.hero__copy {
  min-width: 0;
}
.hero__tag {
  display: inline-flex;
  align-items: center;
  min-height: 22px;
  padding: 0 8px;
  border: 1px solid color-mix(in srgb, var(--tile-accent) 35%, transparent);
  border-radius: 999px;
  background: color-mix(in srgb, var(--tile-accent) 9%, transparent);
  color: var(--tile-accent);
  font-size: var(--font-size-xs);
  font-weight: 600;
}
.hero h2 {
  margin: var(--space-2) 0 0;
  font-size: 1.75rem;
  line-height: 1.2;
  font-weight: 600;
  letter-spacing: -0.02em;
}
.hero__tagline {
  margin: var(--space-1) 0 0;
  color: var(--text-primary);
  font-size: var(--font-size-base);
  line-height: 1.5;
}
.hero__description {
  max-width: 58ch;
  margin: var(--space-2) 0 0;
  color: var(--text-secondary);
  font-size: var(--font-size-sm);
  line-height: 1.6;
}
.hero__meta {
  display: flex;
  flex-wrap: wrap;
  gap: var(--space-3);
  margin-top: var(--space-3);
  color: var(--text-secondary);
  font-family: var(--font-mono);
  font-size: var(--font-size-xs);
}
.hero__side {
  display: flex;
  flex-direction: column;
  gap: var(--space-3);
  padding: var(--space-4);
  border: 1px solid var(--border-default);
  border-radius: var(--radius-md);
  background: var(--bg-page);
}
.hero__side dl {
  display: flex;
  flex-direction: column;
  gap: var(--space-2);
  margin: 0;
}
.hero__side dl > div {
  display: flex;
  justify-content: space-between;
  gap: var(--space-3);
}
.hero__side dt {
  color: var(--text-secondary);
  font-size: var(--font-size-xs);
}
.hero__side dd {
  margin: 0;
  color: var(--text-primary);
  font-family: var(--font-mono);
  font-size: var(--font-size-xs);
}
.hero__details {
  align-self: flex-start;
  padding: 0;
  border: 0;
  background: none;
  color: var(--text-secondary);
  font: inherit;
  font-size: var(--font-size-sm);
  text-decoration: underline;
  text-underline-offset: 3px;
  cursor: pointer;
}
.hero__details:hover {
  color: var(--text-primary);
}
.store__categories {
  display: flex;
  flex-wrap: wrap;
  gap: var(--space-2);
}
.store__chip {
  min-height: 30px;
  padding: 0 var(--space-3);
  border: 1px solid var(--border-default);
  border-radius: 999px;
  background: var(--bg-surface);
  color: var(--text-secondary);
  font: inherit;
  font-size: var(--font-size-sm);
  cursor: pointer;
}
.store__chip span {
  margin-left: 4px;
  font-family: var(--font-mono);
  font-size: var(--font-size-xs);
  opacity: 0.7;
}
.store__chip:hover {
  border-color: var(--border-strong);
  color: var(--text-primary);
}
.store__chip--active {
  border-color: var(--color-primary);
  background: color-mix(in srgb, var(--color-primary) 9%, transparent);
  color: var(--color-primary);
  font-weight: 600;
}
.store__grid {
  display: grid;
  grid-template-columns: repeat(3, minmax(0, 1fr));
  gap: var(--space-4);
}
.app-card {
  position: relative;
  display: flex;
  flex-direction: column;
  gap: var(--space-3);
  padding: var(--space-4);
  border: 1px solid var(--border-default);
  border-radius: var(--radius-lg);
  background: var(--bg-surface);
  overflow: hidden;
  animation: store-rise 380ms ease both;
  animation-delay: calc(var(--i, 0) * 35ms);
}
.app-card::before {
  content: '';
  position: absolute;
  inset: 0 auto 0 0;
  width: 3px;
  background: var(--tile-accent);
  opacity: 0.75;
}
.app-card:hover {
  border-color: color-mix(in srgb, var(--tile-accent) 40%, var(--border-default));
}
.app-card__top {
  display: flex;
  align-items: flex-start;
  gap: var(--space-3);
}
.app-tile {
  position: relative;
  display: grid;
  place-items: center;
  flex-shrink: 0;
  width: 52px;
  height: 52px;
  border: 1px solid color-mix(in srgb, var(--tile-accent) 32%, var(--border-default));
  border-radius: 10px;
  background: color-mix(in srgb, var(--tile-accent) 9%, var(--bg-page));
  color: var(--tile-accent);
  font-family: var(--font-mono);
  font-size: 15px;
  font-weight: 600;
  letter-spacing: 0.04em;
  overflow: hidden;
}
.app-tile::after {
  content: '';
  position: absolute;
  inset: 6px;
  border: 1px solid currentColor;
  border-radius: 6px;
  opacity: 0.16;
  pointer-events: none;
}
.app-tile span {
  position: relative;
  z-index: 1;
}
.app-tile--hero {
  width: 96px;
  height: 96px;
  border-radius: 14px;
  font-size: 26px;
}
.app-tile--hero::after {
  inset: 10px;
  border-radius: 10px;
}
.app-tile--drawer {
  width: 64px;
  height: 64px;
  border-radius: 12px;
  font-size: 18px;
}
.app-card__identity {
  flex: 1;
  min-width: 0;
}
.app-card__identity h3 {
  margin: 0;
  font-size: var(--font-size-base);
  font-weight: 600;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.app-card__identity p {
  margin: 2px 0 0;
  color: var(--text-secondary);
  font-size: var(--font-size-xs);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.app-state {
  display: inline-flex;
  align-items: center;
  gap: 4px;
  flex-shrink: 0;
  min-height: 22px;
  padding: 0 8px;
  border: 1px solid var(--border-default);
  border-radius: 999px;
  color: var(--text-secondary);
  font-size: var(--font-size-xs);
  white-space: nowrap;
}
.app-state::before {
  content: '';
  width: 6px;
  height: 6px;
  border-radius: 50%;
  background: currentColor;
}
.app-state.is-running {
  border-color: color-mix(in srgb, var(--color-success) 35%, transparent);
  color: var(--color-success);
}
.app-state.is-stopped {
  border-color: var(--border-default);
  color: var(--color-offline);
}
.app-state.is-installed {
  border-color: color-mix(in srgb, var(--color-info) 35%, transparent);
  color: var(--color-info);
}
.app-card__description {
  display: -webkit-box;
  min-height: 40px;
  margin: 0;
  overflow: hidden;
  color: var(--text-secondary);
  font-size: 13px;
  line-height: 1.55;
  -webkit-box-orient: vertical;
  -webkit-line-clamp: 2;
}
.app-card__meta {
  display: flex;
  flex-wrap: wrap;
  gap: var(--space-2) var(--space-3);
  padding-top: var(--space-2);
  border-top: 1px solid var(--border-default);
  color: var(--text-secondary);
  font-family: var(--font-mono);
  font-size: var(--font-size-xs);
}
.app-card__actions {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: var(--space-2);
  margin-top: auto;
}
.app-card__details {
  padding: 0;
  border: 0;
  background: none;
  color: var(--text-secondary);
  font: inherit;
  font-size: var(--font-size-xs);
  text-decoration: underline;
  text-underline-offset: 3px;
  cursor: pointer;
}
.app-card__details:hover {
  color: var(--color-primary);
}
.store__empty {
  display: flex;
  flex-direction: column;
  align-items: center;
  gap: var(--space-2);
  padding: var(--space-12) var(--space-4);
  border: 1px dashed var(--border-default);
  border-radius: var(--radius-lg);
  color: var(--text-secondary);
  text-align: center;
}
.store__empty p {
  margin: 0;
  font-size: var(--font-size-sm);
}
.drawer__scrim {
  position: fixed;
  inset: 0;
  z-index: 290;
  background: color-mix(in srgb, var(--bg-page) 65%, transparent);
  backdrop-filter: blur(2px);
}
.drawer {
  position: fixed;
  inset: 0 0 0 auto;
  z-index: 300;
  display: flex;
  flex-direction: column;
  width: min(480px, 100vw);
  border-left: 1px solid var(--border-default);
  background: var(--bg-surface);
  box-shadow: var(--shadow-3);
  animation: store-drawer 220ms ease both;
}
.drawer__head {
  display: flex;
  align-items: flex-start;
  gap: var(--space-3);
  padding: var(--space-4);
  border-bottom: 1px solid var(--border-default);
}
.drawer__identity {
  flex: 1;
  min-width: 0;
}
.drawer__category {
  margin: 0;
  color: var(--text-secondary);
  font-size: var(--font-size-xs);
}
.drawer__identity h2 {
  margin: 2px 0 0;
  font-size: var(--font-size-xl);
  font-weight: 600;
  line-height: 1.25;
}
.drawer__identity p:last-child {
  margin: 2px 0 0;
  color: var(--text-secondary);
  font-size: var(--font-size-xs);
}
.drawer__close {
  display: grid;
  place-items: center;
  width: 32px;
  height: 32px;
  flex-shrink: 0;
  border: 1px solid var(--border-default);
  border-radius: var(--radius-sm);
  background: var(--bg-surface);
  color: var(--text-secondary);
  font: inherit;
  cursor: pointer;
}
.drawer__close:hover {
  color: var(--text-primary);
  border-color: var(--border-strong);
}
.drawer__body {
  display: flex;
  flex-direction: column;
  gap: var(--space-4);
  padding: var(--space-4);
  overflow-y: auto;
}
.drawer__lede {
  margin: 0;
  color: var(--text-secondary);
  font-size: var(--font-size-sm);
  line-height: 1.65;
}
.drawer__actions {
  display: flex;
  flex-wrap: wrap;
  gap: var(--space-2);
}
.drawer__confirm {
  margin: 0;
  padding: var(--space-2) var(--space-3);
  border-left: 2px solid var(--color-danger);
  background: color-mix(in srgb, var(--color-danger) 8%, transparent);
  color: var(--text-primary);
  font-size: var(--font-size-xs);
  line-height: 1.55;
}
.drawer__confirm button {
  margin-left: var(--space-2);
  padding: 0;
  border: 0;
  background: none;
  color: var(--color-primary);
  font: inherit;
  text-decoration: underline;
  cursor: pointer;
}
.drawer__section h3 {
  margin: 0 0 var(--space-2);
  font-size: var(--font-size-sm);
  font-weight: 600;
}
.drawer__section ul {
  margin: 0;
  padding-left: 18px;
  color: var(--text-secondary);
  font-size: var(--font-size-sm);
  line-height: 1.65;
}
.drawer__grants {
  font-family: var(--font-mono);
  font-size: var(--font-size-xs) !important;
}
.drawer__hint {
  margin: var(--space-2) 0 0;
  color: var(--text-disabled);
  font-size: var(--font-size-xs);
  line-height: 1.55;
}
.drawer__specs {
  display: flex;
  flex-direction: column;
  gap: var(--space-2);
  margin: 0;
}
.drawer__specs > div {
  display: flex;
  justify-content: space-between;
  gap: var(--space-3);
  padding-bottom: var(--space-2);
  border-bottom: 1px solid var(--border-default);
}
.drawer__specs > div:last-child {
  padding-bottom: 0;
  border-bottom: 0;
}
.drawer__specs dt {
  color: var(--text-secondary);
  font-size: var(--font-size-xs);
}
.drawer__specs dd {
  margin: 0;
  color: var(--text-primary);
  font-family: var(--font-mono);
  font-size: var(--font-size-xs);
  text-align: right;
}
@keyframes store-rise {
  from {
    opacity: 0;
    transform: translateY(6px);
  }
  to {
    opacity: 1;
    transform: none;
  }
}
@keyframes store-drawer {
  from {
    opacity: 0;
    transform: translateX(14px);
  }
  to {
    opacity: 1;
    transform: none;
  }
}
@media (max-width: 1100px) {
  .store__grid {
    grid-template-columns: repeat(2, minmax(0, 1fr));
  }
}
@media (max-width: 900px) {
  .hero {
    grid-template-columns: minmax(0, 1fr);
  }
}
@media (max-width: 720px) {
  .store__header {
    align-items: flex-start;
  }
  .store__tools {
    width: 100%;
  }
  .store__search {
    flex: 1;
  }
  .store__search input {
    width: 100%;
  }
  .store__grid {
    grid-template-columns: minmax(0, 1fr);
  }
  .hero {
    padding: var(--space-4);
  }
  .hero__identity {
    flex-direction: column;
  }
  .app-tile--hero {
    width: 76px;
    height: 76px;
    font-size: 22px;
  }
  .drawer {
    width: 100vw;
  }
}
@media (prefers-reduced-motion: reduce) {
  .hero,
  .app-card,
  .drawer {
    animation: none;
  }
}

.app-state.is-faulted {
  border-color: color-mix(in srgb, var(--color-danger) 45%, transparent);
  background: color-mix(in srgb, var(--color-danger) 12%, transparent);
  color: var(--color-danger);
  font-weight: 600;
}
.app-state.is-uninstalled {
  border-color: var(--border-default);
  background: transparent;
  color: var(--text-secondary);
}
.app-state.is-installed,
.app-state.is-stopped {
  border-color: color-mix(in srgb, var(--color-info) 40%, transparent);
  background: color-mix(in srgb, var(--color-info) 10%, transparent);
  color: var(--color-info);
}
.app-card__actions {
  flex-wrap: wrap;
}
.drawer__actions {
  flex-wrap: wrap;
}
</style>
