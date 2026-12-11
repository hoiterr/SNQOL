import { useMemo } from 'react';
import {
  ArrowRight,
  CheckSquare,
  Square,
  Navigation,
  ExternalLink,
  Package,
  AlertTriangle,
  CheckCircle2,
  Crosshair,
  Boxes,
  Wrench,
} from 'lucide-react';
import type { LevelDetailResponse, RouteResult } from '../../server/types';
import type { RouteEndpoint, SelectedFeature } from './MapCanvas';
import { classifyZone, formatMeters, ZONE_LABELS } from '../lib/api';
import {
  aggregateParallelCargoDemand,
  createNormalizedQuestSet,
  getZoneCargoDemand,
  getZoneCargoSupplyStatus,
  groupBlockersByQuest,
  isQuestIdInSet,
  type CargoStockState,
  type MissionLifecycleStatus,
  type MissionSessionState,
} from '../lib/missionLifecycle';

const MISSION_BADGE_STYLE: Record<
  MissionLifecycleStatus,
  { label: string; className: string; dotClass?: string; railClass: string }
> = {
  tracked: {
    label: 'Tracked',
    className: 'bg-sky-500/15 text-sky-300 border-sky-500/40',
    dotClass: 'bg-sky-400',
    railClass: 'border-l-sky-400/80',
  },
  active_parallel: {
    label: 'Parallel',
    className: 'bg-emerald-500/15 text-emerald-300 border-emerald-500/40',
    dotClass: 'bg-emerald-400',
    railClass: 'border-l-emerald-400/80',
  },
  ready_contract: {
    label: 'Ready',
    className: 'bg-slate-800/90 text-slate-200 border-slate-700',
    railClass: 'border-l-slate-600/80',
  },
  task_at_giver: {
    label: 'At Giver',
    className: 'bg-amber-500/15 text-amber-300 border-amber-500/35',
    dotClass: 'bg-amber-400',
    railClass: 'border-l-amber-400/75',
  },
  locked: {
    label: 'Locked',
    className: 'bg-slate-900 text-slate-400 border-slate-800',
    railClass: 'border-l-slate-800',
  },
  completed: {
    label: 'Done',
    className: 'bg-emerald-950/50 text-emerald-400/80 border-emerald-900/60',
    railClass: 'border-l-emerald-800/60',
  },
};

const STOCK_BADGE_STYLE: Record<
  CargoStockState,
  { label: string; className: string; dotClass?: string; railClass: string }
> = {
  unlimited: {
    label: 'Unlim',
    className: 'bg-slate-900 text-slate-400 border-slate-800',
    railClass: 'border-l-slate-700',
  },
  finite: {
    label: 'Finite',
    className: 'bg-slate-800/75 text-slate-300 border-slate-700/80',
    railClass: 'border-l-slate-600',
  },
  low: {
    label: 'Low',
    className: 'bg-amber-500/15 text-amber-300 border-amber-500/40',
    dotClass: 'bg-amber-400',
    railClass: 'border-l-amber-400/80',
  },
  shortage: {
    label: 'Shortage',
    className: 'bg-rose-500/15 text-rose-300 border-rose-500/45',
    dotClass: 'bg-rose-400',
    railClass: 'border-l-rose-400/85',
  },
  depleted: {
    label: 'Depleted',
    className: 'bg-rose-950/60 text-rose-400 border-rose-900/70',
    dotClass: 'bg-rose-500/80',
    railClass: 'border-l-rose-700/80',
  },
};

function TacticalStatusBadge({
  label,
  className,
  dotClass,
  title,
}: {
  label: string;
  className: string;
  dotClass?: string;
  title?: string;
}) {
  return (
    <span
      title={title}
      className={`inline-flex items-center gap-1 px-1.5 py-0.5 rounded-[3px] border text-[10px] leading-none font-mono-num font-semibold uppercase tracking-wider whitespace-nowrap shrink-0 ${className}`}
    >
      {dotClass && (
        <span
          className={`w-1 h-1 rounded-[1px] shrink-0 ${dotClass}`}
          aria-hidden="true"
        />
      )}
      <span>{label}</span>
    </span>
  );
}

