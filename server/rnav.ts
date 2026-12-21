import type { RoadBlockerInfo, RoutePoint, RouteResult } from './types';

interface AStarScratch {
  stamp: number;
  seen: Uint32Array;
  closed: Uint32Array;
  gScore: Float32Array;
  cameFrom: Int32Array;
  heap: BinaryMinHeap;
}

export interface ParsedRnavGrid {
  version: number;
  gridW: number;
  gridH: number;
  cellMeters: number;
  invCellMeters: number;
  mapX: number;
  mapZ: number;
  halfMapX: number;
  halfMapZ: number;
  cells: Uint8Array;
  baseCosts: Float32Array;
  searchBaseCosts: Float32Array;
  minCellCost: number;
  roadCells: number;
  offroadCells: number;
  impassableCells: number;
  blockers: Array<{
    index: number;
    x: number;
    z: number;
    radius: number;
    questId: string;
    questIdLower: string;
    deckCells: Int32Array;
  }>;
  layerCache: Map<string, TerrainCostLayer>;
  routeCache: Map<string, RouteResult>;
  scratch: AStarScratch;
}

interface TerrainCostLayer {
  hardCosts: Float32Array;
  softCosts: Float32Array;
  blockerTags: Uint8Array;
  builtBridgeTags: Uint8Array;
  activeBlockers: number[];
}

const OFFROAD_SCALE = 2.0;
const BUILT_BRIDGE_DECK_COST = 1.2;
const BLOCKER_PAD_METERS = 36.0;
const BLOCKER_CORE_SOFT_PENALTY = 60.0;
const BLOCKER_OFFROAD_PAD_PENALTY = 400.0;
const MAX_LAYER_CACHE = 24;
const MAX_ROUTE_CACHE = 128;

// 8-way neighbor offsets and step multipliers
const DX = [1, -1, 0, 0, 1, 1, -1, -1];
const DZ = [0, 0, 1, -1, 1, -1, 1, -1];
const STEP_MULT = [1, 1, 1, 1, Math.SQRT2, Math.SQRT2, Math.SQRT2, Math.SQRT2];

class BinaryMinHeap {
  private nodes: Int32Array;
  private fVals: Float32Array;
  public size = 0;

  constructor(initialCapacity = 4096) {
    this.nodes = new Int32Array(initialCapacity);
    this.fVals = new Float32Array(initialCapacity);
  }

  reset(): void {
    this.size = 0;
  }

  push(node: number, f: number): void {
    if (this.size >= this.nodes.length) {
      const nextCap = this.nodes.length * 2;
      const nextNodes = new Int32Array(nextCap);
      const nextF = new Float32Array(nextCap);
      nextNodes.set(this.nodes);
      nextF.set(this.fVals);
      this.nodes = nextNodes;
      this.fVals = nextF;
    }
    let i = this.size++;
    this.nodes[i] = node;
    this.fVals[i] = f;
    while (i > 0) {
      const parent = (i - 1) >> 1;
      if (this.fVals[parent] <= this.fVals[i]) break;
      const tn = this.nodes[parent];
      const tf = this.fVals[parent];
      this.nodes[parent] = this.nodes[i];
      this.fVals[parent] = this.fVals[i];
      this.nodes[i] = tn;
      this.fVals[i] = tf;
      i = parent;
    }
  }

  pop(): number {
    const top = this.nodes[0];
    this.size--;
    if (this.size > 0) {
      this.nodes[0] = this.nodes[this.size];
      this.fVals[0] = this.fVals[this.size];
      let i = 0;
      while (true) {
        const l = (i << 1) + 1;
        const r = l + 1;
        let smallest = i;
        if (l < this.size && this.fVals[l] < this.fVals[smallest]) smallest = l;
        if (r < this.size && this.fVals[r] < this.fVals[smallest]) smallest = r;
        if (smallest === i) break;
        const tn = this.nodes[i];
        const tf = this.fVals[i];
        this.nodes[i] = this.nodes[smallest];
        this.fVals[i] = this.fVals[smallest];
        this.nodes[smallest] = tn;
        this.fVals[smallest] = tf;
        i = smallest;
      }
    }
    return top;
  }
}

function pointToSegDist(
  px: number,
  pz: number,
  ax: number,
  az: number,
  bx: number,
  bz: number,
): number {
  const dx = bx - ax;
  const dz = bz - az;
  const lenSq = dx * dx + dz * dz;
  if (lenSq <= 1e-5) return Math.hypot(px - ax, pz - az);
  const t = Math.max(0, Math.min(1, ((px - ax) * dx + (pz - az) * dz) / lenSq));
  return Math.hypot(px - (ax + t * dx), pz - (az + t * dz));
}

