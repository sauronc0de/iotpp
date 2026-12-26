// Building blocks shared by several pages.
import { html, useState } from '/vendor/preact.js';
import { useStore, useLive, lastValue, state } from '../store.js';
import { api, command } from '../api.js';
import { toast } from '../components/toasts.js';
import { Icon } from '../components/icons.js';
import { DeviceAvatar, PeripheralIcon, StatusBadges, Badge } from '../components/ui.js';
import { TimeChart, Sparkline } from '../components/chart.js';
import { SEVERITY, ago, signalsOf, formatSignal, colorFor, deviceName } from '../schema.js';

// Execute a DEX command with user feedback. Returns the hub's result object.
export async function run(key, cmd, peripheral = null, data = undefined, success = null) {
  try {
    const result = await command(key, cmd, peripheral, data);
    if (!result.ok) {
      const why = result.timeout ? result.error : (result.result || []).join(', ') || result.decodeError || 'failed';
      toast({ severity: 'error', title: `${cmd} failed`, detail: `${deviceName(key)}: ${why}`, ttl: 7000 });
    } else if (success) toast({ severity: 'success', title: success, detail: deviceName(key) });
    return result;
  } catch (error) {
    toast({ severity: 'error', title: `${cmd} rejected`, detail: error.message, ttl: 8000 });
    return { ok: false, error: error.message };
  }
}

