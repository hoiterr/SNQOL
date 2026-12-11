export interface ProbeRootStatus {
  name: string;
  address: string;
  status: 'ok' | 'null' | 'warn';
  detail: string;
}

export interface ProbeCargoItem {
  cargoId: string;
  packed: boolean;
  nearTruck: boolean;
  distanceM: number | null;
  coords: { x: number; y: number; z: number } | null;
  source: string;
  provenance: 'LIVE_NET' | 'LIVE_COLLISION' | 'SAVE_SSL' | 'INFERRED';
}

export interface ProbeNetSlot {
  slotIndex: number;
  containerPtr: string;
  entries: number;
  cargosFound: number;
  sample: string;
}

export interface ProbePhasedBuilding {
  tag: string;
  state: string;
  built: boolean;
}

export interface ParsedProbeReport {
  valid: boolean;
  timestamp: string | null;
  buildTag: string | null;
  levelId: string | null;
  truckPos: { x: number; y: number; z: number } | null;
  trackedQuest: string | null;
  dataSource: 'LIVE_MEMORY' | 'DISK_FALLBACK' | 'UNKNOWN';
  finishedCount: number | null;
  activeCount: number | null;
  roots: ProbeRootStatus[];
  cargos: ProbeCargoItem[];
  combineTruckCargoes: string[];
  netManagerSlots: ProbeNetSlot[];
  phasedBuildings: ProbePhasedBuilding[];
  warnings: string[];
  rawLineCount: number;
}

