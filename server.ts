import express from 'express';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createServer as createViteServer } from 'vite';
import {
  buildRoadMaskDownsampled,
  computeRoadRoute,
  mapBlockersWithNames,
  parseRnavBuffer,
  type ParsedRnavGrid,
} from './server/rnav';
import { parseProbeText, SAMPLE_PROBE_TEXT } from './server/probeParser';
import type {
  LevelDetailResponse,
  LevelIndexEntry,
  MissionEntry,
  QuestStage,
  WorldVehicle,
  ZoneEntry,
} from './server/types';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const ROOT_DIR = __dirname;
const DATA_DIR = path.join(ROOT_DIR, 'data');

const REGION_LABELS: Record<string, string> = {
  us_01: 'Michigan, USA',
  us_02: 'Alaska, USA',
  us_03: 'Wisconsin, USA',
  us_04: 'Yukon, Canada',
  us_06: 'Maine, USA',
  us_07: 'Tennessee, USA',
  us_09: 'Ontario, Canada',
  us_10: 'British Columbia, Canada',
  us_11: 'Scandinavia',
  us_12: 'North Carolina, USA',
  us_14: 'Austria',
  us_15: 'Quebec, Canada',
  us_16: 'Washington, USA',
  us_18: 'Region US-18',
  us_19: 'Region US-19',
  ru_02: 'Taymyr, Russia',
  ru_03: 'Kola Peninsula, Russia',
  ru_04: 'Amur, Russia',
  ru_05: 'Don, Russia',
  ru_08: 'Belozersk Glades, Central Asia',
  ru_13: 'Almaty, Kazakhstan',
  ru_17: 'Region RU-17',
  trials: 'Trials',
};

interface StringsCatalog {
  cargos: Record<string, string>;
  slots: Record<string, number>;
  quests: Record<string, string>;
  zones: Record<string, string>;
}

interface RawIndex {
  generated?: string;
  levels: Record<string, { mapX: number; mapZ: number; region: string; tasks: number; zones: number }>;
}

const rawIndex: RawIndex = JSON.parse(fs.readFileSync(path.join(DATA_DIR, 'index.json'), 'utf8'));
const levelNames: Record<string, string> = JSON.parse(
  fs.readFileSync(path.join(DATA_DIR, 'names.json'), 'utf8'),
);
const stringsCatalog: StringsCatalog = JSON.parse(
  fs.readFileSync(path.join(DATA_DIR, 'strings.json'), 'utf8'),
);
const trucksCatalog: Record<string, Array<{ id: string; x: number; z: number; kind: string; task: string; fuel: number }>> =
  JSON.parse(fs.readFileSync(path.join(DATA_DIR, 'roads', 'trucks.json'), 'utf8'));

const rnavCache = new Map<string, ParsedRnavGrid>();
const levelDetailCache = new Map<string, LevelDetailResponse>();
const contractsCache = new Map<string, unknown[]>();

const LEVEL_ID_RE = /^[a-z0-9_]+$/;

function formatVehicleName(id: string): string {
  return id
    .replace(/^(semitrailer|trailer|scout_trailer)_/, '$1 ')
    .replace(/_/g, ' ')
    .replace(/\b\w/g, (ch) => ch.toUpperCase());
}

function getRnavGrid(levelId: string): ParsedRnavGrid | null {
  if (!LEVEL_ID_RE.test(levelId)) return null;
  const cached = rnavCache.get(levelId);
  if (cached) return cached;
  const rnavPath = path.join(DATA_DIR, 'roads', `${levelId}.rnav`);
  if (!fs.existsSync(rnavPath)) return null;
  const buf = fs.readFileSync(rnavPath);
  const parsed = parseRnavBuffer(buf);
  rnavCache.set(levelId, parsed);
  return parsed;
}

function getRegionContracts(region: string): unknown[] {
  if (!LEVEL_ID_RE.test(region)) return [];
  const cached = contractsCache.get(region);
  if (cached) return cached;
  const p = path.join(DATA_DIR, 'contracts', `${region}.json`);
  if (!fs.existsSync(p)) {
    contractsCache.set(region, []);
    return [];
  }
  const parsed = JSON.parse(fs.readFileSync(p, 'utf8'));
  const arr = Array.isArray(parsed) ? parsed : Array.isArray(parsed.contracts) ? parsed.contracts : [];
  contractsCache.set(region, arr);
  return arr;
}

