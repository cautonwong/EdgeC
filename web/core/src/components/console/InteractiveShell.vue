<template>
  <div class="h-full flex flex-col bg-[var(--bg-page)] text-[var(--text-primary)] font-mono text-xs overflow-hidden select-text relative">
    <!-- Shell Header Bar / Connection & RBAC Status -->
    <div class="px-4 py-2 bg-slate-950/90 border-b border-slate-900 flex flex-wrap items-center justify-between gap-3 text-xs">
      <!-- Left: Channel Status -->
      <div class="flex items-center gap-2">
        <span 
          class="w-2 h-2 rounded-full"
          :class="channelMode === 'WS' ? 'bg-emerald-400 animate-pulse' : (channelMode === 'REST' ? 'bg-amber-400' : 'bg-rose-500')"
        ></span>
        <span class="text-slate-400">Bridge:</span>
        <span 
          class="font-bold"
          :class="channelMode === 'WS' ? 'text-emerald-400' : (channelMode === 'REST' ? 'text-amber-400' : 'text-rose-400')"
        >
          {{ channelMode === 'WS' ? 'WebSocket (/api/v1/ws/cli)' : (channelMode === 'REST' ? 'REST PTY Fallback' : 'OFFLINE') }}
        </span>
      </div>

      <!-- Center / Right: Server-authenticated Identity (read-only UX) -->
      <div class="flex items-center gap-3">
        <div class="flex items-center gap-1.5 bg-slate-900/90 px-2 py-0.5 rounded-lg border border-slate-800">
          <span class="text-slate-400 text-xs">User:</span>
          <span class="text-white font-bold text-xs">{{ currentUser }}</span>
          <span class="text-slate-600">|</span>
          <span class="text-slate-400 text-xs">Role:</span>
          <span class="text-xs font-bold px-1.5 py-0.5 rounded border border-slate-700" :class="getRoleBadgeClass(currentRole)">{{ currentRole }}</span>
        </div>

        <div class="hidden lg:flex items-center gap-2 text-slate-500 text-xs">
          <span>Interrupt: <kbd class="px-1 py-0.5 bg-slate-900 rounded text-slate-400 border border-slate-800">Ctrl+C</kbd></span>
          <span>Clear: <kbd class="px-1 py-0.5 bg-slate-900 rounded text-slate-400 border border-slate-800">Ctrl+L</kbd></span>
          <span>Autocomplete: <kbd class="px-1 py-0.5 bg-slate-900 rounded text-slate-400 border border-slate-800">Tab</kbd></span>
        </div>
      </div>
    </div>

    <!-- Observer Access Blocked Overlay Banner (if selected) -->
    <div v-if="currentRole === 'Observer'" class="flex-1 flex flex-col items-center justify-center p-8 text-center space-y-4 bg-slate-950/90">
      <div class="w-16 h-16 rounded-3xl bg-amber-500/10 border border-amber-500/30 text-amber-400 flex items-center justify-center text-3xl">
        🛡️
      </div>
      <div class="space-y-1 max-w-md">
        <h3 class="text-base font-bold text-white">Interactive Web Shell Restricted</h3>
        <p class="text-slate-400 text-xs leading-relaxed">
          The <strong class="text-amber-400">Observer</strong> role is restricted to passive telemetry monitoring under IEC 62443 security gate. Interactive shell execution is disabled.
        </p>
      </div>
      <p class="text-slate-500 text-xs">Sign in with an Operator, Engineer, or Admin account to use the interactive shell.</p>
    </div>

    <!-- Terminal Screen Output Container (when not Observer) -->
    <div 
      v-else
      ref="shellOutputRef" 
      class="flex-1 p-4 overflow-y-auto space-y-1 scrollbar-thin scrollbar-thumb-slate-800 scrollbar-track-transparent"
    >
      <!-- Welcome Banner -->
      <div class="text-slate-500 pb-2 border-b border-slate-900 mb-3 space-y-0.5">
        <div class="text-emerald-400 font-bold flex items-center justify-between">
          <span>EdgeOS Industrial Interactive Web Shell Bridge [RBAC Active: {{ currentRole }}]</span>
          <span class="text-xs text-slate-500">IEC 62443 SL-3 & Two-Man Rule Enabled</span>
        </div>
        <div>Type <span class="text-cyan-400 font-bold">help</span> for commands, <span class="text-amber-400 font-bold">audit</span> for WAL trail, or <span class="text-purple-400 font-bold">auth whoami</span> for credentials.</div>
      </div>

      <!-- Execution History Entries -->
      <div v-for="(entry, idx) in historyEntries" :key="idx" class="space-y-1">
        <div class="flex items-center gap-2 text-slate-300">
          <span class="text-emerald-400 font-black">{{ promptPrefix }}</span>
          <span class="font-bold text-white">{{ entry.command }}</span>
          <span v-if="entry.twoManApproved" class="px-1.5 py-0.2 rounded bg-emerald-500/20 text-emerald-400 text-xs font-bold">2-MAN OK</span>
          <span v-if="entry.rbacBlocked" class="px-1.5 py-0.2 rounded bg-rose-500/20 text-rose-400 text-xs font-bold">RBAC BLOCKED</span>
          <span class="text-xs text-slate-600 ml-auto">{{ entry.timestamp }}</span>
        </div>
        <div 
          v-if="entry.output" 
          class="pl-4 text-slate-300 whitespace-pre-wrap leading-relaxed break-all font-mono"
          v-html="renderAnsi(entry.output)"
        ></div>
      </div>

      <!-- Running Command Spinner Indicator -->
      <div v-if="isExecuting" class="flex items-center gap-2 text-cyan-400 pl-4 py-1">
        <span class="animate-spin text-sm">⠋</span>
        <span>Executing command across EdgeOS runtime...</span>
      </div>
    </div>

    <!-- Shell Input Prompt Line -->
    <div v-if="currentRole !== 'Observer'" class="p-3 bg-slate-950/95 border-t border-slate-800 flex items-center gap-2 relative">
      <span class="text-emerald-400 font-black shrink-0">{{ promptPrefix }}</span>
      <input 
        ref="shellInputRef"
        v-model="currentInput" 
        @keydown.enter="executeCurrentCommand"
        @keydown.up.prevent="navigateHistory(-1)"
        @keydown.down.prevent="navigateHistory(1)"
        @keydown.tab.prevent="handleTabCompletion"
        @keydown.ctrl.c.prevent="handleInterrupt"
        @keydown.ctrl.l.prevent="clearScreen"
        placeholder="Type command ('help', 'tag read', 'audit log', 'dds peers', 'storage wal')..."
        class="flex-1 bg-transparent text-white font-mono text-xs focus:outline-none placeholder-slate-600"
        autocomplete="off"
        spellcheck="false"
      />
      <div class="flex items-center gap-2">
        <button 
          @click="clearScreen" 
          class="px-2 py-1 rounded bg-slate-900 hover:bg-slate-800 text-slate-400 hover:text-slate-200 text-xs transition cursor-pointer"
        >
          Clear
        </button>
      </div>
    </div>

    <!-- Two-Man Rule Dual Authorization Modal -->
    <TwoManRuleModal
      :isOpen="isTwoManModalOpen"
      :targetCommand="pendingHighRiskCommand"
      :initiatorUser="currentUser"
      :initiatorRole="currentRole"
      :riskLevel="pendingRiskLevel"
      :riskReason="pendingRiskReason"
      @confirm="onTwoManConfirmed"
      @cancel="onTwoManCancelled"
    />
  </div>
