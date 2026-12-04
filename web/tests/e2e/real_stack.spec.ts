import { expect, test, type APIRequestContext } from '@playwright/test';

/**
 * Real-stack acceptance: real `edge-webd` in front of a real `iems`/`dcu`
 * process over the product's UDS. No mock-server is involved here.
 *
 * The expected envelopes and status codes come from the W1-03 spec:
 *   success {"data":..., "request_id":"..."}
 *   error   {"code","message","details":null,"request_id"}
 *   unauthenticated -> 401 UNAUTHENTICATED
 *   wrong role      -> 403 PERMISSION_DENIED
 *   missing CSRF    -> 403 CSRF_FAILED
 */

const IEMS = process.env.EDGE_WEBUI_IEMS_URL ?? 'http://127.0.0.1:18091';
const DCU = process.env.EDGE_WEBUI_DCU_URL ?? 'http://127.0.0.1:18092';

async function login(ctx: APIRequestContext, base: string, username: string, password: string) {
  const response = await ctx.post(base + '/api/v1/auth/login', {
    data: { username, password },
  });
  expect(response.status(), `login ${username}`).toBe(200);
  const body = await response.json();
  expect(body.request_id).toBeTruthy();
  return body.data.user.csrfToken as string;
}

function assertErrorEnvelope(body: any, code: string) {
  expect(body.code).toBe(code);
  expect(typeof body.message).toBe('string');
  expect(body.details).toBeNull();
  expect(body.request_id).toBeTruthy();
  expect(Object.keys(body).sort()).toEqual(['code', 'details', 'message', 'request_id']);
}

test('anonymous system info exposes only product identity', async ({ request }) => {
  const response = await request.get(IEMS + '/api/v1/system/info');
  expect(response.status()).toBe(200);
  const body = await response.json();
  expect(body.request_id).toBeTruthy();
  expect(body.data.productId).toBe('iems');
  expect(typeof body.data.displayName).toBe('string');
  expect(await (await request.get(IEMS + '/api/v1/health')).status()).toBe(200);
});

test('unauthenticated protected reads are 401 with the canonical envelope', async ({ request }) => {
  for (const path of ['/api/v1/devices', '/api/v1/points/latest?handles=1', '/api/v1/apps']) {
    const response = await request.get(IEMS + path);
    expect(response.status(), path).toBe(401);
    assertErrorEnvelope(await response.json(), 'UNAUTHENTICATED');
  }
});

test('viewer reads real points/inventory and cannot mutate', async ({ request }) => {
  const csrf = await login(request, IEMS, 'viewer', 'Viewer-Pass-2026');

  const points = await request.get(IEMS + '/api/v1/points/latest?handles=1,2,3');
  expect(points.status()).toBe(200);
  const pointBody = await points.json();
  expect(Array.isArray(pointBody.data.items)).toBe(true);

  const devices = await request.get(IEMS + '/api/v1/devices');
  expect(devices.status()).toBe(200);
  const deviceBody = await devices.json();
  expect(Array.isArray(deviceBody.data)).toBe(true);

  const missingCsrf = await request.post(IEMS + '/api/v1/control', {
    data: { bus_id: 0, protocol: 'ModbusRTU', slave_id: 1, control_desc_hex: '01' },
    headers: { Origin: IEMS },
  });
  expect(missingCsrf.status()).toBe(403);
  assertErrorEnvelope(await missingCsrf.json(), 'CSRF_FAILED');

  const forbidden = await request.post(IEMS + '/api/v1/control', {
    data: { bus_id: 0, protocol: 'ModbusRTU', slave_id: 1, control_desc_hex: '01' },
    headers: { Origin: IEMS, 'X-CSRF-Token': csrf },
  });
  expect(forbidden.status()).toBe(403);
  assertErrorEnvelope(await forbidden.json(), 'PERMISSION_DENIED');
});

test('operator control is accepted through the aggregate root', async ({ request }) => {
  const csrf = await login(request, IEMS, 'operator', 'Operator-Pass-2026');
  const response = await request.post(IEMS + '/api/v1/control', {
    data: { bus_id: 0, protocol: 'ModbusRTU', slave_id: 1, control_desc_hex: '01' },
    headers: { Origin: IEMS, 'X-CSRF-Token': csrf },
  });
  expect(response.status()).toBe(200);
  const body = await response.json();
  expect(body.request_id).toBeTruthy();
  expect(body.data.status).toBe('ok');
});

test('csrf token is bound to the session and request id is echoed', async ({ request }) => {
  await login(request, IEMS, 'operator', 'Operator-Pass-2026');
  const response = await request.post(IEMS + '/api/v1/control', {
    data: {},
    headers: {
      Origin: IEMS,
      'X-CSRF-Token': 'forged',
      'X-Request-Id': 'e2e-request-1',
    },
  });
  expect(response.status()).toBe(403);
  const body = await response.json();
  assertErrorEnvelope(body, 'CSRF_FAILED');
  expect(body.request_id).toBe('e2e-request-1');
  expect(response.headers()['x-request-id']).toBe('e2e-request-1');
});

test('dcu instance serves its own real stack', async ({ playwright }) => {
  const ctx = await playwright.request.newContext({ baseURL: DCU });
  try {
    const info = await ctx.get('/api/v1/system/info');
    expect(info.status()).toBe(200);
    expect((await info.json()).data.productId).toBe('dcu');

    const anonymous = await ctx.get('/api/v1/devices');
    expect(anonymous.status()).toBe(401);

    const csrf = await login(ctx, DCU, 'viewer', 'Viewer-Pass-2026');
    const devices = await ctx.get('/api/v1/devices');
    expect(devices.status()).toBe(200);
    const rows = (await devices.json()).data;
    expect(Array.isArray(rows)).toBe(true);
    expect(rows.length).toBeGreaterThan(0);
    expect(csrf).toBeTruthy();
  } finally {
    await ctx.dispose();
  }
});

test('browser login uses the real server and never dials mock endpoints', async ({ page }) => {
  const offStack: string[] = [];
  page.on('request', (request) => {
    const url = request.url();
    if (url.includes(':11434') || url.includes(':8089') || url.includes('mock-server')) {
      offStack.push(url);
    }
  });

  await page.goto('/');
  await expect(page.locator('[data-testid="login-submit"]')).toBeVisible();
  await page.locator('[data-testid="login-username"] input').fill('viewer');
  await page.locator('[data-testid="login-password"] input').fill('Viewer-Pass-2026');
  await page.locator('[data-testid="login-submit"]').click();
  await expect(page.locator('[data-testid="topbar-user"]')).toBeVisible();
  expect(offStack).toEqual([]);

  const wsMessage = await page.evaluate(async () => {
    const socket = new WebSocket(`ws://${location.host}/api/v1/ws?handles=1`);
    return await new Promise<any>((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('websocket timeout')), 5000);
      socket.onmessage = (event) => {
        clearTimeout(timer);
        socket.close();
        resolve(JSON.parse(String(event.data)));
      };
      socket.onerror = () => {
        clearTimeout(timer);
        reject(new Error('websocket error'));
      };
    });
  });
  expect(wsMessage.type).toBe('telemetry');
  // The frame must carry a real UDS batch-query result, not the
  // product-unavailable placeholder.
  expect(Array.isArray(wsMessage.payload.items)).toBe(true);
  expect(wsMessage.payload.items[0].handle).toBe(1);
});