function CargoQuantityIndicator({
  qtyText,
  slots,
  tone = 'neutral',
  muted = false,
}: {
  qtyText: string;
  slots: number;
  tone?: 'sky' | 'emerald' | 'amber' | 'rose' | 'neutral';
  muted?: boolean;
}) {
  const toneClass = muted
    ? 'text-slate-500'
    : tone === 'sky'
      ? 'text-sky-300'
      : tone === 'emerald'
        ? 'text-emerald-300'
        : tone === 'amber'
          ? 'text-amber-300'
          : tone === 'rose'
            ? 'text-rose-400'
            : 'text-slate-100';

  const pipTone = muted
    ? 'bg-slate-700/70'
    : tone === 'sky'
      ? 'bg-sky-400/85'
      : tone === 'emerald'
        ? 'bg-emerald-400/85'
        : tone === 'amber'
          ? 'bg-amber-400/85'
          : tone === 'rose'
            ? 'bg-rose-400/85'
            : 'bg-slate-400/80';

  const filledPips = slots > 0 ? Math.min(4, slots) : 0;

  return (
    <div className="inline-flex items-center gap-1.5 px-1.5 py-0.5 rounded-[3px] bg-[#0F172A] border border-slate-800/90 font-mono-num shrink-0">
      <span
        className={`min-w-[20px] text-right text-[11px] font-semibold leading-none ${toneClass}`}
      >
        {qtyText}
      </span>
      <span className="h-2.5 w-px bg-slate-800 shrink-0" aria-hidden="true" />
      <span className="inline-flex items-center gap-1 text-[10px] leading-none text-slate-400">
        <span className="inline-flex items-center gap-0.5 w-[22px]" aria-hidden="true">
          {Array.from({ length: 4 }).map((_, i) => (
            <span
              key={i}
              className={`w-1 h-2 rounded-[1px] ${
                i < filledPips ? pipTone : 'bg-slate-800/90'
              }`}
            />
          ))}
        </span>
        <span className="min-w-[18px] text-right">
          {slots > 0 ? `${slots}s` : 'log'}
        </span>
      </span>
    </div>
  );
}

function FeatureRouteActions({
  endpoint,
  onSetStart,
  onSetGoal,
}: {
  endpoint: RouteEndpoint;
  onSetStart: (pt: RouteEndpoint) => void;
  onSetGoal: (pt: RouteEndpoint) => void;
}) {
  return (
    <div className="grid grid-cols-2 gap-2">
      <button
        type="button"
        onClick={() => onSetStart(endpoint)}
        className="flex items-center justify-center gap-1.5 px-2.5 py-1.5 text-xs font-medium rounded bg-slate-800 hover:bg-slate-700 text-emerald-300 border border-slate-700 cursor-pointer"
      >
        <Navigation className="h-3 w-3" aria-hidden="true" />
        <span>Start (A)</span>
      </button>
      <button
        type="button"
        onClick={() => onSetGoal(endpoint)}
        className="flex items-center justify-center gap-1.5 px-2.5 py-1.5 text-xs font-medium rounded bg-sky-500 hover:bg-sky-400 text-slate-950 cursor-pointer"
      >
        <ArrowRight className="h-3 w-3" aria-hidden="true" />
        <span>Route Here</span>
      </button>
    </div>
  );
}

interface ZoneInspectorProps {
  level: LevelDetailResponse;
  route: RouteResult | null;
  routeError: string | null;
  startPoint: RouteEndpoint | null;
  goalPoint: RouteEndpoint | null;
  respectRoadblocks: boolean;
  session: MissionSessionState;
  finishedQuests: Set<string>;
  trackedMissionName: string | null;
  parallelActiveCount: number;
  selectedFeature: SelectedFeature | null;
  onToggleRespectRoadblocks: () => void;
  onToggleBlockerFinished: (questId: string) => void;
  onSetAllBlockersBuilt: (built: boolean) => void;
  onSetStart: (pt: RouteEndpoint) => void;
  onSetGoal: (pt: RouteEndpoint) => void;
  onJumpToLevel: (levelId: string) => void;
}

