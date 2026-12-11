import type { MissionEntry, RoadBlockerInfo } from '../../server/types';

export type MissionLifecycleStatus =
  | 'tracked'
  | 'active_parallel'
  | 'ready_contract'
  | 'task_at_giver'
  | 'locked'
  | 'completed';

export interface MissionSessionState {
  trackedQuestId: string | null;
  activeQuestIds: string[];
  finishedQuestIds: string[];
}

export interface EvaluatedMission {
  mission: MissionEntry;
  status: MissionLifecycleStatus;
  missingBlockers: Array<{ id: string; name: string }>;
  canAcceptFromMenu: boolean;
  canProgressInParallel: boolean;
}

export interface ParallelCargoDemand {
  cargoId: string;
  cargoName: string;
  trackedUnits: number;
  parallelUnits: number;
  totalUnits: number;
  slotsPerUnit: number;
  totalSlots: number;
  missionNames: string[];
}

export interface GroupedBlockerQuest {
  questId: string;
  questName: string;
  spanCount: number;
  spans: RoadBlockerInfo[];
  x: number;
  z: number;
  maxRadius: number;
}

/**
 * Builds a lowercase-normalized Set of quest IDs so UI components and route logic
 * agree regardless of casing differences between save files, SSL probes, and .rnav data.
 */
export function createNormalizedQuestSet(ids: Iterable<string>): Set<string> {
  const out = new Set<string>();
  for (const id of ids) {
    const trimmed = id?.trim();
    if (trimmed) out.add(trimmed.toLowerCase());
  }
  return out;
}

/**
 * Case-insensitive membership check against a normalized quest ID set.
 */
export function isQuestIdInSet(
  questId: string | null | undefined,
  normalizedLowerSet: ReadonlySet<string>,
): boolean {
  const trimmed = questId?.trim();
  if (!trimmed) return false;
  return normalizedLowerSet.has(trimmed.toLowerCase());
}

/**
 * Deduplicates multi-span bridge/roadblock entries that share the same quest ID
 * (e.g. 2-3 spans controlled by a single mission on Duncan Bay, Pineline Bay, etc.)
 * into one canonical quest row while preserving all underlying spans and their centroid.
 */
export function groupBlockersByQuest(blockers: readonly RoadBlockerInfo[]): GroupedBlockerQuest[] {
  const byQuestLower = new Map<string, GroupedBlockerQuest>();
  const ordered: GroupedBlockerQuest[] = [];

  for (const rb of blockers) {
    const key = rb.questId.toLowerCase();
    const existing = byQuestLower.get(key);
    if (!existing) {
      const entry: GroupedBlockerQuest = {
        questId: rb.questId,
        questName: rb.questName,
        spanCount: 1,
        spans: [rb],
        x: rb.x,
        z: rb.z,
        maxRadius: rb.radius,
      };
      byQuestLower.set(key, entry);
      ordered.push(entry);
    } else {
      existing.spans.push(rb);
      existing.spanCount = existing.spans.length;
      let sumX = 0;
      let sumZ = 0;
      let maxR = existing.maxRadius;
      for (const s of existing.spans) {
        sumX += s.x;
        sumZ += s.z;
        if (s.radius > maxR) maxR = s.radius;
      }
      existing.x = Number((sumX / existing.spanCount).toFixed(1));
      existing.z = Number((sumZ / existing.spanCount).toFixed(1));
      existing.maxRadius = maxR;
    }
  }

  return ordered;
}

function normalizeIdSet(ids: Iterable<string>): Set<string> {
  return createNormalizedQuestSet(ids);
}

/**
 * Evaluates a SnowRunner mission against the player's current session state:
 * - Only ONE mission can be focused/tracked on top of the HUD at a time.
 * - Multiple other accepted missions (`activeQuestIds`) remain live in parallel —
 *   delivering cargo or completing objectives updates them even while another mission is tracked.
 * - Contracts (`source === 'contract'`) can be accepted directly from the map menu once
 *   their prerequisites (`blockers`) are finished.
 * - World tasks (`source === 'task'`) require visiting their physical giver zone first.
 */