function precomputeBlockerDecks(grid: ParsedRnavGrid): void {
  const SECTORS = 24;
  const TWO_PI = Math.PI * 2;
  const deckHalfWidth = Math.max(grid.cellMeters * 1.45, 6.0);

  interface SectorHit {
    valid: boolean;
    dist: number;
    wx: number;
    wz: number;
    ux: number;
    uz: number;
  }

  for (const rb of grid.blockers) {
    const [cx, cz] = worldToCell(grid, rb.x, rb.z);

    const scanRing = (rMin: number, rMax: number, roadOnly: boolean): SectorHit[] => {
      const sectors: SectorHit[] = Array.from({ length: SECTORS }, () => ({
        valid: false,
        dist: Infinity,
        wx: 0,
        wz: 0,
        ux: 0,
        uz: 0,
      }));
      const cr = Math.max(2, Math.ceil(rMax * grid.invCellMeters));
      const rMinSq = rMin * rMin;
      const rMaxSq = rMax * rMax;

      for (let dz = -cr; dz <= cr; dz++) {
        const nz = cz + dz;
        if (nz < 0 || nz >= grid.gridH) continue;
        const rowBase = nz * grid.gridW;
        for (let dx = -cr; dx <= cr; dx++) {
          const nx = cx + dx;
          if (nx < 0 || nx >= grid.gridW) continue;
          const v = grid.cells[rowBase + nx];
          if (v === 0) continue;
          if (roadOnly && v > 30) continue;
          const wp = cellToWorld(grid, nx, nz);
          const ex = wp.x - rb.x;
          const ez = wp.z - rb.z;
          const dSq = ex * ex + ez * ez;
          if (dSq < rMinSq || dSq > rMaxSq) continue;
          const dist = Math.sqrt(dSq);
          let ang = Math.atan2(ez, ex);
          if (ang < 0) ang += TWO_PI;
          const sec = Math.max(0, Math.min(SECTORS - 1, Math.floor((ang / TWO_PI) * SECTORS)));
          if (dist < sectors[sec].dist) {
            sectors[sec] = {
              valid: true,
              dist,
              wx: wp.x,
              wz: wp.z,
              ux: ex / Math.max(dist, 1e-4),
              uz: ez / Math.max(dist, 1e-4),
            };
          }
        }
      }
      return sectors;
    };

    const findBestPair = (sectors: SectorHit[]): [number, number] | null => {
      let bestA = -1;
      let bestB = -1;
      let bestScore = Infinity;
      for (let i = 0; i < SECTORS; i++) {
        if (!sectors[i].valid) continue;
        for (let j = i + 1; j < SECTORS; j++) {
          if (!sectors[j].valid) continue;
          const dot = sectors[i].ux * sectors[j].ux + sectors[i].uz * sectors[j].uz;
          if (dot > -0.25) continue;
          const centerDist = pointToSegDist(
            rb.x,
            rb.z,
            sectors[i].wx,
            sectors[i].wz,
            sectors[j].wx,
            sectors[j].wz,
          );
          if (centerDist > Math.max(rb.radius * 0.9, 18.0)) continue;
          const score =
            sectors[i].dist + sectors[j].dist + (1.0 + dot) * 45.0 + centerDist * 1.2;
          if (score < bestScore) {
            bestScore = score;
            bestA = i;
            bestB = j;
          }
        }
      }
      return bestA >= 0 && bestB >= 0 ? [bestA, bestB] : null;
    };

    const innerR = Math.max(4.0, rb.radius * 0.65);
    let sectors = scanRing(innerR, rb.radius + 26.0, true);
    let pair = findBestPair(sectors);
    if (!pair) {
      sectors = scanRing(innerR, rb.radius + 46.0, true);
      pair = findBestPair(sectors);
    }
    if (!pair) {
      sectors = scanRing(innerR, rb.radius + 32.0, false);
      pair = findBestPair(sectors);
    }

    const deckSet = new Set<number>();
    const addCapsule = (ax: number, az: number, bx: number, bz: number, halfW: number) => {
      const [x0Raw, z0Raw] = worldToCell(grid, Math.min(ax, bx) - halfW, Math.min(az, bz) - halfW);
      const [x1Raw, z1Raw] = worldToCell(grid, Math.max(ax, bx) + halfW, Math.max(az, bz) + halfW);
      const x0 = Math.min(x0Raw, x1Raw);
      const x1 = Math.max(x0Raw, x1Raw);
      const z0 = Math.min(z0Raw, z1Raw);
      const z1 = Math.max(z0Raw, z1Raw);
      for (let nz = z0; nz <= z1; nz++) {
        const rowBase = nz * grid.gridW;
        for (let nx = x0; nx <= x1; nx++) {
          const wp = cellToWorld(grid, nx, nz);
          if (pointToSegDist(wp.x, wp.z, ax, az, bx, bz) <= halfW) {
            deckSet.add(rowBase + nx);
          }
        }
      }
    };

    if (pair) {
      const [bestA, bestB] = pair;
      const a = sectors[bestA];
      const b = sectors[bestB];
      const ext = grid.cellMeters * 1.15;
      const ax = a.wx + a.ux * ext;
      const az = a.wz + a.uz * ext;
      const bx = b.wx + b.ux * ext;
      const bz = b.wz + b.uz * ext;
      const chordDist = pointToSegDist(rb.x, rb.z, ax, az, bx, bz);
      if (chordDist <= Math.max(rb.radius * 0.45, 8.0)) {
        addCapsule(ax, az, bx, bz, deckHalfWidth);
      } else {
        addCapsule(ax, az, rb.x, rb.z, deckHalfWidth);
        addCapsule(rb.x, rb.z, bx, bz, deckHalfWidth);
      }
      for (let s = 0; s < SECTORS; s++) {
        if (!sectors[s].valid || s === bestA || s === bestB) continue;
        if (sectors[s].dist > rb.radius + 16.0) continue;
        const dotA = sectors[s].ux * a.ux + sectors[s].uz * a.uz;
        const dotB = sectors[s].ux * b.ux + sectors[s].uz * b.uz;
        if (dotA < 0.25 && dotB < 0.25) {
          addCapsule(
            sectors[s].wx + sectors[s].ux * ext,
            sectors[s].wz + sectors[s].uz * ext,
            rb.x,
            rb.z,
            deckHalfWidth,
          );
          break;
        }
      }
    } else {
      const coreR = Math.max(6.0, rb.radius * 0.7);
      const cr = Math.max(1, Math.ceil(coreR * grid.invCellMeters));
      const coreRSq = coreR * coreR;
      for (let dz = -cr; dz <= cr; dz++) {
        const nz = cz + dz;
        if (nz < 0 || nz >= grid.gridH) continue;
        const rowBase = nz * grid.gridW;
        for (let dx = -cr; dx <= cr; dx++) {
          const nx = cx + dx;
          if (nx < 0 || nx >= grid.gridW) continue;
          const idx = rowBase + nx;
          if (grid.cells[idx] === 0) continue;
          const wp = cellToWorld(grid, nx, nz);
          const ex = wp.x - rb.x;
          const ez = wp.z - rb.z;
          if (ex * ex + ez * ez <= coreRSq) deckSet.add(idx);
        }
      }
    }

    rb.deckCells = Int32Array.from(deckSet);
  }
}

