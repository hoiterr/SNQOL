import type {
  LevelDetailResponse,
  LevelIndexEntry,
  RouteResult,
  ZoneEntry,
} from '../../server/types';
import type { ParsedProbeReport } from '../../server/probeParser';

export interface IndexResponse {
  totalMaps: number;
  rnavReady: number;
  levels: LevelIndexEntry[];
}

export interface RoadMaskPayload {
  width: number;
  height: number;
  data: Uint8Array;
}

export type ZoneCategory =
  | 'garage'
  | 'fuel'
  | 'supply'
  | 'watchtower'
  | 'upgrade'
  | 'gateway'
  | 'service'
  | 'task'
  | 'other';

export function classifyZone(zone: ZoneEntry): ZoneCategory {
  const icon = (zone.icon || '').toLowerCase();
  const types = zone.types.map((t) => t.toLowerCase());
  const label = `${zone.label} ${zone.n}`.toLowerCase();

  if (zone.gwTo || icon.includes('gateway') || types.some((t) => t.includes('gateway'))) {
    return 'gateway';
  }
  if (icon.includes('garage') || types.some((t) => t.includes('garage')) || label.includes('garage')) {
    return 'garage';
  }
  if (icon.includes('fuel') || types.some((t) => t.includes('fuel')) || label.includes('fuel')) {
    return 'fuel';
  }
  if (
    icon.includes('watchtower') ||
    icon.includes('tower') ||
    types.some((t) => t.includes('watchtower')) ||
    label.includes('watchtower')
  ) {
    return 'watchtower';
  }
  if (icon.includes('upgrade') || types.some((t) => t.includes('upgrade'))) {
    return 'upgrade';
  }
  if (
    icon.includes('service') ||
    icon.includes('trailer') ||
    types.some((t) => t.includes('trailer_store') || t.includes('resupply'))
  ) {
    return 'service';
  }
  if (zone.loads.length > 0 || zone.crafts.length > 0 || icon.includes('cargo') || icon.includes('warehouse')) {
    return 'supply';
  }
  if (zone.task || zone.contract || icon.includes('task') || icon.includes('quest')) {
    return 'task';
  }
  return 'other';
}

export const ZONE_COLORS: Record<ZoneCategory, string> = {
  garage: '#38BDF8',
  fuel: '#F59E0B',
  supply: '#10B981',
  watchtower: '#A78BFA',
  upgrade: '#F472B6',
  gateway: '#22D3EE',
  service: '#94A3B8',
  task: '#FB923C',
  other: '#64748B',
};

export const ZONE_LABELS: Record<ZoneCategory, string> = {
  garage: 'Garage',
  fuel: 'Fuel',
  supply: 'Supply',
  watchtower: 'Watchtower',
  upgrade: 'Upgrade',
  gateway: 'Gateway',
  service: 'Service',
  task: 'Task',
  other: 'Zone',
};

export async function fetchLevelIndex(): Promise<IndexResponse> {
  const res = await fetch('/api/index');
  if (!res.ok) throw new Error(`Failed to load map index (${res.status})`);
  return res.json();
}

export async function fetchLevelDetail(levelId: string): Promise<LevelDetailResponse> {
  const res = await fetch(`/api/level/${encodeURIComponent(levelId)}`);
  if (!res.ok) throw new Error(`Failed to load level ${levelId} (${res.status})`);
  return res.json();
}

export async function fetchRoadMask(levelId: string): Promise<RoadMaskPayload | null> {
  const res = await fetch(`/api/level/${encodeURIComponent(levelId)}/roadmask`);
  if (!res.ok) return null;
  const width = Number(res.headers.get('X-Grid-W') || 0);
  const height = Number(res.headers.get('X-Grid-H') || 0);
  const buf = await res.arrayBuffer();
  if (!width || !height) return null;
  return { width, height, data: new Uint8Array(buf) };
}

export async function requestRoute(params: {
  levelId: string;
  startX: number;
  startZ: number;
  goalX: number;
  goalZ: number;
  finishedQuests: string[];
  respectRoadblocks: boolean;
}): Promise<RouteResult> {
  const res = await fetch('/api/route', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(params),
  });
  if (!res.ok) {
    const errBody = await res.json().catch(() => ({}));
    throw new Error(errBody.error || `Route request failed (${res.status})`);
  }
  return res.json();
}

export async function fetchSampleProbe(): Promise<{ raw: string; parsed: ParsedProbeReport }> {
  const res = await fetch('/api/probe/sample');
  if (!res.ok) throw new Error(`Failed to load sample probe (${res.status})`);
  return res.json();
}

export async function parseProbeViaApi(raw: string): Promise<ParsedProbeReport> {
  const res = await fetch('/api/probe/parse', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ raw }),
  });
  if (!res.ok) throw new Error(`Probe parse failed (${res.status})`);
  const data = await res.json();
  return data.parsed;
}

export function formatMeters(m: number): string {
  if (!Number.isFinite(m)) return '—';
  if (m >= 1000) return `${(m / 1000).toFixed(2)} km`;
  return `${Math.round(m)} m`;
}

export function formatCurrency(amount: number): string {
  if (!amount) return '—';
  return `$${amount.toLocaleString('en-US')}`;
}