export function evaluateMissionStatus(
  mission: MissionEntry,
  state: MissionSessionState,
): EvaluatedMission {
  const idLower = mission.id.toLowerCase();
  const finishedLower = normalizeIdSet(state.finishedQuestIds);
  const activeLower = normalizeIdSet(state.activeQuestIds);
  const trackedLower = state.trackedQuestId ? state.trackedQuestId.toLowerCase() : null;

  const missingBlockers: Array<{ id: string; name: string }> = [];
  for (let i = 0; i < mission.blockers.length; i++) {
    const bid = mission.blockers[i];
    if (!finishedLower.has(bid.toLowerCase())) {
      missingBlockers.push({
        id: bid,
        name: mission.blockerNames?.[i] || bid,
      });
    }
  }

  let status: MissionLifecycleStatus;
  if (finishedLower.has(idLower)) {
    status = 'completed';
  } else if (trackedLower === idLower) {
    status = 'tracked';
  } else if (activeLower.has(idLower)) {
    status = 'active_parallel';
  } else if (missingBlockers.length > 0) {
    status = 'locked';
  } else if (mission.source === 'contract' || mission.canStartFromMenu) {
    status = 'ready_contract';
  } else {
    status = 'task_at_giver';
  }

  return {
    mission,
    status,
    missingBlockers,
    canAcceptFromMenu:
      status === 'ready_contract' ||
      (mission.source === 'contract' && missingBlockers.length === 0 && status !== 'completed'),
    canProgressInParallel: status === 'tracked' || status === 'active_parallel',
  };
}

/**
 * Sets `questId` as the focused HUD mission. Automatically marks it as active (accepted)
 * and removes it from `finishedQuestIds` if it was previously marked done.
 */
export function trackMission(
  state: MissionSessionState,
  questId: string,
): MissionSessionState {
  const lower = questId.toLowerCase();
  const finishedQuestIds = state.finishedQuestIds.filter((id) => id.toLowerCase() !== lower);
  const hasActive = state.activeQuestIds.some((id) => id.toLowerCase() === lower);
  const activeQuestIds = hasActive ? state.activeQuestIds : [...state.activeQuestIds, questId];
  return {
    trackedQuestId: questId,
    activeQuestIds,
    finishedQuestIds,
  };
}

/**
 * Toggles a mission's accepted/parallel-active status without disturbing the currently
 * focused mission (unless toggling off the currently tracked mission itself).
 */
export function toggleParallelActive(
  state: MissionSessionState,
  questId: string,
): MissionSessionState {
  const lower = questId.toLowerCase();
  const isAlreadyActive = state.activeQuestIds.some((id) => id.toLowerCase() === lower);
  if (isAlreadyActive) {
    const nextActive = state.activeQuestIds.filter((id) => id.toLowerCase() !== lower);
    const nextTracked =
      state.trackedQuestId && state.trackedQuestId.toLowerCase() === lower
        ? null
        : state.trackedQuestId;
    return {
      ...state,
      trackedQuestId: nextTracked,
      activeQuestIds: nextActive,
    };
  }
  return {
    ...state,
    activeQuestIds: [...state.activeQuestIds, questId],
    finishedQuestIds: state.finishedQuestIds.filter((id) => id.toLowerCase() !== lower),
  };
}

/**
 * Marks a mission completed (or un-completes it). Completing a mission removes it from
 * active/tracked, automatically unlocking downstream contracts and opening any built bridges
 * tied to this quest ID.
 */
export function toggleMissionCompleted(
  state: MissionSessionState,
  questId: string,
): MissionSessionState {
  const lower = questId.toLowerCase();
  const isDone = state.finishedQuestIds.some((id) => id.toLowerCase() === lower);
  if (isDone) {
    return {
      ...state,
      finishedQuestIds: state.finishedQuestIds.filter((id) => id.toLowerCase() !== lower),
    };
  }
  return {
    trackedQuestId:
      state.trackedQuestId && state.trackedQuestId.toLowerCase() === lower
        ? null
        : state.trackedQuestId,
    activeQuestIds: state.activeQuestIds.filter((id) => id.toLowerCase() !== lower),
    finishedQuestIds: [...state.finishedQuestIds, questId],
  };
}

/**
 * Bulk-marks a set of quest IDs as completed (or un-completed) in a single atomic,
 * case-insensitive transition — removing completed quests from tracked/active lists
 * without introducing duplicate entries.
 */