export function parseRnavBuffer(buf: Buffer): ParsedRnavGrid {
  if (buf.byteLength < 30) {
    throw new Error(`RNAV buffer too small (${buf.byteLength} bytes)`);
  }
  const magic = buf.subarray(0, 4).toString('ascii');
  if (magic !== 'RNAV') {
    throw new Error(`Invalid RNAV magic: "${magic}"`);
  }

  let off = 4;
  const version = buf.readUInt32LE(off); off += 4;
  if (version !== 1 && version !== 2) {
    throw new Error(`Unsupported RNAV version: ${version}`);
  }
  const gridW = buf.readUInt16LE(off); off += 2;
  const gridH = buf.readUInt16LE(off); off += 2;
  const cellMeters = buf.readFloatLE(off); off += 4;
  const mapX = buf.readFloatLE(off); off += 4;
  const mapZ = buf.readFloatLE(off); off += 4;
  const blockerCount = buf.readUInt16LE(off); off += 2;
  const rleLen = buf.readUInt32LE(off); off += 4;

  if (gridW === 0 || gridH === 0 || gridW > 2048 || gridH > 2048) {
    throw new Error(`Invalid RNAV grid dimensions: ${gridW}x${gridH}`);
  }
  if (!(cellMeters > 0) || !(mapX > 0) || !(mapZ > 0)) {
    throw new Error(`Invalid RNAV scale: cellMeters=${cellMeters}, map=${mapX}x${mapZ}`);
  }

  const blockers: ParsedRnavGrid['blockers'] = [];
  for (let i = 0; i < blockerCount; i++) {
    if (off + 14 > buf.byteLength) {
      throw new Error(`Truncated RNAV blocker entry ${i}`);
    }
    const x = buf.readFloatLE(off); off += 4;
    const z = buf.readFloatLE(off); off += 4;
    const radius = buf.readFloatLE(off); off += 4;
    const qlen = buf.readUInt16LE(off); off += 2;
    if (off + qlen > buf.byteLength) {
      throw new Error(`Truncated RNAV blocker questId ${i}`);
    }
    const questId = buf.subarray(off, off + qlen).toString('utf8');
    off += qlen;
    blockers.push({
      index: i,
      x,
      z,
      radius,
      questId,
      questIdLower: questId.toLowerCase(),
      deckCells: new Int32Array(0),
    });
  }

  if (off + rleLen > buf.byteLength) {
    throw new Error(`Truncated RNAV RLE payload (need ${rleLen}, have ${buf.byteLength - off})`);
  }

  const totalCells = gridW * gridH;
  const cells = new Uint8Array(totalCells);
  let writePos = 0;
  const rleEnd = off + rleLen;
  while (off + 1 < rleEnd && writePos < totalCells) {
    const run = buf[off++];
    const val = buf[off++];
    const count = Math.min(run, totalCells - writePos);
    cells.fill(val, writePos, writePos + count);
    writePos += count;
  }

  const baseCosts = new Float32Array(totalCells);
  const searchBaseCosts = new Float32Array(totalCells);
  let minCellCost = Infinity;
  let roadCells = 0;
  let offroadCells = 0;
  let impassableCells = 0;

  for (let i = 0; i < totalCells; i++) {
    const v = cells[i];
    if (v === 0) {
      baseCosts[i] = 0;
      searchBaseCosts[i] = 0;
      impassableCells++;
    } else {
      const cost = v * 0.1;
      baseCosts[i] = cost;
      searchBaseCosts[i] = v > 30 ? cost * OFFROAD_SCALE : cost;
      if (cost < minCellCost) minCellCost = cost;
      if (v <= 30) {
        roadCells++;
      } else {
        offroadCells++;
      }
    }
  }
  if (!Number.isFinite(minCellCost)) minCellCost = 1.0;

  const grid: ParsedRnavGrid = {
    version,
    gridW,
    gridH,
    cellMeters,
    invCellMeters: 1.0 / cellMeters,
    mapX,
    mapZ,
    halfMapX: mapX * 0.5,
    halfMapZ: mapZ * 0.5,
    cells,
    baseCosts,
    searchBaseCosts,
    minCellCost,
    roadCells,
    offroadCells,
    impassableCells,
    blockers,
    layerCache: new Map(),
    routeCache: new Map(),
    scratch: {
      stamp: 0,
      seen: new Uint32Array(totalCells),
      closed: new Uint32Array(totalCells),
      gScore: new Float32Array(totalCells),
      cameFrom: new Int32Array(totalCells),
      heap: new BinaryMinHeap(4096),
    },
  };
  precomputeBlockerDecks(grid);
  return grid;
}