export function parseProbeText(raw: string): ParsedProbeReport {
  const lines = raw.split(/\r?\n/);
  let timestamp: string | null = null;
  let buildTag: string | null = null;
  let levelId: string | null = null;
  let truckPos: { x: number; y: number; z: number } | null = null;
  let trackedQuest: string | null = null;
  let dataSource: 'LIVE_MEMORY' | 'DISK_FALLBACK' | 'UNKNOWN' = 'UNKNOWN';
  let finishedCount: number | null = null;
  let activeCount: number | null = null;
  let inPhasedSection = false;

  const roots: ProbeRootStatus[] = [];
  const rootMap = new Map<string, ProbeRootStatus>();
  const cargos: ProbeCargoItem[] = [];
  const combineTruckCargoes: string[] = [];
  const netManagerSlots: ProbeNetSlot[] = [];
  const phasedBuildings: ProbePhasedBuilding[] = [];
  const warnings: string[] = [];

  for (const rawLine of lines) {
    const line = rawLine.trim();
    if (!line) continue;

    // Header / timestamp / build / source / counters
    const tsMatch = line.match(/^(?:Timestamp|Generated|Captured)\s*[:=]\s*(.+)$/i);
    if (tsMatch) timestamp = tsMatch[1].trim();

    const buildMatch = line.match(/(?:SnowRunner|Build|Version)\s*[:=]\s*([A-Za-z0-9._\-\s()]+)$/i);
    if (buildMatch && !buildTag) buildTag = buildMatch[1].trim();

    if (/\bLIVE_MEMORY\b/.test(line)) dataSource = 'LIVE_MEMORY';
    else if (/\bDISK_FALLBACK\b/.test(line)) dataSource = 'DISK_FALLBACK';

    const finMatch = line.match(/\bfinished=(\d+)\b/i);
    if (finMatch) finishedCount = Number(finMatch[1]);
    const actMatch = line.match(/\bactive=(\d+)\b/i);
    if (actMatch) activeCount = Number(actMatch[1]);

    if (/^---\s*Phased Building/i.test(line) || /^\[Phased Buildings/i.test(line)) {
      inPhasedSection = true;
      continue;
    } else if (/^---/.test(line) || (/^\[/.test(line) && !/^\[\d+\]/.test(line))) {
      inPhasedSection = false;
    }
    if (inPhasedSection) {
      const taggedMatch = line.match(/tag=([^\s]+)\s+state=([^\s]+)/i);
      const kvMatch = !taggedMatch ? line.match(/^([A-Za-z0-9_.\-/]+)\s*=\s*(.+)$/) : null;
      const tag = taggedMatch ? taggedMatch[1] : kvMatch ? kvMatch[1] : null;
      const rawState = taggedMatch ? taggedMatch[2] : kvMatch ? kvMatch[2].replace(/^"|"$/g, '').trim() : null;
      if (tag && rawState && tag !== 'currentObjModelStateIdByTag' && tag !== 'managerClass') {
        const built = !/^(?:0|none|unbuilt|broken|damaged|default|initial|destroyed)$/i.test(rawState);
        phasedBuildings.push({ tag, state: rawState, built });
      }
    }

    // Level ID
    const lvlMatch = line.match(/\b(level_(?:us|ru|trial)_[a-z0-9_]+)\b/i);
    if (lvlMatch && !levelId) levelId = lvlMatch[1];

    // Tracked quest (do not cross whitespace past '=' or capture empty/keyword tokens)
    const questMatch = line.match(
      /(?:tracked[_\s]?quest\s*[:=]\s*|\btracked=|\bTracked Objective Detail\s*\()([A-Za-z0-9_]+)/i,
    );
    if (
      questMatch &&
      questMatch[1].length > 1 &&
      !/^(?:map|active|none|null)$/i.test(questMatch[1])
    ) {
      trackedQuest = questMatch[1];
    }

    // Truck / Player coordinates (ignore SpawnedCargoData world object coords)
    const posMatch = /^truck:/i.test(line)
      ? line.match(
          /\bpos\s*[:=]\s*\(?\s*([-+]?\d+(?:\.\d+)?)\s*,\s*([-+]?\d+(?:\.\d+)?)\s*,\s*([-+]?\d+(?:\.\d+)?)\s*\)?/i,
        )
      : line.match(
          /(?:truck[_\s]?pos|player[_\s]?pos|position)\s*[:=]\s*\(?\s*([-+]?\d+(?:\.\d+)?)\s*,\s*([-+]?\d+(?:\.\d+)?)\s*,\s*([-+]?\d+(?:\.\d+)?)\s*\)?/i,
        );
    if (posMatch) {
      truckPos = {
        x: Number(posMatch[1]),
        y: Number(posMatch[2]),
        z: Number(posMatch[3]),
      };
    }

    // SSL / Engine roots: skip poolOff lines so pool offsets don't shadow live pointers
    if (!/^poolOff:/i.test(line)) {
      const rootRe =
        /\b(SaveSystem|TrackedCtrl|TrackedObjectiveController|GameSession|MrNetEntityManager|MrNetEntityMgr|NetEntityMgr|ActiveTruck|WorldRoot|SaveObject|ObjStorage)\b\s*[:=]\s*((?:0x)?[0-9a-fA-F]{8,16})(?:\s*\(([^)]*)\)|\s*\|\s*([^\r\n]+))?/g;
      let rm: RegExpExecArray | null;
      while ((rm = rootRe.exec(line)) !== null) {
        const name = rm[1];
        const rawAddr = rm[2];
        const addr = /^0x/i.test(rawAddr) ? rawAddr : `0x${rawAddr}`;
        const parenStatus = (rm[3] || '').trim();
        const pipeTail = (rm[4] || '').trim().replace(/^[\s\-:|]+/, '');
        const rest = parenStatus || pipeTail;
        const isNull = /^0x0+$/i.test(addr);
        const isWarn =
          /^none$/i.test(parenStatus) || /stale|fail|missing|invalid|timeout/i.test(rest);
        const entry: ProbeRootStatus = {
          name,
          address: addr,
          status: isNull ? 'null' : isWarn ? 'warn' : 'ok',
          detail: rest || (isNull ? 'Null pointer' : 'Resolved'),
        };
        if (!rootMap.has(name)) {
          rootMap.set(name, entry);
          roots.push(entry);
        }
      }
    }

    // MrNetEntityManager slot diagnostics: supports SAMPLE_PROBE_TEXT + live containerClass=... lines
    const slotMatch =
      line.match(/slot\[(\d+)\].*?(0x[0-9a-fA-F]+).*?entries\s*=\s*(\d+)(?:.*?cargos?\s*=\s*(\d+))?(.*)/i) ||
      line.match(
        /containerClass=([^\s]+).*?ok=(\d+).*?entries\s*=\s*(\d+)(?:.*?matched(?:Entities|Spawned)\s*=\s*(\d+))?(.*)/i,
      );
    if (slotMatch) {
      const isLiveDiag = /^containerClass=/i.test(slotMatch[0]);
      netManagerSlots.push({
        slotIndex: isLiveDiag ? netManagerSlots.length : Number(slotMatch[1]),
        containerPtr: slotMatch[2],
        entries: Number(slotMatch[3]),
        cargosFound: slotMatch[4] ? Number(slotMatch[4]) : 0,
        sample: isLiveDiag ? `${slotMatch[1]} ${(slotMatch[5] || '').trim()}`.trim() : (slotMatch[5] || '').trim(),
      });
    }

    // combine::TRUCK_CARGOES entries (supports both SAMPLE_PROBE_TEXT & live DumpLiveSslProbe)
    if (/TRUCK_CARGOES/i.test(line) || /\bhudCargoSlots=/i.test(line)) {
      const cargoMatches = line.match(/\bCargo[A-Z][A-Za-z0-9_]+\b/g);
      if (cargoMatches) {
        for (const c of cargoMatches) combineTruckCargoes.push(c);
      }
    }

    // Cargo rows: supports both SAMPLE_PROBE_TEXT and live SpawnedCargoData / Carried lines
    const isDiagNoise =
      /TRUCK_CARGOES|^\+[0-9a-fA-F]+\s*->|\bhudCargoSlots=|\bslot\[\d+\]:|\bonTruck inferred:|\bheld inferred:/i.test(
        line,
      );
    const isRealCargoLine =
      !isDiagNoise &&
      (/^\[\d+\]\s*(?:obj=|cls=)/i.test(line) || /\bminDist=/i.test(line) || !line.startsWith('['));
    const cargoMatch = isRealCargoLine ? line.match(/\b(Cargo[A-Z][A-Za-z0-9_]+)\b/) : null;
    if (cargoMatch) {
      const cargoId = cargoMatch[1];
      const packedNum = line.match(/\bpacked\s*=\s*(\d+)/i);
      const looseNum = line.match(/\bloose\s*=\s*(\d+)/i);
      const hasNonLooseSlot = /\bslot=(?!\(loose\))[^\s]+/i.test(line);
      const packed = packedNum
        ? Number(packedNum[1]) > 0
        : hasNonLooseSlot ||
          (/\bpacked\b|\bon[_\s]?truck\b|\battached\b/i.test(line) &&
            !/\bloose\b|\bunpacked\b|\bslot=\(loose\)/i.test(line));
      const distMatch = line.match(/\b(?:minDist|dist|d)\s*[:=]\s*([-+]?\d+(?:\.\d+)?)\s*m?/i);
      const distanceM = distMatch ? Number(distMatch[1]) : null;
      const coordMatch = line.match(
        /\(\s*([-+]?\d+(?:\.\d+)?)\s*,\s*([-+]?\d+(?:\.\d+)?)\s*,\s*([-+]?\d+(?:\.\d+)?)\s*\)/,
      );
      const coords = coordMatch
        ? { x: Number(coordMatch[1]), y: Number(coordMatch[2]), z: Number(coordMatch[3]) }
        : null;
      const nearTruck =
        packed ||
        (looseNum && Number(looseNum[1]) > 0) ||
        (distanceM !== null ? distanceM <= 25 : /\bnear\b/i.test(line));
      const source = /net|slot\[8\]|^\[\d+\]\s*cls=/i.test(line)
        ? 'MrNetEntityManager[8]'
        : /SpawnedCargoData|TruckCollision/i.test(line)
          ? 'TruckCollisionController[30]'
          : /save|ssl/i.test(line)
            ? 'SaveSystem'
            : 'WorldScan';
      const provenance: ProbeCargoItem['provenance'] =
        source === 'MrNetEntityManager[8]'
          ? 'LIVE_NET'
          : source === 'TruckCollisionController[30]'
            ? 'LIVE_COLLISION'
            : source === 'SaveSystem'
              ? 'SAVE_SSL'
              : 'INFERRED';
      cargos.push({ cargoId, packed, nearTruck, distanceM, coords, source, provenance });
    }

    // Explicit warnings/errors
    if (/^(?:WARN|ERROR|FAIL)\b/i.test(line) || /\[WARN\]|\[ERR\]/i.test(line)) {
      warnings.push(line);
    }
  }

  // Synthesize actionable diagnostics if missing key roots
  for (const r of roots) {
    if (r.status === 'null') {
      warnings.push(`${r.name} resolved to null (${r.address}) — check memory offset table for current game build.`);
    }
  }

  if (
    dataSource === 'UNKNOWN' &&
    (roots.some((r) => r.status === 'ok') ||
      netManagerSlots.length > 0 ||
      phasedBuildings.length > 0 ||
      cargos.some((c) => c.provenance === 'LIVE_NET' || c.provenance === 'LIVE_COLLISION'))
  ) {
    dataSource = 'LIVE_MEMORY';
  }

  const valid =
    lines.some((l) => l.trim().length > 0) &&
    (roots.length > 0 || cargos.length > 0 || levelId !== null || netManagerSlots.length > 0);

  return {
    valid,
    timestamp,
    buildTag,
    levelId,
    truckPos,
    trackedQuest,
    dataSource,
    finishedCount,
    activeCount,
    roots,
    cargos,
    combineTruckCargoes,
    netManagerSlots,
    phasedBuildings,
    warnings,
    rawLineCount: lines.length,
  };
}

export const SAMPLE_PROBE_TEXT = `VXNQRQoL Memory Probe Dump
Timestamp: 2026-04-12 21:44:18 UTC
Build: SnowRunner Steam 1465360 (26218478)
Level: level_us_01_01
TrackedQuest: US_01_01_BUILD_A_BRIDGE_OBJ
TruckPos: (142.8, 18.4, -296.5)

[SSL Roots]
SaveSystem       = 0x000001E8A4201900 | level=level_us_01_01 finished=14
TrackedCtrl      = 0x000001E8B9124C40 | active=US_01_01_BUILD_A_BRIDGE_OBJ stage=0
GameSession      = 0x000001E89C004120 | trucks=3 activeIdx=0
MrNetEntityMgr   = 0x000001E8A1108840 | slots=16 cargoContainerSlot=8
ActiveTruck      = 0x000001E8C8402100 | gmc_9500 fuel=184.2/240.0

[MrNetEntityManager Slots]
slot[0] container=0x000001E8A1109010 entries=3 cargos=0 (trucks)
slot[4] container=0x000001E8A11092A0 entries=6 cargos=0 (trailers)
slot[8] container=0x000001E8A11098F0 entries=5 cargos=4 (world + packed cargos)

[Detected Onboard & Nearby Cargos]
CargoMetalPlanks   packed   dist=1.4m  pos=(143.1, 19.2, -297.8) source=MrNetEntityManager[8]
CargoWoodenPlanks  packed   dist=2.8m  pos=(141.9, 19.2, -299.1) source=MrNetEntityManager[8]
CargoWoodenPlanks  loose    dist=6.2m  pos=(148.6, 18.6, -294.2) source=MrNetEntityManager[8]
CargoConcreteBlocks loose   dist=19.4m pos=(161.2, 18.1, -302.0) source=MrNetEntityManager[8]

[combine::TRUCK_CARGOES]
TRUCK_CARGOES[0]: CargoMetalPlanks, CargoWoodenPlanks

--- Phased Buildings (ModelsPhaseBuildingManager) ---
US_01_01_WOODEN_BRIDGE_TSK = built_stage_1
US_01_01_BUILD_A_BRIDGE_OBJ = 0
`;
