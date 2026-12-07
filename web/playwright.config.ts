import { defineConfig, devices } from '@playwright/test';

const IEMS_URL = process.env.EDGE_WEBUI_IEMS_URL ?? 'http://127.0.0.1:18091';

/**
 * Real-stack WebUI E2E: real browser against real `edge-webd` (Go) in front of
 * real product processes over their management UDS. The stack is started by
 * `acceptance/run_webui.sh`; this config only points the browser at it.
 *
 * 判据落在服务端可见的事实上（页面状态 + 接口拒绝码），不靠"元素看起来对"。
 * 旧页面的历史用例放在 tests/e2e/legacy/ 并在 testIgnore 中排除。
 */
export default defineConfig({
  testDir: './tests/e2e',
  testIgnore: ['legacy/**'],
  timeout: 60_000,
  fullyParallel: false,
  forbidOnly: !!process.env.CI,
  retries: 0,
  workers: 1,
  reporter: [['list'], ['html', { outputFolder: 'playwright-report', open: 'never' }]],
  use: {
    // 台架只装了完整 chromium，没有 headless shell；固定 channel 避免"环境缺浏览器"被当成用例失败
    channel: 'chromium',
    trace: 'retain-on-failure',
    screenshot: 'only-on-failure',
    video: 'retain-on-failure',
    viewport: { width: 1440, height: 900 },
  },
  projects: [
    {
      // W1-03 acceptance: real edge-webd + real product process, no mock server.
      name: 'real-iems',
      use: { ...devices['Desktop Chrome'], baseURL: IEMS_URL },
      testMatch: /real_stack\.spec\.ts/,
    },
  ],
});