export function worldToCell(grid: ParsedRnavGrid, wx: number, wz: number): [number, number] {
  const ix = Math.max(0, Math.min(grid.gridW - 1, Math.floor((wx + grid.halfMapX) * grid.invCellMeters)));
  const iz = Math.max(0, Math.min(grid.gridH - 1, Math.floor((wz + grid.halfMapZ) * grid.invCellMeters)));
  return [ix, iz];
}

export function cellToWorld(grid: ParsedRnavGrid, ix: number, iz: number): RoutePoint {
  return {
    x: (ix + 0.5) * grid.cellMeters - grid.halfMapX,
    z: (iz + 0.5) * grid.cellMeters - grid.halfMapZ,
  };
}

function findNearestPassable(
  grid: ParsedRnavGrid,
  sx: number,
  sz: number,
  blockerTags: Uint8Array | null,
  builtBridgeTags: Uint8Array | null,
): [number, number] | null {
  const isRoad = (x: number, z: number): boolean => {
    const idx = z * grid.gridW + x;
    if (blockerTags && blockerTags[idx] !== 0) return false;
    if (builtBridgeTags && builtBridgeTags[idx] !== 0) return true;
    if (grid.cells[idx] === 0 || grid.cells[idx] > 30) return false;
    return true;
  };
  const isAnyPassable = (x: number, z: number): boolean => {
    const idx = z * grid.gridW + x;
    if (blockerTags && blockerTags[idx] !== 0) return false;
    if (builtBridgeTags && builtBridgeTags[idx] !== 0) return true;
    if (grid.cells[idx] === 0) return false;
    return true;
  };
  if (isRoad(sx, sz)) return [sx, sz];

  for (let r = 1; r <= 12; r++) {
    let bestX = -1;
    let bestZ = -1;
    let bestScore = Infinity;
    for (let dz = -r; dz <= r; dz++) {
      const nz = sz + dz;
      if (nz < 0 || nz >= grid.gridH) continue;
      for (let dx = -r; dx <= r; dx++) {
        if (Math.abs(dx) !== r && Math.abs(dz) !== r) continue;
        const nx = sx + dx;
        if (nx < 0 || nx >= grid.gridW) continue;
        if (!isRoad(nx, nz)) continue;
        const nIdx = nz * grid.gridW + nx;
        const cellVal = builtBridgeTags && builtBridgeTags[nIdx] !== 0 ? 12 : grid.cells[nIdx];
        const score = cellVal + Math.hypot(dx, dz);
        if (score < bestScore) {
          bestScore = score;
          bestX = nx;
          bestZ = nz;
        }
      }
    }
    if (bestX >= 0) return [bestX, bestZ];
  }
  for (let r = 0; r <= 18; r++) {
    let bestX = -1;
    let bestZ = -1;
    let bestScore = Infinity;
    for (let dz = -r; dz <= r; dz++) {
      const nz = sz + dz;
      if (nz < 0 || nz >= grid.gridH) continue;
      for (let dx = -r; dx <= r; dx++) {
        if (Math.abs(dx) !== r && Math.abs(dz) !== r) continue;
        const nx = sx + dx;
        if (nx < 0 || nx >= grid.gridW) continue;
        if (!isAnyPassable(nx, nz)) continue;
        const nIdx = nz * grid.gridW + nx;
        const cellVal = builtBridgeTags && builtBridgeTags[nIdx] !== 0 ? 12 : grid.cells[nIdx];
        const score = cellVal + Math.hypot(dx, dz);
        if (score < bestScore) {
          bestScore = score;
          bestX = nx;
          bestZ = nz;
        }
      }
    }
    if (bestX >= 0) return [bestX, bestZ];
  }
  return null;
}

