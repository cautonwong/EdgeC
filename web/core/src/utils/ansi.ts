/**
 * Shared ANSI SGR -> HTML renderer for console/log views.
 *
 * All text is HTML-escaped before markup is added (quotes included), and an
 * optional search query can wrap matches in <mark> elements.
 */
export interface AnsiRenderOptions {
  highlightQuery?: string;
  highlightRegex?: boolean;
}

const ANSI_COLORS: Record<string, string> = {
  '30': 'color: #1e293b;',
  '31': 'color: #f87171;',
  '32': 'color: #4ade80;',
  '33': 'color: #fbbf24;',
  '34': 'color: #60a5fa;',
  '35': 'color: #c084fc;',
  '36': 'color: #22d3ee;',
  '37': 'color: #f8fafc;',
  '90': 'color: #64748b;',
  '91': 'color: #ef4444;',
  '92': 'color: #22c55e;',
  '93': 'color: #f59e0b;',
  '94': 'color: #3b82f6;',
  '95': 'color: #a855f7;',
  '96': 'color: #06b6d4;',
  '97': 'color: #ffffff;'
};

const MARK_OPEN = '<mark class="bg-amber-400 text-slate-950 px-1 rounded font-black">';

export function escapeHtml(text: string): string {
  return text
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;');
}

function escapeRegExp(text: string): string {
  return text.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
}

function highlightText(text: string, query: string, regexMode: boolean): string {
  const trimmed = query.trim();
  if (!trimmed) return escapeHtml(text);
  try {
    const regex = regexMode
      ? new RegExp(trimmed, 'gi')
      : new RegExp(escapeRegExp(trimmed), 'gi');
    let html = '';
    let last = 0;
    let match: RegExpExecArray | null;
    while ((match = regex.exec(text)) !== null) {
      if (match[0].length === 0) {
        regex.lastIndex++;
        continue;
      }
      html += escapeHtml(text.slice(last, match.index));
      html += `${MARK_OPEN}${escapeHtml(match[0])}</mark>`;
      last = match.index + match[0].length;
    }
    return html + escapeHtml(text.slice(last));
  } catch (_e) {
    return escapeHtml(text);
  }
}

export function renderAnsi(text: string, options: AnsiRenderOptions = {}): string {
  if (!text) return '';
  const query = options.highlightQuery?.trim() ?? '';
  const regexMode = options.highlightRegex === true;
  const renderText = (segment: string): string =>
    query ? highlightText(segment, query, regexMode) : escapeHtml(segment);

  const ansi = /\x1b\[([0-9;]+)m/g;
  let html = '';
  let openSpan = false;
  let lastIndex = 0;
  let match: RegExpExecArray | null;
  while ((match = ansi.exec(text)) !== null) {
    html += renderText(text.slice(lastIndex, match.index));
    const codes = match[1].split(';');
    if (codes.includes('0')) {
      if (openSpan) {
        html += '</span>';
        openSpan = false;
      }
    } else {
      let style = '';
      let isBold = false;
      for (const code of codes) {
        if (code === '1') isBold = true;
        if (ANSI_COLORS[code]) style += ANSI_COLORS[code];
      }
      if (isBold) style += ' font-weight: 700;';
      if (style) {
        if (openSpan) html += '</span>';
        html += `<span style="${style}">`;
        openSpan = true;
      }
    }
    lastIndex = ansi.lastIndex;
  }
  html += renderText(text.slice(lastIndex));
  if (openSpan) html += '</span>';
  return html;
}