</template>

<script setup lang="ts">
import { computed, nextTick, onMounted, ref } from 'vue';
import { renderAnsi } from '../../utils/ansi';
import { ApiRequestError, request } from '../../sdk/http';
import { useSessionStore } from '../../app/stores/session';
import TwoManRuleModal from './TwoManRuleModal.vue';

export interface HistoryEntry {
  command: string;
  output: string;
  timestamp: string;
  twoManApproved?: boolean;
  rbacBlocked?: boolean;
}

export type UserRole = 'Observer' | 'Operator' | 'Engineer' | 'Admin';

interface CliExecResponse {
  output?: string;
  risk?: string;
  twoMan?: boolean;
  supervisor?: string;
  auditId?: number;
  auditCrc32?: number;
  consoleRole?: string;
}

const session = useSessionStore();

const currentUser = computed(() => session.me?.username ?? 'unknown');
const currentRole = computed<UserRole>(() => {
  const raw = (session.roles[0] ?? '').toLowerCase();
  if (raw === 'admin') return 'Admin';
  if (raw === 'engineer') return 'Engineer';
  if (raw === 'operator') return 'Operator';
  return 'Observer';
});
const promptPrefix = computed(() => `${currentUser.value}@${currentRole.value.toLowerCase()}:~$`);

const currentInput = ref('');
const historyEntries = ref<HistoryEntry[]>([]);
const commandHistory = ref<string[]>([]);
const historyIndex = ref(-1);
const isExecuting = ref(false);
const channelMode = ref<'WS' | 'REST' | 'OFFLINE'>('REST');

