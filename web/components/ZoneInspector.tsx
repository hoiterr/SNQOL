import { ArrowRight, CheckSquare, Square, Navigation, ExternalLink, Package } from 'lucide-react';
import type { LevelDetailResponse, RouteResult } from '../../server/types';
import type { RouteEndpoint, SelectedFeature } from './MapCanvas';
import { classifyZone, formatMeters, ZONE_LABELS } from '../lib/api';

interface ZoneInspectorProps {
  level: LevelDetailResponse;
  route: RouteResult | null;
  routeError: string | null;
  startPoint: RouteEndpoint | null;
  goalPoint: RouteEndpoint | null;
  respectRoadblocks: boolean;
  finishedQuests: Set<string>;
  selectedFeature: SelectedFeature | null;
  onToggleRespectRoadblocks: () => void;
  onToggleBlockerFinished: (questId: string) => void;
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
  finishedQuests,
  selectedFeature,
  onToggleRespectRoadblocks,
  onToggleBlockerFinished,
  onSetStart,
  onSetGoal,
  onJumpToLevel,
}: ZoneInspectorProps) {
  return (
    <aside
      aria-label="Route and zone inspector"
      className="w-80 shrink-0 border-l border-slate-800 bg-[#0F172A] flex flex-col min-h-0 overflow-y-auto"
    >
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
            <span>{route.cacheHit ? 'Layer cache hit' : 'Layer built'}</span>
          </div>
        )}
      </section>

      {/* Roadblocks & Bridges Section */}
      <section className="p-4 border-b border-slate-800 space-y-2.5">
        <div className="flex items-center justify-between gap-2">
          <h2 className="text-xs font-semibold uppercase tracking-wider text-slate-400">
            Bridges &amp; Roadblocks ({level.rnav.blockers.length})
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

        {level.rnav.blockers.length === 0 ? (
          <p className="text-xs text-slate-500">
            No quest-gated roadblocks encoded in this map&apos;s .rnav file.
          </p>
        ) : (
          <div className="space-y-1 max-h-60 overflow-y-auto pr-1">
            {level.rnav.blockers.map((rb) => {
              const repaired = finishedQuests.has(rb.questId);
              return (
                <button
                  key={`${rb.questId}-${rb.index}`}
                  type="button"
                  onClick={() => onToggleBlockerFinished(rb.questId)}
                  aria-pressed={repaired}
                  className="w-full text-left flex items-center justify-between gap-2 px-2.5 py-1.5 rounded-md bg-[#0B1120] border border-slate-800 hover:border-slate-700 transition-colors cursor-pointer"
                >
                  <span className="flex items-center gap-2 min-w-0">
                    {repaired ? (
                      <CheckSquare className="h-3.5 w-3.5 text-emerald-400 shrink-0" aria-hidden="true" />
                    ) : (
                      <Square className="h-3.5 w-3.5 text-rose-400 shrink-0" aria-hidden="true" />
                    )}
                    <span className="text-xs text-slate-200 truncate">{rb.questName}</span>
                  </span>
                  <span
                    className={`text-[11px] font-mono-num shrink-0 ${
                      repaired ? 'text-emerald-400' : 'text-rose-400'
                    }`}
                  >
                    {repaired ? 'Open' : 'Blocked'}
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
            <p>Select any zone, vehicle, or roadblock pin on the map to inspect cargo stock, gateway links, or set route endpoints.</p>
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

            <div className="grid grid-cols-2 gap-2">
              <button
                type="button"
                onClick={() =>
                  onSetStart({
                    x: selectedFeature.zone!.x,
                    z: selectedFeature.zone!.z,
                    label: selectedFeature.zone!.displayName,
                  })
                }
                className="flex items-center justify-center gap-1.5 px-2.5 py-1.5 text-xs font-medium rounded bg-slate-800 hover:bg-slate-700 text-emerald-300 border border-slate-700 cursor-pointer"
              >
                <Navigation className="h-3 w-3" aria-hidden="true" />
                <span>Start (A)</span>
              </button>
              <button
                type="button"
                onClick={() =>
                  onSetGoal({
                    x: selectedFeature.zone!.x,
                    z: selectedFeature.zone!.z,
                    label: selectedFeature.zone!.displayName,
                  })
                }
                className="flex items-center justify-center gap-1.5 px-2.5 py-1.5 text-xs font-medium rounded bg-sky-500 hover:bg-sky-400 text-slate-950 cursor-pointer"
              >
                <ArrowRight className="h-3 w-3" aria-hidden="true" />
                <span>Route Here</span>
              </button>
            </div>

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

            {selectedFeature.zone.loads.length > 0 && (
              <div className="pt-2 border-t border-slate-800 space-y-1.5">
                <div className="flex items-center gap-1.5 text-[11px] font-semibold uppercase tracking-wider text-slate-400">
                  <Package className="h-3 w-3" aria-hidden="true" />
                  <span>Available Cargo ({selectedFeature.zone.loads.length})</span>
                </div>
                <ul className="space-y-1">
                  {selectedFeature.zone.loads.map((ld, idx) => (
                    <li
                      key={`${ld.c}-${idx}`}
                      className="flex items-center justify-between text-xs text-slate-200"
                    >
                      <span className="truncate">{ld.displayName || ld.c}</span>
                      <span className="font-mono-num text-[11px] text-slate-400 shrink-0 ml-2">
                        {ld.n < 0 ? '∞' : `×${ld.n}`} &middot;{' '}
                        {ld.slots && ld.slots > 0 ? `${ld.slots}s` : 'log'}
                      </span>
                    </li>
                  ))}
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
            <div className="grid grid-cols-2 gap-2">
              <button
                type="button"
                onClick={() =>
                  onSetStart({
                    x: selectedFeature.vehicle!.x,
                    z: selectedFeature.vehicle!.z,
                    label: selectedFeature.vehicle!.displayName,
                  })
                }
                className="px-2.5 py-1.5 text-xs font-medium rounded bg-slate-800 hover:bg-slate-700 text-emerald-300 border border-slate-700 cursor-pointer"
              >
                Start (A)
              </button>
              <button
                type="button"
                onClick={() =>
                  onSetGoal({
                    x: selectedFeature.vehicle!.x,
                    z: selectedFeature.vehicle!.z,
                    label: selectedFeature.vehicle!.displayName,
                  })
                }
                className="px-2.5 py-1.5 text-xs font-medium rounded bg-sky-500 hover:bg-sky-400 text-slate-950 cursor-pointer"
              >
                Route Here
              </button>
            </div>
          </div>
        )}

        {selectedFeature?.kind === 'blocker' && selectedFeature.blocker && (
          <div className="bg-[#0B1120] border border-slate-800 rounded-md p-3 space-y-3">
            <div>
              <div className="text-[11px] font-medium text-rose-400">Roadblock / Bridge</div>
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
                {finishedQuests.has(selectedFeature.blocker.questId) ? 'Mark Blocked' : 'Mark Repaired'}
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
