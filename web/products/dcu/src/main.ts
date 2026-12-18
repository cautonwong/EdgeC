/**
 * DCU 产品入口（组合根）。与 iEMS 同构：只有 Registry + pages glob 的差别。
 */
import { createProductApp } from '@edgeos/web-core/app';
import { parseRegistry } from '@edgeos/web-core/sdk';
import registryJson from './generated/registry.json';
import './style.css';

const registry = parseRegistry(registryJson, 'dcu');
const pages = import.meta.glob('../pages/**/*.vue');

createProductApp({ registry, pages }).catch((err) => {
  const root = document.getElementById('app');
  if (root) {
    const pre = document.createElement('pre');
    pre.style.padding = '24px';
    pre.style.color = '#c62828';
    pre.style.whiteSpace = 'pre-wrap';
    pre.textContent = `WebUI 启动失败：${String(err?.message ?? err)}`;
    root.replaceChildren(pre);
  }
  console.error('[webui] bootstrap failed', err);
});