function resolveZoneName(z: { n?: string; label?: string; icon?: string; gwTo?: string }): string {
  if (z.gwTo && levelNames[z.gwTo]) return `Gateway to ${levelNames[z.gwTo]}`;
  if (z.label && stringsCatalog.zones[z.label]) return stringsCatalog.zones[z.label];
  if (z.n && stringsCatalog.zones[z.n]) return stringsCatalog.zones[z.n];
  const fallback = z.label || z.n || z.icon || 'Zone';
  return fallback
    .replace(/^LEVEL_[A-Z0-9_]+?_/, '')
    .replace(/_/g, ' ')
    .toLowerCase()
    .replace(/\b\w/g, (c) => c.toUpperCase());
}

function extractMissionCargoSummary(stages: unknown): MissionEntry['cargoSummary'] {
  if (!Array.isArray(stages)) return [];
  const out: MissionEntry['cargoSummary'] = [];

  const collectDelivery = (cargoId: string, count: number, zone: string) => {
    if (!cargoId) return;
    const existing = out.find((e) => e.cargoId === cargoId && e.zone === zone);
    const slots = stringsCatalog.slots[cargoId] ?? 1;
    if (existing) {
      existing.count += count;
    } else {
      out.push({
        cargoId,
        cargoName: stringsCatalog.cargos[cargoId] || cargoId,
        count,
        slots,
        zone,
      });
    }
  };

  for (const st of stages) {
    if (!st || typeof st !== 'object') continue;
    const obj = st as Record<string, unknown>;
    if (typeof obj.cargo === 'string') {
      collectDelivery(obj.cargo, Number(obj.count ?? obj.n ?? 1), String(obj.zone ?? obj.to ?? ''));
    }
    if (Array.isArray(obj.deliveries)) {
      for (const d of obj.deliveries) {
        if (!d || typeof d !== 'object') continue;
        const dm = d as Record<string, unknown>;
        const cid = String(dm.c ?? dm.cargo ?? '');
        const cnt = Number(dm.n ?? dm.count ?? 1);
        const zn = String(dm.z ?? dm.zone ?? obj.z ?? obj.zone ?? '');
        if (cid) collectDelivery(cid, cnt, zn);
      }
    }
    if (Array.isArray(obj.cargos)) {
      for (const d of obj.cargos) {
        if (!d || typeof d !== 'object') continue;
        const dm = d as Record<string, unknown>;
        const cid = String(dm.c ?? dm.cargo ?? '');
        const cnt = Number(dm.n ?? dm.count ?? 1);
        const zn = String(dm.z ?? dm.zone ?? obj.z ?? obj.zone ?? '');
        if (cid) collectDelivery(cid, cnt, zn);
      }
    }
  }
  return out;
}

function normalizeMission(
  raw: Record<string, unknown>,
  source: 'task' | 'contract',
  zoneNameById: Map<string, string>,
): MissionEntry {
  const id = String(raw.id ?? '');
  const rawName = String(raw.name ?? '');
  const displayName =
    stringsCatalog.quests[id] ||
    (rawName && stringsCatalog.quests[rawName]) ||
    rawName ||
    id;
  const giver = String(raw.giver ?? '');
  const stages = Array.isArray(raw.stages) ? (raw.stages as QuestStage[]) : [];
  const blockers = Array.isArray(raw.blockers) ? raw.blockers.map(String) : [];
  const infraTag =
    typeof raw.infra === 'string' && raw.infra.trim().length > 0
      ? raw.infra.trim()
      : raw.infra
        ? 'INFRASTRUCTURE'
        : undefined;
  return {
    id,
    name: displayName,
    kind: String(raw.kind ?? source),
    source,
    giver,
    giverName: zoneNameById.get(giver) || stringsCatalog.zones[giver] || giver,
    stages,
    blockers,
    blockerNames: blockers.map((b) => stringsCatalog.quests[b] || b),
    unlocks: Array.isArray(raw.unlocks)
      ? raw.unlocks.map((u) => {
          if (u && typeof u === 'object') {
            const uo = u as Record<string, unknown>;
            const kind = String(uo.kind ?? 'unlock');
            const zone = String(uo.z ?? '');
            return zone ? `${kind}:${zone}` : kind;
          }
          return String(u);
        })
      : [],
    infra: Boolean(raw.infra),
    infraTag,
    canStartFromMenu: source === 'contract',
    money: Number(raw.money ?? 0),
    exp: Number(raw.exp ?? 0),
    cargoSummary: extractMissionCargoSummary(stages),
  };
}