export function EventRow({ event, onAck }) {
  const sev = SEVERITY[event.severity] || SEVERITY.info;
  return html`<div class=${`event ${event.severity} ${event.acked ? '' : 'unacked'}`} style=${`--tone: var(--${sev.tone})`}>
    <div class="ico"><${Icon} name=${sev.icon} size=${17} /></div>
    <div>
      <div class="t">${event.title}</div>
      <div class="small muted"><a href=${`#/device/${encodeURIComponent(event.device)}`}>${event.detail || deviceName(event.device)}</a></div>
    </div>
    <div class="row small faint">
      <span title=${new Date(event.ts).toLocaleString()}>${ago(event.ts)}</span>
      ${!event.acked && onAck ? html`<button class="btn ghost icon" title="Acknowledge" onClick=${() => onAck(event)}><${Icon} name="check" size=${15} /></button>` : null}
    </div>
  </div>`;
}

export function LiveTile({ signal, selected, onClick }) {
  useLive();
  const last = lastValue(signal.id);
  return html`<div class=${`live-value ${selected ? 'on' : ''}`} onClick=${onClick}
      style=${selected ? `border-color:${colorFor(signal.id)}` : ''} title=${last ? new Date(last.t).toLocaleString() : ''}>
    <div class="l">${signal.label}</div>
    <div class="v num">${last ? formatSignal(signal, last.v) : '—'}</div>
  </div>`;
}

// Primary signals as a compact table: one row per label prefix ("Channel 1"),
// one column per last label part ("Current"). Built for small screens.
export function splitLabel(label) {
  const at = label.lastIndexOf(' › ');
  return at < 0 ? ['', label] : [label.slice(0, at), label.slice(at + 3)];
}

// Row name of a summary table; with `editable`, click to rename it on the hub.
function RowName({ signal, editable }) {
  const [editing, setEditing] = useState(false);
  const [draft, setDraft] = useState('');
  const shown = splitLabel(signal.label)[0];
  const original = splitLabel(signal.baseLabel || signal.label)[0];
  if (!editable) return html`<th>${shown}</th>`;
  const save = async () => {
    const labels = structuredClone(state.devices[signal.device]?.labels || {});
    const names = (labels[signal.peripheral] ||= {});
    const name = draft.trim();
    if (name && name !== original) names[original] = name; else delete names[original];
    try {
      await api(`/devices/${encodeURIComponent(signal.device)}`, { method: 'PATCH', body: { labels } });
      setEditing(false);
    } catch (error) { toast({ severity: 'error', title: 'Rename failed', detail: error.message, ttl: 7000 }); }
  };
  return editing
    ? html`<th><input class="row-name" value=${draft} placeholder=${original} autofocus
        onInput=${(e) => setDraft(e.target.value)} onBlur=${save}
        onKeyDown=${(e) => { if (e.key === 'Enter') e.target.blur(); if (e.key === 'Escape') setEditing(false); }} /></th>`
    : html`<th class="row-name" title=${`${original} · click to rename`} onClick=${() => { setDraft(shown); setEditing(true); }}>
        ${shown}<${Icon} name="edit" size=${11} /></th>`;
}

export function SummaryTable({ signals, editable = false }) {
  useLive();
  const rows = new Map();
  const columns = [];
  for (const s of signals) {
    const [row, column] = splitLabel(s.label);
    if (!columns.includes(column)) columns.push(column);
    if (!rows.has(row)) rows.set(row, new Map());
    rows.get(row).set(column, s);
  }
  const named = [...rows.keys()].some((r) => r);
  return html`<table class="summary">
    <thead><tr>${named ? html`<th></th>` : null}${columns.map((c) => html`<th>${c}</th>`)}</tr></thead>
    <tbody>${[...rows].map(([row, cells]) => html`<tr>
      ${named ? html`<${RowName} signal=${[...cells.values()][0]} editable=${editable && !row.startsWith('Total')} />` : null}
      ${columns.map((c) => { const s = cells.get(c); const last = s && lastValue(s.id);
        return html`<td class="num" title=${last ? new Date(last.t).toLocaleString() : ''}>${s && last ? formatSignal(s, last.v) : '—'}</td>`; })}
    </tr>`)}</tbody>
  </table>`;
}

// Charts for a set of signals: one chart per unit (or per enum) so scales make sense.
export function groupSignals(signals) {
  const groups = new Map();
  for (const s of signals) {
    const key = s.kind === 'number' ? `u:${s.unit || ''}` : `e:${s.enum || s.kind}:${s.id}`;
    if (!groups.has(key)) groups.set(key, []);
    groups.get(key).push(s);
  }
  return [...groups.values()];
}

export function SignalCharts({ signals, range, height = 240, compactLabels = false, columns = 'two' }) {
  const { theme } = useStore();
  if (!signals.length) return null;
  return html`<div class=${`grid ${columns}`}>${groupSignals(signals).map((group) => {
    const unit = group[0].kind === 'number' ? group[0].unit || 'No unit' : group[0].label;
    const prepared = compactLabels ? group.map((s) => ({ ...s, chartLabel: s.label })) : group;
    return html`<div class="card" key=${group.map((s) => s.id).join('-')}>
      <div class="card-head"><h3>${unit}</h3><div class="spacer"></div><span class="faint small">${group.length} signal${group.length > 1 ? 's' : ''}</span></div>
      <${TimeChart} signals=${prepared} range=${range} height=${height} theme=${theme} />
    </div>`;
  })}</div>`;
}

export function DeviceCard({ device }) {
  useStore();
  const alert = device.status?.notifications?.length || device.peripherals.some((p) => p.status?.notifications?.length);
  return html`<a class=${`card link ${device.online ? '' : 'offline'} ${alert ? 'alert' : ''}`} href=${`#/device/${encodeURIComponent(device.key)}`}>
    <div class="card-head">
      <span class=${`dot ${device.online ? 'on' : 'off'}`}></span>
      <${DeviceAvatar} device=${device} size=${36} />
      <div class="grow" style="min-width:0">
        <h2 style="white-space:nowrap;overflow:hidden;text-overflow:ellipsis">${device.name || device.mac || device.key}</h2>
        <div class="small faint mono">${device.mac ? `${device.mac} · ` : ''}${device.addressLost ? 'address lost' : `${device.host}:${device.port}`}${device.firmware ? ` · fw ${device.firmware}` : ''}</div>
      </div>
      <${StatusBadges} status=${device.status} />
    </div>
    <div class="stack">
      ${device.peripherals.map((p) => html`<${PeripheralSummary} device=${device} p=${p} />`)}
      ${!device.peripherals.length ? html`<span class="faint small">No peripherals reported yet</span>` : null}
    </div>
    <div class="row between small faint" style="margin-top:12px">
      <span>Seen ${ago(device.lastSeen)}</span><span>${device.samples.toLocaleString()} samples</span>
    </div>
  </a>`;
}

function PeripheralSummary({ device, p }) {
  const all = signalsOf(device.key, p.id);
  const primary = all.filter((s) => s.primary);
  const signals = all.filter((s) => s.kind !== 'number' || s.unit).slice(0, 3);
  return html`<div class="subcard">
    <div class="row between">
      <span class="peripheral-chip"><${PeripheralIcon} p=${p} size=${20} />${p.typeName || 'Unknown'} #${p.id}</span>
      <${StatusBadges} status=${p.status} />
    </div>
    ${primary.length ? html`<div style="margin-top:8px"><${SummaryTable} signals=${primary} /></div>`
    : signals.length ? html`<div class="grid" style="grid-template-columns:repeat(${signals.length},1fr);gap:8px;margin-top:8px">
      ${signals.map((s) => html`<${MiniSignal} signal=${s} />`)}</div>` : null}
  </div>`;
}

function MiniSignal({ signal }) {
  useLive();
  const last = lastValue(signal.id);
  return html`<div style="min-width:0">
    <div class="small faint" style="white-space:nowrap;overflow:hidden;text-overflow:ellipsis">${signal.label}</div>
    <div class="num">${last ? formatSignal(signal, last.v) : '—'}</div>
    ${signal.kind === 'number' ? html`<${Sparkline} id=${signal.id} />` : null}
  </div>`;
}

export const peripheralOptions = (device) => device?.peripherals.map((p) => [p.id, `${p.typeName || 'Unknown'} #${p.id}`]) ?? [];
export const devicesSorted = () => Object.values(state.devices).sort((a, b) => (a.name || a.key).localeCompare(b.name || b.key));
export { Badge };