function getOrBuildCostLayer(
  grid: ParsedRnavGrid,
  activeIndices: number[],
  builtIndices: number[],
): { layer: TerrainCostLayer | null; cacheHit: boolean } {
  const activeSet = new Set(activeIndices);
  const effectiveBuilt = builtIndices.filter((i) => !activeSet.has(i));
  if (activeIndices.length === 0 && effectiveBuilt.length === 0) {
    return { layer: null, cacheHit: true };
  }
  const key = `a:${activeIndices.join(',')}|b:${effectiveBuilt.join(',')}`;
  const cached = grid.layerCache.get(key);
  if (cached) {
    grid.layerCache.delete(key);
    grid.layerCache.set(key, cached);
    return { layer: cached, cacheHit: true };
  }

  const total = grid.searchBaseCosts.length;
  const hardCosts = new Float32Array(grid.searchBaseCosts);
  const softCosts = new Float32Array(grid.searchBaseCosts);
  const blockerTags = new Uint8Array(total);
  const builtBridgeTags = new Uint8Array(total);
  const offroadPadded = new Uint8Array(total);

  // Step 1: Pave built/completed bridge decks so water gaps & rubble become smooth road
  for (const idx of effectiveBuilt) {
    const rb = grid.blockers[idx];
    if (!rb) continue;
    const tag = Math.min(254, idx + 1);
    const deck = rb.deckCells;
    for (let k = 0; k < deck.length; k++) {
      const cellIdx = deck[k];
      if (cellIdx < 0 || cellIdx >= total) continue;
      if (builtBridgeTags[cellIdx] === 0) builtBridgeTags[cellIdx] = tag;
      const cur = hardCosts[cellIdx];
      const paved = cur > 0 && cur < BUILT_BRIDGE_DECK_COST ? cur : BUILT_BRIDGE_DECK_COST;
      hardCosts[cellIdx] = paved;
      softCosts[cellIdx] = paved;
    }
  }

  // Step 2: Apply unbuilt blockers (hard block core, offroad pad perimeter)
  for (const idx of activeIndices) {
    const rb = grid.blockers[idx];
    if (!rb) continue;
    const [cx, cz] = worldToCell(grid, rb.x, rb.z);
    const padRadius = rb.radius + BLOCKER_PAD_METERS;
    const cr = Math.max(2, Math.ceil(padRadius * grid.invCellMeters));
    const rSq = rb.radius * rb.radius;
    const padSq = padRadius * padRadius;
    const tag = Math.min(254, idx + 1);

    for (let dz = -cr; dz <= cr; dz++) {
      const nz = cz + dz;
      if (nz < 0 || nz >= grid.gridH) continue;
      const rowBase = nz * grid.gridW;
      for (let dx = -cr; dx <= cr; dx++) {
        const nx = cx + dx;
        if (nx < 0 || nx >= grid.gridW) continue;
        const wp = cellToWorld(grid, nx, nz);
        const ex = wp.x - rb.x;
        const ez = wp.z - rb.z;
        const dSq = ex * ex + ez * ez;
        if (dSq > padSq) continue;
        const cellIdx = rowBase + nx;
        if (dSq <= rSq) {
          if (blockerTags[cellIdx] === 0) blockerTags[cellIdx] = tag;
          builtBridgeTags[cellIdx] = 0;
          hardCosts[cellIdx] = 0;
          if (softCosts[cellIdx] > 0) softCosts[cellIdx] += BLOCKER_CORE_SOFT_PENALTY;
        } else if (
          grid.cells[cellIdx] > 30 &&
          builtBridgeTags[cellIdx] === 0 &&
          offroadPadded[cellIdx] === 0
        ) {
          offroadPadded[cellIdx] = 1;
          if (hardCosts[cellIdx] > 0) hardCosts[cellIdx] += BLOCKER_OFFROAD_PAD_PENALTY;
          if (softCosts[cellIdx] > 0) softCosts[cellIdx] += BLOCKER_OFFROAD_PAD_PENALTY;
        }
      }
    }
  }

  const layer: TerrainCostLayer = {
    hardCosts,
    softCosts,
    blockerTags,
    builtBridgeTags,
    activeBlockers: activeIndices,
  };
  if (grid.layerCache.size >= MAX_LAYER_CACHE) {
    const oldest = grid.layerCache.keys().next().value;
    if (oldest !== undefined) grid.layerCache.delete(oldest);
  }
  grid.layerCache.set(key, layer);
  return { layer, cacheHit: false };
}

function chaikinSmooth(pts: RoutePoint[]): RoutePoint[] {
  if (pts.length < 3) return pts;
  const out: RoutePoint[] = [pts[0]];
  for (let i = 0; i < pts.length - 1; i++) {
    const a = pts[i];
    const b = pts[i + 1];
    out.push({ x: a.x * 0.75 + b.x * 0.25, z: a.z * 0.75 + b.z * 0.25 });
    out.push({ x: a.x * 0.25 + b.x * 0.75, z: a.z * 0.25 + b.z * 0.75 });
  }
  out.push(pts[pts.length - 1]);
  return out;
}

function pointSegDistSq(p: RoutePoint, a: RoutePoint, b: RoutePoint): number {
  const vx = b.x - a.x;
  const vz = b.z - a.z;
  const wx = p.x - a.x;
  const wz = p.z - a.z;
  const c1 = wx * vx + wz * vz;
  if (c1 <= 0) return wx * wx + wz * wz;
  const c2 = vx * vx + vz * vz;
  if (c2 <= c1) {
    const dx = p.x - b.x;
    const dz = p.z - b.z;
    return dx * dx + dz * dz;
  }
  const t = c1 / c2;
  const px = a.x + t * vx;
  const pz = a.z + t * vz;
  return (p.x - px) ** 2 + (p.z - pz) ** 2;
}

function rdpSimplify(pts: RoutePoint[], epsilon: number): RoutePoint[] {
  if (pts.length <= 2) return pts;
  const epsSq = epsilon * epsilon;
  const keep = new Uint8Array(pts.length);
  keep[0] = 1;
  keep[pts.length - 1] = 1;
  const stack: Array<[number, number]> = [[0, pts.length - 1]];

  while (stack.length > 0) {
    const [first, last] = stack.pop()!;
    let maxDistSq = -1;
    let maxIdx = -1;
    for (let i = first + 1; i < last; i++) {
      const dSq = pointSegDistSq(pts[i], pts[first], pts[last]);
      if (dSq > maxDistSq) {
        maxDistSq = dSq;
        maxIdx = i;
      }
    }
    if (maxDistSq > epsSq && maxIdx > first) {
      keep[maxIdx] = 1;
      stack.push([first, maxIdx], [maxIdx, last]);
    }
  }

  const out: RoutePoint[] = [];
  for (let i = 0; i < pts.length; i++) {
    if (keep[i]) out.push(pts[i]);
  }
  return out;
}