const REGION_ORDER = [
  'us_01',
  'us_02',
  'ru_02',
  'ru_03',
  'us_04',
  'us_03',
  'ru_04',
  'ru_05',
  'us_06',
  'us_07',
  'ru_08',
  'us_09',
  'us_10',
  'us_11',
  'us_12',
  'ru_13',
  'us_14',
  'us_15',
  'us_16',
  'ru_17',
  'us_18',
  'us_19',
  'trials',
];

function regionRank(region: string): number {
  const idx = REGION_ORDER.indexOf(region);
  return idx === -1 ? 999 : idx;
}

function buildLevelIndex(): LevelIndexEntry[] {
  return Object.entries(rawIndex.levels)
    .map(([id, meta]) => ({
      id,
      name: levelNames[id] || id,
      region: meta.region,
      regionLabel: REGION_LABELS[meta.region] || meta.region.toUpperCase(),
      mapX: meta.mapX,
      mapZ: meta.mapZ,
      tasks: meta.tasks,
      zones: meta.zones,
      hasRnav: fs.existsSync(path.join(DATA_DIR, 'roads', `${id}.rnav`)),
      hasMapImage: fs.existsSync(path.join(DATA_DIR, 'maps', `${id}.png`)),
    }))
    .sort((a, b) => regionRank(a.region) - regionRank(b.region) || a.id.localeCompare(b.id));
}

function loadLevelDetail(levelId: string): LevelDetailResponse | null {
  if (!LEVEL_ID_RE.test(levelId)) return null;
  const cached = levelDetailCache.get(levelId);
  if (cached) return cached;

  const levelPath = path.join(DATA_DIR, 'levels', `${levelId}.json`);
  if (!fs.existsSync(levelPath)) return null;

  const raw = JSON.parse(fs.readFileSync(levelPath, 'utf8'));
  const zoneNameById = new Map<string, string>();
  const zoneIdsOnMap = new Set<string>();

  const zones: ZoneEntry[] = (Array.isArray(raw.zones) ? raw.zones : []).map(
    (z: Record<string, unknown>) => {
      const n = String(z.n ?? '');
      const displayName = resolveZoneName({
        n,
        label: String(z.label ?? ''),
        icon: String(z.icon ?? ''),
        gwTo: String(z.gwTo ?? ''),
      });
      if (n) {
        zoneNameById.set(n, displayName);
        zoneIdsOnMap.add(n);
      }
      const loads = Array.isArray(z.loads)
        ? z.loads.map((ld: Record<string, unknown>) => {
            const c = String(ld.c ?? '');
            return {
              c,
              n: Number(ld.n ?? 0),
              displayName: stringsCatalog.cargos[c] || c,
              slots: stringsCatalog.slots[c] ?? 1,
            };
          })
        : [];
      return {
        n,
        displayName,
        x: Number(z.x ?? 0),
        z: Number(z.z ?? 0),
        sx: Number(z.sx ?? 0),
        sz: Number(z.sz ?? 0),
        icon: String(z.icon ?? ''),
        label: String(z.label ?? ''),
        show: Boolean(z.show),
        types: Array.isArray(z.types) ? z.types.map(String) : [],
        props: Array.isArray(z.props) ? z.props.map(String) : [],
        task: String(z.task ?? ''),
        contract: String(z.contract ?? ''),
        gwTo: String(z.gwTo ?? ''),
        gwZone: String(z.gwZone ?? ''),
        loads,
        crafts: Array.isArray(z.crafts) ? z.crafts : [],
      };
    },
  );

  const tasks: MissionEntry[] = (Array.isArray(raw.tasks) ? raw.tasks : []).map(
    (t: Record<string, unknown>) => normalizeMission(t, 'task', zoneNameById),
  );

  const region = String(raw.region ?? '');
  const rawContracts = getRegionContracts(region);
  const contracts: MissionEntry[] = [];
  for (const rc of rawContracts) {
    if (!rc || typeof rc !== 'object') continue;
    const obj = rc as Record<string, unknown>;
    const idStr = String(obj.id ?? '').toLowerCase();
    const levelPrefix = levelId.replace(/^level_/, '').replace(/_(new|crop)$/, '');
    const m = normalizeMission(obj, 'contract', zoneNameById);
    const stageTouchesMap = m.stages.some((st) => {
      if (Array.isArray(st.zones) && st.zones.some((z) => zoneIdsOnMap.has(String(z)))) return true;
      const listKeys: Array<keyof QuestStage> = ['deliveries', 'spawns', 'trucks', 'repairs', 'visits', 'actions'];
      for (const k of listKeys) {
        const arr = st[k];
        if (!Array.isArray(arr)) continue;
        for (const item of arr) {
          if (!item || typeof item !== 'object') continue;
          const rec = item as Record<string, unknown>;
          if (rec.m === levelId) return true;
          if (typeof rec.z === 'string' && zoneIdsOnMap.has(rec.z)) return true;
        }
      }
      return false;
    });
    const unlockTouchesMap =
      Array.isArray(obj.unlocks) &&
      obj.unlocks.some((u) => {
        if (!u || typeof u !== 'object') return false;
        const uo = u as Record<string, unknown>;
        return uo.m === levelId || (typeof uo.z === 'string' && zoneIdsOnMap.has(uo.z));
      });
    const touchesZone =
      (m.giver && zoneIdsOnMap.has(m.giver)) ||
      m.cargoSummary.some((cs) => cs.zone && zoneIdsOnMap.has(cs.zone)) ||
      stageTouchesMap ||
      unlockTouchesMap ||
      idStr.includes(levelPrefix);
    if (touchesZone) contracts.push(m);
  }

  const vehicles: WorldVehicle[] = (trucksCatalog[levelId] || []).map((v) => ({
    id: v.id,
    displayName: formatVehicleName(v.id),
    x: v.x,
    z: v.z,
    kind: v.kind,
    task: v.task || '',
    fuel: v.fuel,
  }));

  const grid = getRnavGrid(levelId);
  const totalCells = grid ? grid.gridW * grid.gridH : 0;
  const rnav = grid
    ? {
        loaded: true,
        version: grid.version,
        gridW: grid.gridW,
        gridH: grid.gridH,
        cellMeters: Number(grid.cellMeters.toFixed(2)),
        mapX: grid.mapX,
        mapZ: grid.mapZ,
        roadCells: grid.roadCells,
        offroadCells: grid.offroadCells,
        impassableCells: grid.impassableCells,
        roadCoveragePct:
          totalCells > 0 ? Number(((grid.roadCells / totalCells) * 100).toFixed(1)) : 0,
        blockers: mapBlockersWithNames(grid, stringsCatalog.quests),
      }
    : {
        loaded: false,
        version: 0,
        gridW: 0,
        gridH: 0,
        cellMeters: 0,
        mapX: Number(raw.mapX ?? 0),
        mapZ: Number(raw.mapZ ?? 0),
        roadCells: 0,
        offroadCells: 0,
        impassableCells: 0,
        roadCoveragePct: 0,
        blockers: [],
      };

  const detail: LevelDetailResponse = {
    id: levelId,
    name: levelNames[levelId] || levelId,
    region,
    regionLabel: REGION_LABELS[region] || region.toUpperCase(),
    mapX: Number(raw.mapX ?? 0),
    mapZ: Number(raw.mapZ ?? 0),
    mapHeight: Number(raw.mapHeight ?? 0),
    imageUrl: `/api/maps/${levelId}.png`,
    zones,
    missions: [...tasks, ...contracts],
    vehicles,
    rnav,
  };

  levelDetailCache.set(levelId, detail);
  return detail;
}