// Two-Man Rule Interlock State (UX only; the server validates the credential).
const isTwoManModalOpen = ref(false);
const pendingHighRiskCommand = ref('');
const pendingRiskLevel = ref('HIGH RISK');
const pendingRiskReason = ref('');

const shellOutputRef = ref<HTMLElement | null>(null);
const shellInputRef = ref<HTMLInputElement | null>(null);

const availableCommands = [
  'help', 'clear', 'version', 'uptime',
  'datahub', 'datahub stats', 'datahub dump',
  'dds', 'dds peers', 'dds qos', 'dds nodes',
  'mtt', 'mtt clock', 'mtt jitter',
  'drivers', 'drivers list', 'drivers poll',
  'streams', 'streams dag', 'streams stats',
  'storage', 'storage wal', 'storage snf',
  'metrics', 'metrics top', 'metrics openmetrics',
  'tag read', 'tag write',
  'audit', 'audit log', 'audit export', 'audit verify',
  'auth whoami',
  'system info', 'system reboot', 'ping', 'top', 'ps'
];

function scrollToBottom() {
  nextTick(() => {
    if (shellOutputRef.value) {
      shellOutputRef.value.scrollTop = shellOutputRef.value.scrollHeight;
    }
  });
}

function focusInput() {
  nextTick(() => {
    shellInputRef.value?.focus();
  });
}

function clearScreen() {
  historyEntries.value = [];
}

function getRoleBadgeClass(role: UserRole): string {
  switch (role) {
    case 'Observer': return 'text-slate-400 border-slate-700';
    case 'Operator': return 'text-amber-400 border-amber-600/50';
    case 'Engineer': return 'text-cyan-400 border-cyan-600/50';
    case 'Admin': return 'text-emerald-400 border-emerald-600/50';
  }
}

function handleInterrupt() {
  if (isExecuting.value) {
    isExecuting.value = false;
    historyEntries.value.push({
      command: currentInput.value,
      output: '\x1b[31m^C [Operation Interrupted by User]\x1b[0m',
      timestamp: new Date().toLocaleTimeString()
    });
    currentInput.value = '';
    scrollToBottom();
  }
}

function navigateHistory(direction: number) {
  if (commandHistory.value.length === 0) return;

  if (direction === -1) {
    if (historyIndex.value === -1) {
      historyIndex.value = commandHistory.value.length - 1;
    } else if (historyIndex.value > 0) {
      historyIndex.value--;
    }
  } else if (direction === 1) {
    if (historyIndex.value !== -1) {
      if (historyIndex.value < commandHistory.value.length - 1) {
        historyIndex.value++;
      } else {
        historyIndex.value = -1;
        currentInput.value = '';
        return;
      }
    }
  }

  if (historyIndex.value >= 0 && historyIndex.value < commandHistory.value.length) {
    currentInput.value = commandHistory.value[historyIndex.value];
  }
}

async function handleTabCompletion() {
  const trimmed = currentInput.value.trim().toLowerCase();
  if (!trimmed) return;

  let matches: string[] = [];
  try {
    const res = await request<{ completions?: string[] }>(
      `/api/v1/debug/cli/completions?prefix=${encodeURIComponent(trimmed)}`,
      { signal: AbortSignal.timeout(1000) },
    );
    if (res && Array.isArray(res.completions)) {
      matches = res.completions;
    }
  } catch (err) {
    matches = [];
  }

  if (matches.length === 0) {
    matches = availableCommands.filter(c => c.startsWith(trimmed));
  }

  if (matches.length === 1) {
    currentInput.value = matches[0];
  } else if (matches.length > 1) {
    historyEntries.value.push({
      command: currentInput.value,
      output: `\x1b[36mCompletions:\x1b[0m\n  ${matches.join('   ')}`,
      timestamp: new Date().toLocaleTimeString()
    });
    scrollToBottom();
  }
}

