import type { RoadBlockerInfo, RoutePoint, RouteResult } from './types';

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
  }>;
  layerCache: Map<string, TerrainCostLayer>;
}

interface TerrainCostLayer {
  effectiveCosts: Float32Array;
  blockerTags: Uint8Array;
  activeBlockers: number[];
}

const BLOCKER_PENALTY = 45.0;
const MAX_LAYER_CACHE = 24;

// 8-way neighbor offsets and step multipliers
const DX = [1, -1, 0, 0, 1, 1, -1, -1];
const DZ = [0, 0, 1, -1, 1, -1, 1, -1];
const STEP_MULT = [1, 1, 1, 1, Math.SQRT2, Math.SQRT2, Math.SQRT2, Math.SQRT2];

export function parseRnavBuffer(buf: Buffer): ParsedRnavGrid {
  if (buf.byteLength < 28) {
    throw new Error(`RNAV buffer too small (${buf.byteLength} bytes)`);
  }
  const magic = buf.subarray(0, 4).toString('ascii');
  if (magic !== 'RNAV') {
    throw new Error(`Invalid RNAV magic: "${magic}"`);
  }

  let off = 4;
  const version = buf.readUInt32LE(off); off += 4;
  if (version !== 1) {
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
    blockers.push({ index: i, x, z, radius, questId });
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
  let minCellCost = Infinity;
  let roadCells = 0;
  let offroadCells = 0;
  let impassableCells = 0;

  for (let i = 0; i < totalCells; i++) {
    const v = cells[i];
    if (v === 0) {
      baseCosts[i] = 0;
      impassableCells++;
    } else {
      const cost = v * 0.1;
      baseCosts[i] = cost;
      if (cost < minCellCost) minCellCost = cost;
      if (v <= 28) {
        roadCells++;
      } else {
        offroadCells++;
      }
    }
  }
  if (!Number.isFinite(minCellCost)) minCellCost = 1.0;

  return {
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
    minCellCost,
    roadCells,
    offroadCells,
    impassableCells,
    blockers,
    layerCache: new Map(),
  };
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

function findNearestPassable(grid: ParsedRnavGrid, sx: number, sz: number): [number, number] | null {
  const startIdx = sz * grid.gridW + sx;
  if (grid.baseCosts[startIdx] > 0) return [sx, sz];

  for (let r = 1; r <= 18; r++) {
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
        const cost = grid.baseCosts[nz * grid.gridW + nx];
        if (cost > 0) {
          const score = Math.hypot(dx, dz) + cost * 0.1;
          if (score < bestScore) {
            bestScore = score;
            bestX = nx;
            bestZ = nz;
          }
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
): { layer: TerrainCostLayer | null; cacheHit: boolean } {
  if (activeIndices.length === 0) {
    return { layer: null, cacheHit: true };
  }
  const key = activeIndices.join(',');
  const cached = grid.layerCache.get(key);
  if (cached) {
    // Refresh LRU order
    grid.layerCache.delete(key);
    grid.layerCache.set(key, cached);
    return { layer: cached, cacheHit: true };
  }

  const total = grid.baseCosts.length;
  const effectiveCosts = new Float32Array(grid.baseCosts);
  const blockerTags = new Uint8Array(total);

  for (const idx of activeIndices) {
    const rb = grid.blockers[idx];
    if (!rb) continue;
    const [cx, cz] = worldToCell(grid, rb.x, rb.z);
    const cr = Math.max(2, Math.ceil(rb.radius * grid.invCellMeters));
    const rSq = rb.radius * rb.radius;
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
        if (ex * ex + ez * ez <= rSq) {
          const cellIdx = rowBase + nx;
          if (blockerTags[cellIdx] === 0) {
            blockerTags[cellIdx] = tag;
            if (effectiveCosts[cellIdx] > 0) {
              effectiveCosts[cellIdx] += BLOCKER_PENALTY;
            }
          }
        }
      }
    }
  }

  const layer: TerrainCostLayer = {
    effectiveCosts,
    blockerTags,
    activeBlockers: activeIndices,
  };
  if (grid.layerCache.size >= MAX_LAYER_CACHE) {
    const oldest = grid.layerCache.keys().next().value;
    if (oldest !== undefined) grid.layerCache.delete(oldest);
  }
  grid.layerCache.set(key, layer);
  return { layer, cacheHit: false };
}

class BinaryMinHeap {
  private nodes: Int32Array;
  private fVals: Float32Array;
  public size = 0;

  constructor(initialCapacity = 4096) {
    this.nodes = new Int32Array(initialCapacity);
    this.fVals = new Float32Array(initialCapacity);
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
      points: [
        { x: opts.startX, z: opts.startZ },
        { x: opts.goalX, z: opts.goalZ },
      ],
    };
  }

  const [rawSx, rawSz] = worldToCell(grid, opts.startX, opts.startZ);
  const [rawGx, rawGz] = worldToCell(grid, opts.goalX, opts.goalZ);

  const snappedStart = findNearestPassable(grid, rawSx, rawSz);
  const snappedGoal = findNearestPassable(grid, rawGx, rawGz);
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
      points: [],
      error: 'Start or goal lies in impassable terrain.',
    };
  }

  const [sx, sz] = snappedStart;
  const [gx, gz] = snappedGoal;

  // Determine active blockers (skip finished quests and blockers at start/goal)
  const activeIndices: number[] = [];
  if (respectRoadblocks) {
    for (let i = 0; i < grid.blockers.length; i++) {
      const rb = grid.blockers[i];
      if (opts.finishedQuests && opts.finishedQuests.has(rb.questId)) continue;
      const thresh = rb.radius + 14.0;
      const threshSq = thresh * thresh;
      const dsSq = (opts.startX - rb.x) ** 2 + (opts.startZ - rb.z) ** 2;
      const dgSq = (opts.goalX - rb.x) ** 2 + (opts.goalZ - rb.z) ** 2;
      if (dsSq <= threshSq || dgSq <= threshSq) continue;
      activeIndices.push(i);
    }
  }

  const { layer, cacheHit } = getOrBuildCostLayer(grid, activeIndices);
  const costs = layer ? layer.effectiveCosts : grid.baseCosts;
  const blockerTags = layer ? layer.blockerTags : null;

  const w = grid.gridW;
  const h = grid.gridH;
  const total = w * h;
  const startIdx = sz * w + sx;
  const goalIdx = gz * w + gx;

  const gScore = new Float32Array(total);
  gScore.fill(Infinity);
  const cameFrom = new Int32Array(total);
  cameFrom.fill(-1);
  const closed = new Uint8Array(total);

  const edgeHalfScale = new Float32Array(8);
  for (let d = 0; d < 8; d++) {
    edgeHalfScale[d] = 0.5 * STEP_MULT[d] * grid.cellMeters;
  }

  const hScale = grid.minCellCost * grid.cellMeters;
  const heuristic = (ix: number, iz: number): number => {
    const adx = Math.abs(ix - gx);
    const adz = Math.abs(iz - gz);
    const diag = Math.min(adx, adz);
    const straight = Math.max(adx, adz) - diag;
    return (diag * Math.SQRT2 + straight) * hScale;
  };

  const heap = new BinaryMinHeap(4096);
  gScore[startIdx] = 0;
  heap.push(startIdx, heuristic(sx, sz));

  let found = false;
  let nodesExpanded = 0;

  while (heap.size > 0) {
    const cur = heap.pop();
    if (closed[cur]) continue;
    closed[cur] = 1;
    nodesExpanded++;

    if (cur === goalIdx) {
      found = true;
      break;
    }

    const cx = cur % w;
    const cz = (cur - cx) / w;
    const curG = gScore[cur];
    const curCost = costs[cur];

    for (let d = 0; d < 8; d++) {
      const nx = cx + DX[d];
      const nz = cz + DZ[d];
      if (nx < 0 || nx >= w || nz < 0 || nz >= h) continue;
      const nIdx = nz * w + nx;
      if (closed[nIdx]) continue;
      const nCost = costs[nIdx];
      if (nCost <= 0) continue;

      // Prevent diagonal corner cutting through impassable walls
      if (d >= 4) {
        if (costs[cz * w + nx] <= 0 || costs[nz * w + cx] <= 0) continue;
      }

      const stepCost = (curCost + nCost) * edgeHalfScale[d];
      const nextG = curG + stepCost;
      if (nextG < gScore[nIdx]) {
        gScore[nIdx] = nextG;
        cameFrom[nIdx] = cur;
        heap.push(nIdx, nextG + heuristic(nx, nz));
      }
    }
  }

  if (!found) {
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
      points: [],
      error: 'No passable path found between start and destination.',
    };
  }

  // Reconstruct cell path and detect any crossed blocker tags
  const rawPts: RoutePoint[] = [];
  const crossedSet = new Set<string>();
  let cur = goalIdx;
  while (cur !== -1) {
    if (blockerTags && blockerTags[cur] > 0) {
      const bIdx = blockerTags[cur] - 1;
      if (grid.blockers[bIdx]) crossedSet.add(grid.blockers[bIdx].questId);
    }
    const cx = cur % w;
    const cz = (cur - cx) / w;
    rawPts.push(cellToWorld(grid, cx, cz));
    if (cur === startIdx) break;
    cur = cameFrom[cur];
  }
  rawPts.reverse();

  // Anchor exact endpoints
  rawPts[0] = { x: opts.startX, z: opts.startZ };
  rawPts[rawPts.length - 1] = { x: opts.goalX, z: opts.goalZ };

  const smoothed = chaikinSmooth(rawPts);
  const simplified = rdpSimplify(smoothed, 4.5);

  let roadMeters = 0;
  for (let i = 1; i < simplified.length; i++) {
    roadMeters += Math.hypot(
      simplified[i].x - simplified[i - 1].x,
      simplified[i].z - simplified[i - 1].z,
    );
  }

  // Determine which active blockers were cleanly avoided (active & not crossed)
  const avoidedSet = new Set<string>();
  for (const idx of activeIndices) {
    const qid = grid.blockers[idx].questId;
    if (!crossedSet.has(qid)) avoidedSet.add(qid);
  }

  return {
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
    points: simplified.map((p) => ({
      x: Number(p.x.toFixed(1)),
      z: Number(p.z.toFixed(1)),
    })),
  };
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