export function setQuestsCompleted(
  state: MissionSessionState,
  questIds: readonly string[],
  completed: boolean,
): MissionSessionState {
  const targetLower = createNormalizedQuestSet(questIds);
  if (targetLower.size === 0) return state;

  if (!completed) {
    return {
      ...state,
      finishedQuestIds: state.finishedQuestIds.filter(
        (id) => !targetLower.has(id.toLowerCase()),
      ),
    };
  }

  const existingLower = createNormalizedQuestSet(state.finishedQuestIds);
  const additions: string[] = [];
  for (const qid of questIds) {
    if (!qid) continue;
    const low = qid.toLowerCase();
    if (!existingLower.has(low)) {
      existingLower.add(low);
      additions.push(qid);
    }
  }

  return {
    trackedQuestId:
      state.trackedQuestId && targetLower.has(state.trackedQuestId.toLowerCase())
        ? null
        : state.trackedQuestId,
    activeQuestIds: state.activeQuestIds.filter((id) => !targetLower.has(id.toLowerCase())),
    finishedQuestIds:
      additions.length > 0 ? [...state.finishedQuestIds, ...additions] : state.finishedQuestIds,
  };
}

/**
 * Applies live SSL probe state (tracked quest + built phased building tags) to a
 * level's MissionSessionState in one deterministic pass.
 */
export function applyProbeToSession(
  state: MissionSessionState,
  trackedQuestId: string | null,
  builtTags: readonly string[],
): MissionSessionState {
  let next = state;
  if (trackedQuestId) {
    next = trackMission(next, trackedQuestId);
  }
  if (builtTags.length > 0) {
    next = setQuestsCompleted(next, builtTags, true);
  }
  return next;
}

/**
 * Computes combined cargo demand across the currently focused mission AND all parallel
 * accepted missions so the driver can co-load cargo for multi-mission runs.
 */
export function aggregateParallelCargoDemand(
  missions: MissionEntry[],
  state: MissionSessionState,
): ParallelCargoDemand[] {
  const byCargo = new Map<string, ParallelCargoDemand>();
  for (const m of missions) {
    const ev = evaluateMissionStatus(m, state);
    if (!ev.canProgressInParallel) continue;
    const isTracked = ev.status === 'tracked';
    for (const c of m.cargoSummary) {
      let row = byCargo.get(c.cargoId);
      if (!row) {
        row = {
          cargoId: c.cargoId,
          cargoName: c.cargoName,
          trackedUnits: 0,
          parallelUnits: 0,
          totalUnits: 0,
          slotsPerUnit: c.slots,
          totalSlots: 0,
          missionNames: [],
        };
        byCargo.set(c.cargoId, row);
      }
      if (isTracked) row.trackedUnits += c.count;
      else row.parallelUnits += c.count;
      row.totalUnits += c.count;
      row.totalSlots = row.totalUnits * Math.max(1, row.slotsPerUnit);
      if (!row.missionNames.includes(m.name)) {
        row.missionNames.push(m.name);
      }
    }
  }
  return Array.from(byCargo.values()).sort(
    (a, b) => b.trackedUnits - a.trackedUnits || b.totalSlots - a.totalSlots,
  );
}

export interface ZoneCargoDemandItem {
  cargoId: string;
  cargoName: string;
  count: number;
  slotsPerUnit: number;
  totalSlots: number;
  missionId: string;
  missionName: string;
  status: MissionLifecycleStatus;
  isInfra: boolean;
}

export type CargoStockState = 'unlimited' | 'finite' | 'low' | 'shortage' | 'depleted';
export type CargoDemandTier = 'tracked' | 'parallel' | 'open' | 'idle';

export interface ZoneCargoSupplyItem {
  cargoId: string;
  cargoName: string;
  stock: number; // < 0 means unlimited
  slotsPerUnit: number;
  trackedDemand: number;
  parallelDemand: number;
  openDemand: number;
  activeDemand: number;
  stockState: CargoStockState;
  demandTier: CargoDemandTier;
}

const DEMAND_STATUS_ORDER: Record<MissionLifecycleStatus, number> = {
  tracked: 0,
  active_parallel: 1,
  ready_contract: 2,
  task_at_giver: 3,
  locked: 4,
  completed: 5,
};