// UX hint only: the server independently classifies risk and enforces RBAC.
function evaluateHighRisk(cmd: string): { isHighRisk: boolean; level: string; reason: string } {
  const lower = cmd.trim().toLowerCase().replace(/\s+/g, ' ');

  if (lower.startsWith('reboot') || lower.startsWith('system reboot') ||
      lower.startsWith('poweroff') || lower.startsWith('shutdown') ||
      lower.startsWith('wal format') || lower.startsWith('storage format') ||
      lower.startsWith('flash erase') || lower.startsWith('system reset')) {
    return {
      isHighRisk: true,
      level: 'CRITICAL',
      reason: 'Critical destructive command: causes system shutdown, reboot, or storage format'
    };
  }

  if (lower.startsWith('tag write') || lower.startsWith('do write') ||
      lower.startsWith('relay trip') || lower.startsWith('relay close') ||
      lower.startsWith('breaker trip') || lower.startsWith('breaker close') ||
      lower.startsWith('pipeline stop') || lower.startsWith('streams stop') ||
      lower.startsWith('param apply') || lower.startsWith('param set') ||
      lower.startsWith('kill') || lower.startsWith('driver stop')) {
    return {
      isHighRisk: true,
      level: 'HIGH RISK',
      reason: 'Physical control action or dynamic pipeline state change'
    };
  }

  return { isHighRisk: false, level: 'LOW', reason: '' };
}

async function executeCurrentCommand() {
  const cmd = currentInput.value.trim();
  if (!cmd) return;

  commandHistory.value.push(cmd);
  historyIndex.value = -1;
  currentInput.value = '';

  const timestamp = new Date().toLocaleTimeString();
  const lower = cmd.toLowerCase();

  if (lower === 'clear' || lower === 'cls') {
    clearScreen();
    return;
  }

  // Engineer/Admin high-risk commands open the UX dialog; the server still
  // rejects any high-risk request that does not carry a verified credential.
  const risk = evaluateHighRisk(cmd);
  if (risk.isHighRisk && currentRole.value !== 'Operator') {
    pendingHighRiskCommand.value = cmd;
    pendingRiskLevel.value = risk.level;
    pendingRiskReason.value = risk.reason;
    isTwoManModalOpen.value = true;
    return;
  }

  await dispatchCommand(cmd, '', '', timestamp);
}

async function dispatchCommand(cmd: string, supervisorUser: string, supervisorToken: string, timestamp: string) {
  isExecuting.value = true;
  let output = '';
  let twoManApproved = false;
  let rbacBlocked = false;

  try {
    const res = await request<CliExecResponse>('/api/v1/debug/cli/exec', {
      method: 'POST',
      body: {
        command: cmd,
        supervisorUser: supervisorUser || undefined,
        supervisorToken: supervisorToken || undefined,
      },
      signal: AbortSignal.timeout(5000),
    });
    output = typeof res?.output === 'string' ? res.output : '';
    twoManApproved = res?.twoMan === true;
    channelMode.value = 'REST';
  } catch (err) {
    channelMode.value = 'OFFLINE';
    rbacBlocked = err instanceof ApiRequestError && err.status === 403;
    if (err instanceof ApiRequestError) {
      output = `\x1b[31m[${err.code}] ${err.message}\x1b[0m`;
    } else {
      output = `\x1b[31m[REQUEST FAILED] ${err instanceof Error ? err.message : String(err)}\x1b[0m`;
    }
  } finally {
    isExecuting.value = false;
  }

  historyEntries.value.push({
    command: cmd,
    output,
    timestamp,
    twoManApproved,
    rbacBlocked,
  });

  scrollToBottom();
}

function onTwoManConfirmed(payload: { supervisorUser: string; supervisorToken: string; reason: string }) {
  isTwoManModalOpen.value = false;
  const cmd = pendingHighRiskCommand.value;
  const timestamp = new Date().toLocaleTimeString();
  pendingHighRiskCommand.value = '';
  dispatchCommand(cmd, payload.supervisorUser, payload.supervisorToken, timestamp);
}

function onTwoManCancelled() {
  isTwoManModalOpen.value = false;
  const cmd = pendingHighRiskCommand.value;
  const timestamp = new Date().toLocaleTimeString();

  historyEntries.value.push({
    command: cmd,
    output: `\x1b[33m[OPERATION ABORTED]\x1b[0m High-risk operation '${cmd}' cancelled before server authorization.`,
    timestamp
  });
  pendingHighRiskCommand.value = '';
  scrollToBottom();
}

onMounted(() => {
  focusInput();
});

defineExpose({
  executeCommandDirect: (cmd: string) => {
    currentInput.value = cmd;
    executeCurrentCommand();
  },
  focus: focusInput,
  clear: clearScreen
});
</script>