export interface ComputeRouteOptions {
  levelId: string;
  startX: number;
  startZ: number;
  goalX: number;
  goalZ: number;
  finishedQuests?: Set<string>;
  respectRoadblocks?: boolean;
}

function nextScratchStamp(scratch: AStarScratch): number {
  scratch.stamp = (scratch.stamp + 1) >>> 0;
  if (scratch.stamp === 0) {
    scratch.seen.fill(0);
    scratch.closed.fill(0);
    scratch.stamp = 1;
  }
  scratch.heap.reset();
  return scratch.stamp;
}

export function computeRoadRoute(
  grid: ParsedRnavGrid,
  opts: ComputeRouteOptions,
): RouteResult {
  const t0 = performance.now();
  const straightMeters = Math.hypot(opts.goalX - opts.startX, opts.goalZ - opts.startZ);
  const respectRoadblocks = opts.respectRoadblocks ?? true;

  if (straightMeters < 1.0) {
    return {
      valid: true,
      levelId: opts.levelId,
      roadMeters: straightMeters,
      straightMeters,
      detourRatio: 1.0,
      computeMs: Number((performance.now() - t0).toFixed(2)),
      nodesExpanded: 0,
      cacheHit: true,
      avoidedBlockers: [],
      crossedBlockers: [],
      crossedBuiltBlockers: [],
      points: [
        { x: opts.startX, z: opts.startZ },
        { x: opts.goalX, z: opts.goalZ },
      ],
    };
  }

  // Case-insensitive finishedQuests lookup
  let finishedLower: Set<string> | null = null;
  if (opts.finishedQuests && opts.finishedQuests.size > 0) {
    finishedLower = new Set<string>();
    for (const q of opts.finishedQuests) {
      finishedLower.add(q.toLowerCase());
    }
  }

  const activeIndices: number[] = [];
  const builtIndices: number[] = [];
  for (let i = 0; i < grid.blockers.length; i++) {
    const rb = grid.blockers[i];
    const isFinished =
      finishedLower !== null &&
      (opts.finishedQuests!.has(rb.questId) || finishedLower.has(rb.questIdLower));
    if (!respectRoadblocks || isFinished) {
      builtIndices.push(i);
      continue;
    }
    const thresh = rb.radius + 14.0;
    const threshSq = thresh * thresh;
    const dsSq = (opts.startX - rb.x) ** 2 + (opts.startZ - rb.z) ** 2;
    const dgSq = (opts.goalX - rb.x) ** 2 + (opts.goalZ - rb.z) ** 2;
    if (dsSq <= threshSq || dgSq <= threshSq) {
      // Delivering to or standing at this unbuilt bridge: allow approach without falsely paving it
      continue;
    }
    activeIndices.push(i);
  }

  // Route-level LRU cache (quantized to 2m for endpoints + exact active/built blocker sets)
  const routeKey = [
    Math.round(opts.startX * 0.5),
    Math.round(opts.startZ * 0.5),
    Math.round(opts.goalX * 0.5),
    Math.round(opts.goalZ * 0.5),
    respectRoadblocks ? 1 : 0,
    activeIndices.join(','),
    builtIndices.join(','),
  ].join('|');

  const cachedRoute = grid.routeCache.get(routeKey);
  if (cachedRoute) {
    grid.routeCache.delete(routeKey);
    grid.routeCache.set(routeKey, cachedRoute);
    return {
      ...cachedRoute,
      computeMs: Number((performance.now() - t0).toFixed(2)),
      cacheHit: true,
    };
  }

  const [rawSx, rawSz] = worldToCell(grid, opts.startX, opts.startZ);
  const [rawGx, rawGz] = worldToCell(grid, opts.goalX, opts.goalZ);

  const { layer, cacheHit } = getOrBuildCostLayer(grid, activeIndices, builtIndices);
  const blockerTags = layer ? layer.blockerTags : null;
  const builtBridgeTags = layer ? layer.builtBridgeTags : null;

  const snappedStart = findNearestPassable(grid, rawSx, rawSz, blockerTags, builtBridgeTags);
  const snappedGoal = findNearestPassable(grid, rawGx, rawGz, blockerTags, builtBridgeTags);
  if (!snappedStart || !snappedGoal) {
    return {
      valid: false,
      levelId: opts.levelId,
      roadMeters: 0,
      straightMeters,
      detourRatio: 0,
      computeMs: Number((performance.now() - t0).toFixed(2)),
      nodesExpanded: 0,
      cacheHit: false,
      avoidedBlockers: [],
      crossedBlockers: [],
      crossedBuiltBlockers: [],
      points: [],
      error: 'Start or goal lies in impassable terrain.',
    };
  }

  const w = grid.gridW;
  const h = grid.gridH;
  const edgeHalfScale = new Float32Array(8);
  for (let d = 0; d < 8; d++) {
    edgeHalfScale[d] = 0.5 * STEP_MULT[d] * grid.cellMeters;
  }

  let nodesExpanded = 0;
  const runAStar = (
    costs: Float32Array,
    snapBlockers: Uint8Array | null,
    snapBuilt: Uint8Array | null,
    costCutoff = Infinity,
  ): { found: boolean; goalG: number; pathIndices: number[] } => {
    const ss = findNearestPassable(grid, rawSx, rawSz, snapBlockers, snapBuilt);
    const sg = findNearestPassable(grid, rawGx, rawGz, snapBlockers, snapBuilt);
    if (!ss || !sg) {
      return { found: false, goalG: Infinity, pathIndices: [] };
    }
    const [sx, sz] = ss;
    const [gx, gz] = sg;
    const startIdx = sz * w + sx;
    const goalIdx = gz * w + gx;
    if (startIdx === goalIdx) {
      return { found: true, goalG: 0, pathIndices: [startIdx] };
    }

    const scratch = grid.scratch;
    const stamp = nextScratchStamp(scratch);
    const { seen, closed, gScore, cameFrom, heap } = scratch;
    const hScale = grid.minCellCost * grid.cellMeters;
    const heuristic = (ix: number, iz: number): number => {
      const adx = Math.abs(ix - gx);
      const adz = Math.abs(iz - gz);
      const diag = adx < adz ? adx : adz;
      const straight = (adx > adz ? adx : adz) - diag;
      return (diag * Math.SQRT2 + straight) * hScale;
    };

    const hStart = heuristic(sx, sz);
    if (hStart >= costCutoff) {
      return { found: false, goalG: Infinity, pathIndices: [] };
    }
    seen[startIdx] = stamp;
    gScore[startIdx] = 0;
    cameFrom[startIdx] = -1;
    heap.push(startIdx, hStart);

    let found = false;
    while (heap.size > 0) {
      const cur = heap.pop();
      if (closed[cur] === stamp) continue;
      const cx = cur % w;
      const cz = (cur - cx) / w;
      const curG = gScore[cur];
      if (curG + heuristic(cx, cz) >= costCutoff) break;
      closed[cur] = stamp;
      nodesExpanded++;
      if (cur === goalIdx) {
        found = true;
        break;
      }
      const curCost = costs[cur];
      for (let d = 0; d < 8; d++) {
        const nx = cx + DX[d];
        const nz = cz + DZ[d];
        if (nx < 0 || nx >= w || nz < 0 || nz >= h) continue;
        const nIdx = nz * w + nx;
        if (closed[nIdx] === stamp) continue;
        const nCost = costs[nIdx];
        if (nCost <= 0) continue;
        if (d >= 4 && (costs[cz * w + nx] <= 0 || costs[nz * w + cx] <= 0)) continue;
        const nextG = curG + (curCost + nCost) * edgeHalfScale[d];
        if (seen[nIdx] !== stamp || nextG < gScore[nIdx]) {
          const nextF = nextG + heuristic(nx, nz);
          if (nextF >= costCutoff) continue;
          seen[nIdx] = stamp;
          gScore[nIdx] = nextG;
          cameFrom[nIdx] = cur;
          heap.push(nIdx, nextF);
        }
      }
    }

    if (!found) {
      return { found: false, goalG: Infinity, pathIndices: [] };
    }
    const pathIndices: number[] = [];
    let cur = goalIdx;
    while (cur !== -1) {
      pathIndices.push(cur);
      if (cur === startIdx) break;
      cur = cameFrom[cur];
    }
    pathIndices.reverse();
    return { found: true, goalG: gScore[goalIdx], pathIndices };
  };

  // Pass 1: hard blocker exclusion with built-bridge deck paving; Pass 2: soft core fallback
  let runRes = runAStar(
    layer ? layer.hardCosts : grid.searchBaseCosts,
    blockerTags,
    builtBridgeTags,
  );
  if (!runRes.found && layer) {
    runRes = runAStar(layer.softCosts, null, builtBridgeTags);
  }

  if (!runRes.found) {
    return {
      valid: false,
      levelId: opts.levelId,
      roadMeters: 0,
      straightMeters,
      detourRatio: 0,
      computeMs: Number((performance.now() - t0).toFixed(2)),
      nodesExpanded,
      cacheHit,
      avoidedBlockers: [],
      crossedBlockers: [],
      crossedBuiltBlockers: [],
      points: [],
      error: 'No passable path found between start and destination.',
    };
  }

  // Reconstruct world polyline & detect any crossed unbuilt/built blockers
  const rawPts: RoutePoint[] = [];
  const crossedSet = new Set<string>();
  const crossedBuiltSet = new Set<string>();
  for (let i = 0; i < runRes.pathIndices.length; i++) {
    const cellIdx = runRes.pathIndices[i];
    if (blockerTags && blockerTags[cellIdx] > 0) {
      const bIdx = blockerTags[cellIdx] - 1;
      if (grid.blockers[bIdx]) crossedSet.add(grid.blockers[bIdx].questId);
    }
    if (builtBridgeTags && builtBridgeTags[cellIdx] > 0) {
      const bIdx = builtBridgeTags[cellIdx] - 1;
      if (grid.blockers[bIdx]) crossedBuiltSet.add(grid.blockers[bIdx].questId);
    }
    const cx = cellIdx % w;
    const cz = (cellIdx - cx) / w;
    rawPts.push(cellToWorld(grid, cx, cz));
  }

  if (rawPts.length <= 1) {
    rawPts.length = 0;
    rawPts.push({ x: opts.startX, z: opts.startZ }, { x: opts.goalX, z: opts.goalZ });
  } else {
    rawPts[0] = { x: opts.startX, z: opts.startZ };
    rawPts[rawPts.length - 1] = { x: opts.goalX, z: opts.goalZ };
  }

  const smoothed = chaikinSmooth(rawPts);
  const simplified = rdpSimplify(smoothed, 4.5);

  let polyMeters = 0;
  for (let i = 1; i < simplified.length; i++) {
    polyMeters += Math.hypot(
      simplified[i].x - simplified[i - 1].x,
      simplified[i].z - simplified[i - 1].z,
    );
  }
  const roadMeters = Math.max(straightMeters, polyMeters);

  // Blocker-ellipse unblocked comparison against fully-built bridges so even water-gap
  // bridges report detours and distance savings accurately when unbuilt.
  const avoidedSet = new Set<string>();
  let detourSavedMeters: number | undefined;
  if (layer && layer.activeBlockers.length > 0 && runRes.goalG > 35.0) {
    let inEllipse = false;
    for (const bi of layer.activeBlockers) {
      const rb = grid.blockers[bi];
      const minVia =
        Math.hypot(opts.startX - rb.x, opts.startZ - rb.z) +
        Math.hypot(opts.goalX - rb.x, opts.goalZ - rb.z) -
        (rb.radius * 2.0 + 120.0);
      if (minVia + 35.0 < runRes.goalG) {
        inEllipse = true;
        break;
      }
    }
    if (inEllipse) {
      const allIndices = grid.blockers.map((_, i) => i);
      const { layer: allBuiltLayer } = getOrBuildCostLayer(grid, [], allIndices);
      const unblocked = runAStar(
        allBuiltLayer ? allBuiltLayer.hardCosts : grid.searchBaseCosts,
        null,
        allBuiltLayer ? allBuiltLayer.builtBridgeTags : null,
        runRes.goalG - 35.0,
      );
      if (unblocked.found && runRes.goalG > unblocked.goalG + 35.0) {
        for (let i = 0; i < unblocked.pathIndices.length; i++) {
          const uc = unblocked.pathIndices[i];
          const blockerTag: number = layer.blockerTags[uc];
          if (blockerTag > 0) {
            const bIdx = blockerTag - 1;
            const qid = grid.blockers[bIdx]?.questId;
            if (qid && !crossedSet.has(qid)) avoidedSet.add(qid);
          }
        }
        if (avoidedSet.size > 0 && unblocked.pathIndices.length >= 2) {
          let unblockedMeters = 0;
          let prev = cellToWorld(
            grid,
            unblocked.pathIndices[0] % w,
            Math.floor(unblocked.pathIndices[0] / w),
          );
          for (let i = 1; i < unblocked.pathIndices.length; i++) {
            const c = unblocked.pathIndices[i];
            const pt = cellToWorld(grid, c % w, Math.floor(c / w));
            unblockedMeters += Math.hypot(pt.x - prev.x, pt.z - prev.z);
            prev = pt;
          }
          const saved = Math.round(roadMeters - unblockedMeters);
          if (saved > 20) detourSavedMeters = saved;
        }
      }
    }
  }

  const result: RouteResult = {
    valid: true,
    levelId: opts.levelId,
    roadMeters: Math.round(roadMeters),
    straightMeters: Math.round(straightMeters),
    detourRatio: straightMeters > 0 ? Number((roadMeters / straightMeters).toFixed(2)) : 1.0,
    computeMs: Number((performance.now() - t0).toFixed(2)),
    nodesExpanded,
    cacheHit,
    avoidedBlockers: Array.from(avoidedSet),
    crossedBlockers: Array.from(crossedSet),
    crossedBuiltBlockers: Array.from(crossedBuiltSet),
    detourSavedMeters,
    points: simplified.map((p) => ({
      x: Number(p.x.toFixed(1)),
      z: Number(p.z.toFixed(1)),
    })),
  };

  if (grid.routeCache.size >= MAX_ROUTE_CACHE) {
    const oldest = grid.routeCache.keys().next().value;
    if (oldest !== undefined) grid.routeCache.delete(oldest);
  }
  grid.routeCache.set(routeKey, result);
  return result;
}