/**
 * Returns every mission cargo delivery targeting a specific zone (case-insensitive),
 * annotated with live mission lifecycle status and sorted by operational priority.
 */
export function getZoneCargoDemand(
  zoneId: string,
  missions: readonly MissionEntry[],
  state: MissionSessionState,
): ZoneCargoDemandItem[] {
  const target = zoneId.trim().toLowerCase();
  if (!target) return [];

  const items: ZoneCargoDemandItem[] = [];
  for (const m of missions) {
    const ev = evaluateMissionStatus(m, state);
    for (const c of m.cargoSummary) {
      if (!c.zone || c.zone.trim().toLowerCase() !== target) continue;
      const slotsPerUnit = c.slots > 0 ? c.slots : 0;
      items.push({
        cargoId: c.cargoId,
        cargoName: c.cargoName || c.cargoId,
        count: c.count,
        slotsPerUnit,
        totalSlots: c.count * Math.max(1, slotsPerUnit),
        missionId: m.id,
        missionName: m.name,
        status: ev.status,
        isInfra: m.infra,
      });
    }
  }

  return items.sort(
    (a, b) =>
      DEMAND_STATUS_ORDER[a.status] - DEMAND_STATUS_ORDER[b.status] ||
      Number(b.isInfra) - Number(a.isInfra) ||
      b.totalSlots - a.totalSlots ||
      a.cargoName.localeCompare(b.cargoName),
  );
}

/**
 * Cross-references a warehouse/supply zone's available cargo loads against live map demand
 * (tracked, parallel active, and remaining unfinished missions) to surface shortages,
 * low finite stock, and high-priority co-load matches.
 */
export function getZoneCargoSupplyStatus(
  loads: ReadonlyArray<{ c: string; n: number; displayName?: string; slots?: number }>,
  missions: readonly MissionEntry[],
  state: MissionSessionState,
): ZoneCargoSupplyItem[] {
  const demandByCargo = new Map<
    string,
    { tracked: number; parallel: number; open: number }
  >();

  for (const m of missions) {
    const ev = evaluateMissionStatus(m, state);
    if (ev.status === 'completed') continue;
    for (const c of m.cargoSummary) {
      const key = c.cargoId.toLowerCase();
      let acc = demandByCargo.get(key);
      if (!acc) {
        acc = { tracked: 0, parallel: 0, open: 0 };
        demandByCargo.set(key, acc);
      }
      if (ev.status === 'tracked') acc.tracked += c.count;
      else if (ev.status === 'active_parallel') acc.parallel += c.count;
      else acc.open += c.count;
    }
  }

  const tierRank: Record<CargoDemandTier, number> = {
    tracked: 0,
    parallel: 1,
    open: 2,
    idle: 3,
  };

  return loads
    .map((ld) => {
      const acc = demandByCargo.get(ld.c.toLowerCase()) ?? {
        tracked: 0,
        parallel: 0,
        open: 0,
      };
      const activeDemand = acc.tracked + acc.parallel;
      const demandTier: CargoDemandTier =
        acc.tracked > 0
          ? 'tracked'
          : acc.parallel > 0
            ? 'parallel'
            : acc.open > 0
              ? 'open'
              : 'idle';

      let stockState: CargoStockState;
      if (ld.n < 0) {
        stockState = 'unlimited';
      } else if (ld.n === 0) {
        stockState = 'depleted';
      } else if (activeDemand > 0 && ld.n < activeDemand) {
        stockState = 'shortage';
      } else if (ld.n <= 2) {
        stockState = 'low';
      } else {
        stockState = 'finite';
      }

      return {
        cargoId: ld.c,
        cargoName: ld.displayName || ld.c,
        stock: ld.n,
        slotsPerUnit: ld.slots && ld.slots > 0 ? ld.slots : 0,
        trackedDemand: acc.tracked,
        parallelDemand: acc.parallel,
        openDemand: acc.open,
        activeDemand,
        stockState,
        demandTier,
      };
    })
    .sort(
      (a, b) =>
        tierRank[a.demandTier] - tierRank[b.demandTier] ||
        Number(a.stockState === 'depleted') - Number(b.stockState === 'depleted') ||
        a.cargoName.localeCompare(b.cargoName),
    );
}

