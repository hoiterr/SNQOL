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