async function startServer() {
  const app = express();
  app.use(express.json({ limit: '2mb' }));

  const levelIndex = buildLevelIndex();

  app.get('/api/index', (_req, res) => {
    res.json({
      totalMaps: levelIndex.length,
      rnavReady: levelIndex.filter((l) => l.hasRnav).length,
      levels: levelIndex,
    });
  });

  app.get('/api/level/:id', (req, res) => {
    const detail = loadLevelDetail(req.params.id);
    if (!detail) {
      res.status(404).json({ error: 'Level not found' });
      return;
    }
    res.json(detail);
  });

  app.get('/api/level/:id/roadmask', (req, res) => {
    const grid = getRnavGrid(req.params.id);
    if (!grid) {
      res.status(404).json({ error: 'RNAV grid not found' });
      return;
    }
    const mask = buildRoadMaskDownsampled(grid, 256);
    res.setHeader('Content-Type', 'application/octet-stream');
    res.setHeader('X-Grid-W', String(mask.width));
    res.setHeader('X-Grid-H', String(mask.height));
    res.setHeader('Cache-Control', 'public, max-age=3600');
    res.send(Buffer.from(mask.data));
  });

  app.post('/api/route', (req, res) => {
    const { levelId, startX, startZ, goalX, goalZ, finishedQuests, respectRoadblocks } = req.body ?? {};
    if (
      typeof levelId !== 'string' ||
      typeof startX !== 'number' ||
      typeof startZ !== 'number' ||
      typeof goalX !== 'number' ||
      typeof goalZ !== 'number' ||
      !Number.isFinite(startX) ||
      !Number.isFinite(startZ) ||
      !Number.isFinite(goalX) ||
      !Number.isFinite(goalZ)
    ) {
      res.status(400).json({ error: 'Invalid route parameters' });
      return;
    }
    const grid = getRnavGrid(levelId);
    if (!grid) {
      res.status(404).json({ error: `RNAV grid unavailable for ${levelId}` });
      return;
    }
    const finishedSet = new Set<string>(
      Array.isArray(finishedQuests) ? finishedQuests.filter((q) => typeof q === 'string') : [],
    );
    const result = computeRoadRoute(grid, {
      levelId,
      startX,
      startZ,
      goalX,
      goalZ,
      finishedQuests: finishedSet,
      respectRoadblocks: respectRoadblocks !== false,
    });
    res.json({
      ...result,
      avoidedBlockerNames: result.avoidedBlockers.map((id) => stringsCatalog.quests[id] || id),
      crossedBuiltBlockerNames: result.crossedBuiltBlockers.map(
        (id) => stringsCatalog.quests[id] || id,
      ),
    });
  });

  app.get('/api/probe/sample', (_req, res) => {
    res.json({ raw: SAMPLE_PROBE_TEXT, parsed: parseProbeText(SAMPLE_PROBE_TEXT) });
  });

  app.post('/api/probe/parse', (req, res) => {
    const raw = typeof req.body?.raw === 'string' ? req.body.raw : '';
    res.json({ parsed: parseProbeText(raw) });
  });

  app.get('/api/maps/:file', (req, res) => {
    const file = req.params.file;
    if (!/^[a-z0-9_]+\.png$/.test(file)) {
      res.status(400).json({ error: 'Invalid map filename' });
      return;
    }
    const fullPath = path.join(DATA_DIR, 'maps', file);
    if (!fs.existsSync(fullPath)) {
      res.status(404).json({ error: 'Map image not found' });
      return;
    }
    res.setHeader('Cache-Control', 'public, max-age=86400');
    res.sendFile(fullPath);
  });

  if (process.env.NODE_ENV !== 'production') {
    // When HMR/WebSockets are disabled in middlewareMode, Vite 6's default /@vite/client
    // still attempts to open a WebSocket and throws "WebSocket closed without opened."
    // Serve a clean no-WS shim preserving all CSS and HMR module exports.
    const NO_WS_VITE_CLIENT = `
const sheetsMap = new Map();
export function updateStyle(id, content) {
  let style = sheetsMap.get(id);
  if (!style) {
    style = document.createElement('style');
    style.setAttribute('type', 'text/css');
    style.setAttribute('data-vite-dev-id', id);
    style.textContent = content;
    document.head.appendChild(style);
    sheetsMap.set(id, style);
  } else {
    style.textContent = content;
  }
}
export function removeStyle(id) {
  const style = sheetsMap.get(id);
  if (style) {
    document.head.removeChild(style);
    sheetsMap.delete(id);
  }
}
export function createHotContext() {
  return {
    data: {},
    accept() {},
    acceptExports() {},
    dispose() {},
    prune() {},
    invalidate() {},
    on() {},
    off() {},
    send() {},
  };
}
export function injectQuery(url, queryToInject) {
  if (!url.startsWith('.') && !url.startsWith('/')) return url;
  const pathname = url.replace(/[?#].*$/, '');
  const { search, hash } = new URL(url, 'http://vite.invalid');
  return pathname + '?' + queryToInject + (search ? '&' + search.slice(1) : '') + hash;
}
export class ErrorOverlay extends HTMLElement {}
`;
    app.get('/@vite/client', (_req, res) => {
      res.type('application/javascript').send(NO_WS_VITE_CLIENT);
    });

    const vite = await createViteServer({
      server: { middlewareMode: true, hmr: false, ws: false },
      appType: 'spa',
    });
    app.use(vite.middlewares);
  } else {
    const distDir = path.join(ROOT_DIR, 'dist');
    app.use(express.static(distDir));
    app.get('/{*splat}', (_req, res) => {
      res.sendFile(path.join(distDir, 'index.html'));
    });
  }

  const PORT = Number(process.env.PORT || 3000);
  app.listen(PORT, '0.0.0.0', () => {
    console.log(`SNQOL SnowRunner QoL Inspector listening on http://localhost:${PORT}`);
  });
}

startServer().catch((err) => {
  console.error('Failed to start server:', err);
  process.exit(1);
});