export function ZoneInspector({
  level,
  route,
  routeError,
  startPoint,
  goalPoint,
  respectRoadblocks,
  session,
  finishedQuests,
  trackedMissionName,
  parallelActiveCount,
  selectedFeature,
  onToggleRespectRoadblocks,
  onToggleBlockerFinished,
  onSetAllBlockersBuilt,
  onSetStart,
  onSetGoal,
  onJumpToLevel,
}: ZoneInspectorProps) {
  const groupedBlockers = useMemo(
    () => groupBlockersByQuest(level.rnav.blockers),
    [level.rnav.blockers],
  );
  const avoidedIds = useMemo(
    () => createNormalizedQuestSet(route?.avoidedBlockers ?? []),
    [route?.avoidedBlockers],
  );
  const crossedBuiltIds = useMemo(
    () => createNormalizedQuestSet(route?.crossedBuiltBlockers ?? []),
    [route?.crossedBuiltBlockers],
  );
  const builtCount = groupedBlockers.filter((b) =>
    isQuestIdInSet(b.questId, finishedQuests),
  ).length;

  const activeCargoDemand = useMemo(
    () => aggregateParallelCargoDemand(level.missions, session),
    [level.missions, session],
  );
  const activeDemandTotals = useMemo(() => {
    let units = 0;
    let slots = 0;
    for (const item of activeCargoDemand) {
      units += item.totalUnits;
      slots += item.totalSlots;
    }
    return { units, slots };
  }, [activeCargoDemand]);

  const selectedZone =
    selectedFeature?.kind === 'zone' ? selectedFeature.zone ?? null : null;

  const zoneCargoDemand = useMemo(
    () =>
      selectedZone
        ? getZoneCargoDemand(selectedZone.n, level.missions, session)
        : [],
    [selectedZone, level.missions, session],
  );
  const zoneDemandOpenTotals = useMemo(() => {
    let units = 0;
    let slots = 0;
    for (const item of zoneCargoDemand) {
      if (item.status === 'completed') continue;
      units += item.count;
      slots += item.totalSlots;
    }
    return { units, slots };
  }, [zoneCargoDemand]);

  const zoneCargoSupply = useMemo(
    () =>
      selectedZone && selectedZone.loads.length > 0
        ? getZoneCargoSupplyStatus(selectedZone.loads, level.missions, session)
        : [],
    [selectedZone, level.missions, session],
  );

  return (
    <aside
      aria-label="Route and zone inspector"
      className="w-80 shrink-0 border-l border-slate-800 bg-[#0F172A] flex flex-col min-h-0 overflow-y-auto"
    >
      {/* Active Mission Context & Combined Cargo Demand (when set) */}
      {(trackedMissionName || parallelActiveCount > 0) && (
        <section className="px-4 py-2.5 border-b border-slate-800 bg-[#0B1120]/70 space-y-2.5 text-xs">
          <div className="flex items-center justify-between gap-2">
            <div className="flex items-center gap-1.5 min-w-0">
              <Crosshair className="h-3.5 w-3.5 text-sky-400 shrink-0" aria-hidden="true" />
              <span className="truncate text-slate-200 font-medium">
                {trackedMissionName || 'No HUD focus'}
              </span>
            </div>
            {parallelActiveCount > 0 && (
              <TacticalStatusBadge
                label={`+${parallelActiveCount} Parallel`}
                className="bg-emerald-500/15 text-emerald-300 border-emerald-500/40"
                dotClass="bg-emerald-400"
              />
            )}
          </div>

          {activeCargoDemand.length > 0 && (
            <div
              data-testid="inspector-active-cargo-demand"
              className="pt-2 border-t border-slate-800/80 space-y-1.5"
            >
              <div className="flex items-center justify-between gap-2">
                <span className="flex items-center gap-1.5 text-[10px] font-semibold uppercase tracking-wider text-slate-400">
                  <Boxes className="h-3 w-3 text-slate-400" aria-hidden="true" />
                  <span>Active Cargo Demand</span>
                </span>
                <span className="font-mono-num text-[10px] text-slate-400">
                  {activeDemandTotals.units}u &middot; {activeDemandTotals.slots}s
                </span>
              </div>
              <ul className="divide-y divide-slate-800/70 border border-slate-800/90 rounded bg-[#0B1120] overflow-hidden">
                {activeCargoDemand.map((item) => {
                  const hasTracked = item.trackedUnits > 0;
                  const hasParallel = item.parallelUnits > 0;
                  const badge =
                    hasTracked && hasParallel
                      ? {
                          label: `Split ${item.trackedUnits}+${item.parallelUnits}`,
                          className: 'bg-sky-500/15 text-sky-300 border-sky-500/40',
                          dotClass: 'bg-sky-400',
                          railClass: 'border-l-sky-400/80',
                          title: `Tracked ×${item.trackedUnits} · Parallel ×${item.parallelUnits}`,
                        }
                      : hasTracked
                        ? { ...MISSION_BADGE_STYLE.tracked, title: undefined }
                        : { ...MISSION_BADGE_STYLE.active_parallel, title: undefined };
                  return (
                    <li
                      key={item.cargoId}
                      className={`px-2 py-1.5 border-l-2 ${badge.railClass} flex items-center justify-between gap-2`}
                    >
                      <div className="min-w-0 flex items-center gap-1.5">
                        <span className="text-xs text-slate-100 font-medium truncate">
                          {item.cargoName}
                        </span>
                        <TacticalStatusBadge
                          label={badge.label}
                          className={badge.className}
                          dotClass={badge.dotClass}
                          title={badge.title}
                        />
                      </div>
                      <CargoQuantityIndicator
                        qtyText={`×${item.totalUnits}`}
                        slots={item.totalSlots}
                        tone={hasTracked ? 'sky' : 'emerald'}
                      />
                    </li>
                  );
                })}
              </ul>
            </div>
          )}
        </section>
      )}

      {/* Route Telemetry Section */}
      <section className="p-4 border-b border-slate-800 space-y-3">
        <div className="flex items-center justify-between gap-2">
          <h2 className="text-xs font-semibold uppercase tracking-wider text-slate-400">
            RNAV Road Routing
          </h2>
          <span className="font-mono-num text-[11px] text-slate-400">
            {level.rnav.gridW}&times;{level.rnav.gridH} &middot; {level.rnav.cellMeters}m
          </span>
        </div>

        {/* Endpoints */}
        <div className="bg-[#0B1120] border border-slate-800 rounded-md p-2.5 space-y-1.5 text-xs">
          <div className="flex items-center justify-between gap-2">
            <span className="font-mono-num text-emerald-400 font-semibold shrink-0">A</span>
            <span className="truncate flex-1 text-slate-200">
              {startPoint ? startPoint.label : 'Click map or zone to set Start'}
            </span>
          </div>
          <div className="flex items-center justify-between gap-2">
            <span className="font-mono-num text-amber-400 font-semibold shrink-0">B</span>
            <span className="truncate flex-1 text-slate-200">
              {goalPoint ? goalPoint.label : 'Click map or zone to set Goal'}
            </span>
          </div>
        </div>

        {routeError && (
          <div className="text-xs text-rose-400 bg-rose-950/40 border border-rose-900/60 rounded-md px-2.5 py-2">
            {routeError}
          </div>
        )}

        {/* Built Bridge Crossing / Detour Banner */}
        {route?.valid && route.crossedBuiltBlockers && route.crossedBuiltBlockers.length > 0 && (
          <div
            data-testid="route-crossed-built-banner"
            className="flex items-start gap-2 text-xs bg-emerald-950/40 border border-emerald-800/60 rounded-md px-2.5 py-2 text-emerald-200"
          >
            <CheckCircle2 className="h-3.5 w-3.5 text-emerald-400 shrink-0 mt-0.5" aria-hidden="true" />
            <div className="min-w-0">
              <div className="font-medium text-emerald-300">Direct via built bridge</div>
              <div className="text-[11px] text-emerald-200/80 truncate">
                {(route.crossedBuiltBlockerNames || route.crossedBuiltBlockers).join(', ')}
              </div>
            </div>
          </div>
        )}

        {route?.valid && route.avoidedBlockers.length > 0 && (
          <div
            data-testid="route-detour-banner"
            className="flex items-start justify-between gap-2 text-xs bg-amber-950/35 border border-amber-800/60 rounded-md px-2.5 py-2 text-amber-200"
          >
            <div className="flex items-start gap-2 min-w-0">
              <AlertTriangle className="h-3.5 w-3.5 text-amber-400 shrink-0 mt-0.5" aria-hidden="true" />
              <div className="min-w-0">
                <div className="font-medium text-amber-300">
                  Detouring around blocked bridge
                  {route.detourSavedMeters ? ` (~${formatMeters(route.detourSavedMeters)} longer)` : ''}
                </div>
                <div className="text-[11px] text-amber-200/80 truncate">
                  {(route.avoidedBlockerNames || route.avoidedBlockers).join(', ')}
                </div>
              </div>
            </div>
            <button
              type="button"
              onClick={() => onToggleBlockerFinished(route.avoidedBlockers[0])}
              className="shrink-0 px-2 py-1 text-[11px] font-medium rounded bg-amber-500/20 hover:bg-amber-500/30 border border-amber-500/40 text-amber-200 cursor-pointer whitespace-nowrap"
            >
              Mark Built
            </button>
          </div>
        )}

        {/* Metric Strip */}
        <div className="grid grid-cols-2 gap-2">
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-2.5">
            <div className="text-[11px] text-slate-400">Road Distance</div>
            <div
              data-testid="metric-road-distance"
              className="mt-0.5 text-base font-semibold font-mono-num text-slate-50"
            >
              {route?.valid ? formatMeters(route.roadMeters) : '—'}
            </div>
          </div>
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-2.5">
            <div className="text-[11px] text-slate-400">Straight Line</div>
            <div className="mt-0.5 text-base font-semibold font-mono-num text-slate-300">
              {route?.valid ? formatMeters(route.straightMeters) : '—'}
            </div>
          </div>
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-2.5">
            <div className="text-[11px] text-slate-400">Detour Ratio</div>
            <div className="mt-0.5 text-sm font-semibold font-mono-num text-sky-400">
              {route?.valid ? `${route.detourRatio.toFixed(2)}x` : '—'}
            </div>
          </div>
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-2.5">
            <div className="text-[11px] text-slate-400">A* Solve Time</div>
            <div className="mt-0.5 text-sm font-semibold font-mono-num text-slate-200">
              {route?.valid ? `${route.computeMs.toFixed(1)} ms` : '—'}
            </div>
          </div>
        </div>

        {route?.valid && (
          <div className="flex items-center justify-between text-[11px] text-slate-400 font-mono-num pt-0.5">
            <span>{route.nodesExpanded.toLocaleString()} nodes</span>
            <span>{route.points.length} waypoints</span>
            <span>{route.cacheHit ? 'Cache hit' : 'Fresh solve'}</span>
          </div>
        )}
      </section>

      {/* Roadblocks & Bridges Section (deduplicated per unique quest) */}
      <section className="p-4 border-b border-slate-800 space-y-2.5">
        <div className="flex items-center justify-between gap-2">
          <h2
            data-testid="bridges-count-heading"
            className="text-xs font-semibold uppercase tracking-wider text-slate-400"
          >
            Bridges ({builtCount}/{groupedBlockers.length} built)
          </h2>
          <label className="flex items-center gap-1.5 text-[11px] text-slate-300 cursor-pointer select-none">
            <input
              type="checkbox"
              checked={respectRoadblocks}
              onChange={onToggleRespectRoadblocks}
              className="accent-sky-500 rounded cursor-pointer"
            />
            <span>Avoid blocked</span>
          </label>
        </div>

        {groupedBlockers.length > 1 && (
          <div className="flex items-center justify-end gap-2 text-[11px]">
            <button
              type="button"
              onClick={() => onSetAllBlockersBuilt(true)}
              className="text-emerald-400 hover:text-emerald-300 cursor-pointer"
            >
              Mark all built
            </button>
            <span className="text-slate-700">&middot;</span>
            <button
              type="button"
              onClick={() => onSetAllBlockersBuilt(false)}
              className="text-slate-400 hover:text-slate-200 cursor-pointer"
            >
              Reset all
            </button>
          </div>
        )}

        {groupedBlockers.length === 0 ? (
          <p className="text-xs text-slate-500">
            No quest-gated roadblocks encoded in this map&apos;s .rnav file.
          </p>
        ) : (
          <div className="space-y-1 max-h-60 overflow-y-auto pr-1">
            {groupedBlockers.map((rb) => {
              const repaired = isQuestIdInSet(rb.questId, finishedQuests);
              const isAvoided = isQuestIdInSet(rb.questId, avoidedIds);
              const isCrossedBuilt = isQuestIdInSet(rb.questId, crossedBuiltIds);
              return (
                <button
                  key={rb.questId}
                  type="button"
                  data-testid={`blocker-toggle-${rb.questId}`}
                  data-span-count={rb.spanCount}
                  onClick={() => onToggleBlockerFinished(rb.questId)}
                  aria-pressed={repaired}
                  className={`w-full text-left flex items-center justify-between gap-2 px-2.5 py-1.5 rounded-md bg-[#0B1120] border transition-colors cursor-pointer ${
                    isCrossedBuilt
                      ? 'border-emerald-600/70'
                      : isAvoided
                        ? 'border-amber-600/70'
                        : 'border-slate-800 hover:border-slate-700'
                  }`}
                >
                  <span className="flex items-center gap-2 min-w-0">
                    {repaired ? (
                      <CheckSquare className="h-3.5 w-3.5 text-emerald-400 shrink-0" aria-hidden="true" />
                    ) : (
                      <Square className="h-3.5 w-3.5 text-rose-400 shrink-0" aria-hidden="true" />
                    )}
                    <span className="text-xs text-slate-200 truncate">{rb.questName}</span>
                    {rb.spanCount > 1 && (
                      <span className="text-[10px] font-mono-num text-slate-400 shrink-0">
                        {rb.spanCount} spans
                      </span>
                    )}
                  </span>
                  <span
                    className={`text-[11px] font-mono-num shrink-0 ${
                      isCrossedBuilt
                        ? 'text-emerald-300 font-semibold'
                        : repaired
                          ? 'text-emerald-400'
                          : isAvoided
                            ? 'text-amber-400 font-semibold'
                            : 'text-rose-400'
                    }`}
                  >
                    {isCrossedBuilt
                      ? 'Used'
                      : repaired
                        ? 'Built'
                        : isAvoided
                          ? 'Detour'
                          : 'Blocked'}
                  </span>
                </button>
              );
            })}
          </div>
        )}
      </section>

      {/* Selected Zone / Vehicle / Blocker Detail */}
      <section className="p-4 flex-1 space-y-3">
        <h2 className="text-xs font-semibold uppercase tracking-wider text-slate-400">
          Selected Feature
        </h2>

        {!selectedFeature && (
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-3 text-xs text-slate-400 space-y-2">
            <p>
              Select any zone, vehicle, or bridge pin on the map to inspect cargo stock, toggle
              built state, or set route endpoints.
            </p>
            <div className="pt-1 border-t border-slate-800/80 grid grid-cols-2 gap-2 font-mono-num text-[11px]">
              <div>
                <span className="text-slate-500">Zones:</span>{' '}
                <span className="text-slate-200">{level.zones.length}</span>
              </div>
              <div>
                <span className="text-slate-500">Vehicles:</span>{' '}
                <span className="text-slate-200">{level.vehicles.length}</span>
              </div>
              <div>
                <span className="text-slate-500">Missions:</span>{' '}
                <span className="text-slate-200">{level.missions.length}</span>
              </div>
              <div>
                <span className="text-slate-500">Road Grid:</span>{' '}
                <span className="text-slate-200">{level.rnav.roadCoveragePct}%</span>
              </div>
            </div>
          </div>
        )}

        {selectedFeature?.kind === 'zone' && selectedFeature.zone && (
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-3 space-y-3">
            <div>
              <div className="text-[11px] font-medium text-sky-400">
                {ZONE_LABELS[classifyZone(selectedFeature.zone)]}
              </div>
              <div className="text-sm font-semibold text-slate-50 mt-0.5">
                {selectedFeature.zone.displayName}
              </div>
              <div className="text-[11px] font-mono-num text-slate-500 mt-0.5">
                X {selectedFeature.zone.x.toFixed(1)} &middot; Z {selectedFeature.zone.z.toFixed(1)}
              </div>
            </div>

            <FeatureRouteActions
              endpoint={{
                x: selectedFeature.zone.x,
                z: selectedFeature.zone.z,
                label: selectedFeature.zone.displayName,
              }}
              onSetStart={onSetStart}
              onSetGoal={onSetGoal}
            />

            {selectedFeature.zone.gwTo && (
              <button
                type="button"
                onClick={() => onJumpToLevel(selectedFeature.zone!.gwTo)}
                className="w-full flex items-center justify-between px-2.5 py-2 rounded bg-cyan-950/40 border border-cyan-800/50 text-xs text-cyan-300 hover:bg-cyan-900/40 cursor-pointer"
              >
                <span>Open connected map</span>
                <ExternalLink className="h-3.5 w-3.5" aria-hidden="true" />
              </button>
            )}

            {zoneCargoDemand.length > 0 && (
              <div
                data-testid="zone-cargo-demand"
                className="pt-2.5 border-t border-slate-800 space-y-2"
              >
                <div className="flex items-center justify-between gap-2">
                  <div className="flex items-center gap-1.5 text-[11px] font-semibold uppercase tracking-wider text-slate-300">
                    <Boxes className="h-3 w-3 text-sky-400" aria-hidden="true" />
                    <span>Cargo Demand ({zoneCargoDemand.length})</span>
                  </div>
                  <span className="font-mono-num text-[10px] text-slate-400">
                    {zoneDemandOpenTotals.units > 0
                      ? `${zoneDemandOpenTotals.units}u · ${zoneDemandOpenTotals.slots}s open`
                      : 'All delivered'}
                  </span>
                </div>
                <ul className="divide-y divide-slate-800/75 border border-slate-800 rounded bg-[#080D18] overflow-hidden">
                  {zoneCargoDemand.map((item, idx) => {
                    const badge = MISSION_BADGE_STYLE[item.status];
                    const isDone = item.status === 'completed';
                    const qtyTone =
                      item.status === 'tracked'
                        ? 'sky'
                        : item.status === 'active_parallel'
                          ? 'emerald'
                          : item.status === 'task_at_giver'
                            ? 'amber'
                            : 'neutral';
                    return (
                      <li
                        key={`${item.missionId}-${item.cargoId}-${idx}`}
                        className={`px-2.5 py-2 border-l-2 ${badge.railClass} space-y-1 ${isDone ? 'opacity-60' : ''}`}
                      >
                        <div className="flex items-center justify-between gap-2">
                          <span
                            className={`text-xs font-medium truncate ${
                              isDone ? 'line-through text-slate-400' : 'text-slate-100'
                            }`}
                          >
                            {item.cargoName}
                          </span>
                          <CargoQuantityIndicator
                            qtyText={`×${item.count}`}
                            slots={item.totalSlots}
                            tone={qtyTone}
                            muted={isDone}
                          />
                        </div>
                        <div className="flex items-center justify-between gap-2">
                          <span className="flex items-center gap-1 min-w-0 text-[11px] text-slate-400">
                            {item.isInfra && (
                              <Wrench
                                className="h-2.5 w-2.5 text-amber-400 shrink-0"
                                aria-label="Infrastructure mission"
                              />
                            )}
                            <span className="truncate">{item.missionName}</span>
                          </span>
                          <TacticalStatusBadge
                            label={badge.label}
                            className={badge.className}
                            dotClass={badge.dotClass}
                          />
                        </div>
                      </li>
                    );
                  })}
                </ul>
              </div>
            )}

            {zoneCargoSupply.length > 0 && (
              <div
                data-testid="zone-cargo-supply"
                className="pt-2.5 border-t border-slate-800 space-y-2"
              >
                <div className="flex items-center justify-between gap-2">
                  <div className="flex items-center gap-1.5 text-[11px] font-semibold uppercase tracking-wider text-slate-300">
                    <Package className="h-3 w-3 text-emerald-400" aria-hidden="true" />
                    <span>Available Cargo ({zoneCargoSupply.length})</span>
                  </div>
                  <span className="font-mono-num text-[10px] text-slate-500">
                    Stock &middot; Slots
                  </span>
                </div>
                <ul className="divide-y divide-slate-800/75 border border-slate-800 rounded bg-[#080D18] overflow-hidden">
                  {zoneCargoSupply.map((item, idx) => {
                    const stockBadge = STOCK_BADGE_STYLE[item.stockState];
                    const isDepleted = item.stockState === 'depleted';
                    const qtyTone =
                      item.stockState === 'depleted' || item.stockState === 'shortage'
                        ? 'rose'
                        : item.stockState === 'low'
                          ? 'amber'
                          : item.demandTier === 'tracked'
                            ? 'sky'
                            : item.demandTier === 'parallel'
                              ? 'emerald'
                              : 'neutral';

                    const railClass =
                      item.stockState === 'depleted' ||
                      item.stockState === 'shortage' ||
                      item.stockState === 'low'
                        ? stockBadge.railClass
                        : item.demandTier === 'tracked'
                          ? MISSION_BADGE_STYLE.tracked.railClass
                          : item.demandTier === 'parallel'
                            ? MISSION_BADGE_STYLE.active_parallel.railClass
                            : stockBadge.railClass;

                    const demandBadge =
                      item.demandTier === 'tracked'
                        ? {
                            label: `Need ×${item.trackedDemand} · Tracked`,
                            className: MISSION_BADGE_STYLE.tracked.className,
                            dotClass: MISSION_BADGE_STYLE.tracked.dotClass,
                          }
                        : item.demandTier === 'parallel'
                          ? {
                              label: `Need ×${item.parallelDemand} · Parallel`,
                              className: MISSION_BADGE_STYLE.active_parallel.className,
                              dotClass: MISSION_BADGE_STYLE.active_parallel.dotClass,
                            }
                          : item.demandTier === 'open'
                            ? {
                                label: `Map Demand ×${item.openDemand}`,
                                className: 'bg-slate-800/80 text-slate-300 border-slate-700/80',
                                dotClass: undefined,
                              }
                            : null;

                    return (
                      <li
                        key={`${item.cargoId}-${idx}`}
                        className={`px-2.5 py-2 border-l-2 ${railClass} space-y-1.5 ${isDepleted ? 'opacity-60' : ''}`}
                      >
                        <div className="flex items-center justify-between gap-2">
                          <span
                            className={`text-xs font-medium truncate ${
                              isDepleted ? 'line-through text-slate-400' : 'text-slate-100'
                            }`}
                          >
                            {item.cargoName}
                          </span>
                          <CargoQuantityIndicator
                            qtyText={item.stock < 0 ? '∞' : `×${item.stock}`}
                            slots={item.slotsPerUnit}
                            tone={qtyTone}
                            muted={isDepleted}
                          />
                        </div>
                        <div className="flex items-center justify-between gap-1.5 flex-wrap">
                          <TacticalStatusBadge
                            label={stockBadge.label}
                            className={stockBadge.className}
                            dotClass={stockBadge.dotClass}
                          />
                          {demandBadge && (
                            <TacticalStatusBadge
                              label={demandBadge.label}
                              className={demandBadge.className}
                              dotClass={demandBadge.dotClass}
                            />
                          )}
                        </div>
                      </li>
                    );
                  })}
                </ul>
              </div>
            )}
          </div>
        )}

        {selectedFeature?.kind === 'vehicle' && selectedFeature.vehicle && (
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-3 space-y-3">
            <div>
              <div className="text-[11px] font-medium text-amber-400">
                World Vehicle &middot; {selectedFeature.vehicle.kind.replace(/_/g, ' ')}
              </div>
              <div className="text-sm font-semibold text-slate-50 mt-0.5">
                {selectedFeature.vehicle.displayName}
              </div>
              <div className="text-[11px] font-mono-num text-slate-400 mt-1">
                Fuel: {Math.round(selectedFeature.vehicle.fuel)}% &middot; X{' '}
                {selectedFeature.vehicle.x.toFixed(1)} &middot; Z{' '}
                {selectedFeature.vehicle.z.toFixed(1)}
              </div>
              {selectedFeature.vehicle.task && (
                <div className="text-[11px] font-mono-num text-slate-500 mt-1 break-all">
                  Task: {selectedFeature.vehicle.task}
                </div>
              )}
            </div>
            <FeatureRouteActions
              endpoint={{
                x: selectedFeature.vehicle.x,
                z: selectedFeature.vehicle.z,
                label: selectedFeature.vehicle.displayName,
              }}
              onSetStart={onSetStart}
              onSetGoal={onSetGoal}
            />
          </div>
        )}

        {selectedFeature?.kind === 'blocker' && selectedFeature.blocker && (
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-3 space-y-3">
            <div>
              <div
                className={`text-[11px] font-medium ${
                  isQuestIdInSet(selectedFeature.blocker.questId, finishedQuests)
                    ? 'text-emerald-400'
                    : 'text-rose-400'
                }`}
              >
                {isQuestIdInSet(selectedFeature.blocker.questId, finishedQuests)
                  ? 'Built Bridge / Cleared Roadblock'
                  : 'Blocked Bridge / Roadblock'}
              </div>
              <div className="text-sm font-semibold text-slate-50 mt-0.5">
                {selectedFeature.blocker.questName}
              </div>
              <div className="text-[11px] font-mono-num text-slate-500 mt-0.5 break-all">
                {selectedFeature.blocker.questId}
              </div>
              <div className="text-[11px] font-mono-num text-slate-400 mt-1">
                Radius {selectedFeature.blocker.radius}m &middot; X {selectedFeature.blocker.x} &middot; Z{' '}
                {selectedFeature.blocker.z}
              </div>
            </div>
            <div className="grid grid-cols-2 gap-2">
              <button
                type="button"
                onClick={() => onToggleBlockerFinished(selectedFeature.blocker!.questId)}
                className="px-2.5 py-1.5 text-xs font-medium rounded bg-slate-800 hover:bg-slate-700 text-slate-100 border border-slate-700 cursor-pointer"
              >
                {isQuestIdInSet(selectedFeature.blocker.questId, finishedQuests)
                  ? 'Mark Blocked'
                  : 'Mark Built'}
              </button>
              <button
                type="button"
                onClick={() =>
                  onSetGoal({
                    x: selectedFeature.blocker!.x,
                    z: selectedFeature.blocker!.z,
                    label: selectedFeature.blocker!.questName,
                  })
                }
                className="px-2.5 py-1.5 text-xs font-medium rounded bg-sky-500 hover:bg-sky-400 text-slate-950 cursor-pointer"
              >
                Route Here
              </button>
            </div>
          </div>
        )}
      </section>
    </aside>
  );
}