export function buildRoadMaskDownsampled(
  grid: ParsedRnavGrid,
  maxDim = 256,
): { width: number; height: number; data: Uint8Array } {
  const scale = Math.max(1, Math.ceil(Math.max(grid.gridW, grid.gridH) / maxDim));
  const width = Math.ceil(grid.gridW / scale);
  const height = Math.ceil(grid.gridH / scale);
  const data = new Uint8Array(width * height);

  // Encodes best road tier in each block:
  // 0 = impassable/water, 1 = offroad, 2 = dirt/mud track (18..28), 3 = paved/main road (1..17)
  for (let oz = 0; oz < height; oz++) {
    const z0 = oz * scale;
    const z1 = Math.min(grid.gridH, z0 + scale);
    for (let ox = 0; ox < width; ox++) {
      const x0 = ox * scale;
      const x1 = Math.min(grid.gridW, x0 + scale);
      let bestTier = 0;
      for (let z = z0; z < z1; z++) {
        const row = z * grid.gridW;
        for (let x = x0; x < x1; x++) {
          const v = grid.cells[row + x];
          let tier = 0;
          if (v > 0 && v <= 17) tier = 3;
          else if (v > 17 && v <= 28) tier = 2;
          else if (v > 28) tier = 1;
          if (tier > bestTier) bestTier = tier;
        }
      }
      data[oz * width + ox] = bestTier;
    }
  }
  return { width, height, data };
}

export function mapBlockersWithNames(
  grid: ParsedRnavGrid,
  questStrings: Record<string, string>,
): RoadBlockerInfo[] {
  return grid.blockers.map((b) => ({
    index: b.index,
    x: Number(b.x.toFixed(1)),
    z: Number(b.z.toFixed(1)),
    radius: Number(b.radius.toFixed(1)),
    questId: b.questId,
    questName: questStrings[b.questId] || b.questId,
  }));
}
