import { useMemo, useState } from 'react';
import {
  Search,
  MapPin,
  Wrench,
  Crosshair,
  Layers,
  CheckCircle2,
  Lock,
  Navigation,
} from 'lucide-react';
import type { LevelDetailResponse, MissionEntry } from '../../server/types';
import { formatCurrency } from '../lib/api';
import {
  aggregateParallelCargoDemand,
  evaluateMissionStatus,
  type MissionLifecycleStatus,
  type MissionSessionState,
} from '../lib/missionLifecycle';

interface MissionsViewProps {
  level: LevelDetailResponse;
  session: MissionSessionState;
  onTrackMission: (questId: string) => void;
  onToggleParallel: (questId: string) => void;
  onToggleCompleted: (questId: string) => void;
  onLocateMission: (mission: MissionEntry, alsoRoute?: boolean) => void;
}

type MissionFilter = 'all' | 'active' | 'contract' | 'task' | 'infra';

const STATUS_META: Record<
  MissionLifecycleStatus,
  { label: string; className: string }
> = {
  tracked: { label: 'Tracked (HUD)', className: 'text-sky-400 font-semibold' },
  active_parallel: { label: 'Active (Parallel)', className: 'text-emerald-400 font-medium' },
  ready_contract: { label: 'Ready (Menu)', className: 'text-slate-200' },
  task_at_giver: { label: 'Accept at Giver', className: 'text-amber-300' },
  locked: { label: 'Locked', className: 'text-slate-500' },
  completed: { label: 'Completed', className: 'text-emerald-500/80' },
};

export function MissionsView({
  level,
  session,
  onTrackMission,
  onToggleParallel,
  onToggleCompleted,
  onLocateMission,
}: MissionsViewProps) {
  const [query, setQuery] = useState('');
  const [filter, setFilter] = useState<MissionFilter>('all');

  const evaluated = useMemo(() => {
    const orderRank: Record<MissionLifecycleStatus, number> = {
      tracked: 0,
      active_parallel: 1,
      ready_contract: 2,
      task_at_giver: 3,
      locked: 4,
      completed: 5,
    };
    return level.missions
      .map((m) => evaluateMissionStatus(m, session))
      .sort(
        (a, b) =>
          orderRank[a.status] - orderRank[b.status] ||
          Number(b.mission.infra) - Number(a.mission.infra) ||
          a.mission.name.localeCompare(b.mission.name),
      );
  }, [level.missions, session]);

  const counts = useMemo(() => {
    let contracts = 0;
    let tasks = 0;
    let infra = 0;
    let active = 0;
    let completed = 0;
    for (const ev of evaluated) {
      if (ev.mission.source === 'contract') contracts++;
      else tasks++;
      if (ev.mission.infra) infra++;
      if (ev.canProgressInParallel) active++;
      if (ev.status === 'completed') completed++;
    }
    return { all: evaluated.length, active, contracts, tasks, infra, completed };
  }, [evaluated]);

  const parallelCargo = useMemo(
    () => aggregateParallelCargoDemand(level.missions, session),
    [level.missions, session],
  );

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return evaluated.filter(({ mission: m, canProgressInParallel }) => {
      if (filter === 'active' && !canProgressInParallel) return false;
      if (filter === 'contract' && m.source !== 'contract') return false;
      if (filter === 'task' && m.source !== 'task') return false;
      if (filter === 'infra' && !m.infra) return false;
      if (!q) return true;
      return (
        m.name.toLowerCase().includes(q) ||
        m.id.toLowerCase().includes(q) ||
        m.giverName.toLowerCase().includes(q) ||
        m.cargoSummary.some((c) => c.cargoName.toLowerCase().includes(q))
      );
    });
  }, [evaluated, filter, query]);

  const totalCargoUnits = useMemo(() => {
    return filtered.reduce(
      (sum, ev) => sum + ev.mission.cargoSummary.reduce((s, c) => s + c.count, 0),
      0,
    );
  }, [filtered]);

  const trackedEval = evaluated.find((e) => e.status === 'tracked');
  const parallelCount = evaluated.filter((e) => e.status === 'active_parallel').length;

  return (
    <main className="flex-1 min-w-0 min-h-0 flex flex-col bg-[#0B1120] overflow-hidden">
      {/* Header & Filters */}
      <div className="px-6 py-4 border-b border-slate-800 bg-[#0F172A] flex flex-wrap items-center justify-between gap-4">
        <div>
          <h1 className="text-base font-semibold text-slate-50">
            {level.name} &mdash; Missions &amp; Parallel Operations
          </h1>
          <p className="text-xs text-slate-400 mt-0.5 font-mono-num">
            {filtered.length} shown &middot; {counts.active} active ({parallelCount} parallel) &middot;{' '}
            {counts.completed} completed &middot; {totalCargoUnits} cargo units
          </p>
        </div>

        <div className="flex flex-wrap items-center gap-3">
          <div
            role="group"
            aria-label="Mission type filter"
            className="flex items-center bg-[#0B1120] border border-slate-800 rounded-md p-0.5"
          >
            {(
              [
                ['all', `All (${counts.all})`],
                ['active', `Active (${counts.active})`],
                ['contract', `Contracts (${counts.contracts})`],
                ['task', `Tasks (${counts.tasks})`],
                ['infra', `Bridges/Infra (${counts.infra})`],
              ] as Array<[MissionFilter, string]>
            ).map(([id, label]) => (
              <button
                key={id}
                type="button"
                onClick={() => setFilter(id)}
                aria-pressed={filter === id}
                className={`px-2.5 py-1 text-xs font-medium rounded transition-colors whitespace-nowrap cursor-pointer ${
                  filter === id
                    ? 'bg-slate-800 text-slate-50'
                    : 'text-slate-400 hover:text-slate-200'
                }`}
              >
                {label}
              </button>
            ))}
          </div>

          <div className="relative w-56">
            <label htmlFor="mission-search-input" className="sr-only">
              Search missions or cargo
            </label>
            <Search
              className="h-3.5 w-3.5 text-slate-400 absolute left-2.5 top-1/2 -translate-y-1/2 pointer-events-none"
              aria-hidden="true"
            />
            <input
              id="mission-search-input"
              type="search"
              value={query}
              onChange={(e) => setQuery(e.target.value)}
              placeholder="Search mission or cargo..."
              className="w-full bg-[#0B1120] border border-slate-800 rounded-md pl-8 pr-2.5 py-1.5 text-xs text-slate-100 placeholder:text-slate-500 focus:outline-none focus:border-sky-500"
            />
          </div>
        </div>
      </div>

      {/* Parallel Co-Load Summary Bar (SnowRunner allows completing multiple accepted missions in parallel) */}
      {(trackedEval || parallelCount > 0) && (
        <div
          data-testid="parallel-operations-bar"
          className="px-6 py-3 border-b border-slate-800 bg-[#0D1526] flex flex-wrap items-center justify-between gap-4 text-xs"
        >
          <div className="flex flex-wrap items-center gap-4">
            <div className="flex items-center gap-1.5">
              <Crosshair className="h-3.5 w-3.5 text-sky-400 shrink-0" aria-hidden="true" />
              <span className="text-slate-400">HUD Focus:</span>
              <span className="font-semibold text-slate-100">
                {trackedEval ? trackedEval.mission.name : 'None'}
              </span>
            </div>
            <div className="flex items-center gap-1.5">
              <Layers className="h-3.5 w-3.5 text-emerald-400 shrink-0" aria-hidden="true" />
              <span className="text-slate-400">Parallel Active:</span>
              <span className="font-mono-num text-emerald-300 font-semibold">{parallelCount}</span>
            </div>
          </div>

          {parallelCargo.length > 0 && (
            <div className="flex flex-wrap items-center gap-3 font-mono-num text-[11px] text-slate-300">
              <span className="text-slate-400 uppercase tracking-wider">Combined Load:</span>
              {parallelCargo.slice(0, 5).map((c) => (
                <span key={c.cargoId} className="text-slate-200">
                  <span className="text-emerald-400">{c.totalUnits}&times;</span> {c.cargoName}{' '}
                  <span className="text-slate-500">({c.totalSlots}s)</span>
                </span>
              ))}
            </div>
          )}
        </div>
      )}

      {/* High-density Table */}
      <div className="flex-1 overflow-auto">
        {filtered.length === 0 ? (
          <div className="p-10 text-center text-sm text-slate-500">
            No missions match the current filter for {level.name}.
          </div>
        ) : (
          <table className="w-full text-left border-collapse">
            <thead className="sticky top-0 bg-[#0F172A] border-b border-slate-800 text-[11px] uppercase tracking-wider text-slate-400 z-10">
              <tr>
                <th className="py-2.5 pl-6 pr-3 font-semibold">Mission</th>
                <th className="py-2.5 px-3 font-semibold">Lifecycle</th>
                <th className="py-2.5 px-3 font-semibold">Cargo Required</th>
                <th className="py-2.5 px-3 font-semibold">Acceptance / Giver</th>
                <th className="py-2.5 px-3 font-semibold text-right">Reward</th>
                <th className="py-2.5 pl-3 pr-6 font-semibold text-right">Actions</th>
              </tr>
            </thead>
            <tbody className="divide-y divide-slate-800/70 text-xs">
              {filtered.map((ev) => {
                const { mission: m, status, missingBlockers } = ev;
                const statusMeta = STATUS_META[status];
                const isTracked = status === 'tracked';
                const isParallel = status === 'active_parallel';
                const isCompleted = status === 'completed';

                return (
                  <tr
                    key={`${m.source}-${m.id}`}
                    data-testid={`mission-row-${m.id}`}
                    className={`hover:bg-slate-900/60 transition-colors ${
                      isTracked
                        ? 'bg-sky-950/20'
                        : isParallel
                          ? 'bg-emerald-950/15'
                          : isCompleted
                            ? 'opacity-65'
                            : ''
                    }`}
                  >
                    <td className="py-3 pl-6 pr-3 align-top">
                      <div className="font-medium text-slate-100 flex items-center gap-1.5">
                        <span className={isCompleted ? 'line-through text-slate-400' : ''}>
                          {m.name}
                        </span>
                        {m.infra && (
                          <Wrench
                            className="h-3 w-3 text-amber-400 shrink-0"
                            aria-label="Infrastructure / bridge unlock"
                          />
                        )}
                      </div>
                      <div className="font-mono-num text-[11px] text-slate-500 mt-0.5">{m.id}</div>
                      {missingBlockers.length > 0 && (
                        <div className="flex items-center gap-1 text-[11px] text-rose-400/90 mt-1">
                          <Lock className="h-3 w-3 shrink-0" aria-hidden="true" />
                          <span>
                            Requires: {missingBlockers.map((b) => b.name).join(', ')}
                          </span>
                        </div>
                      )}
                    </td>

                    <td className="py-3 px-3 align-top whitespace-nowrap">
                      <div className={`text-xs ${statusMeta.className}`}>{statusMeta.label}</div>
                      <div className="text-[11px] text-slate-400 mt-0.5">
                        {m.source === 'contract' ? 'Contract' : 'World Task'}
                        {m.infra ? ' · Infra' : ''}
                      </div>
                    </td>

                    <td className="py-3 px-3 align-top">
                      {m.cargoSummary.length === 0 ? (
                        <span className="text-slate-500">Recovery / Scout</span>
                      ) : (
                        <ul className="space-y-0.5">
                          {m.cargoSummary.map((c, idx) => (
                            <li key={`${c.cargoId}-${idx}`} className="text-slate-200">
                              <span className="font-mono-num text-emerald-400 mr-1.5">
                                {c.count}&times;
                              </span>
                              <span>{c.cargoName}</span>
                              {c.slots > 0 && (
                                <span className="font-mono-num text-[11px] text-slate-500 ml-1.5">
                                  ({c.slots * c.count}s)
                                </span>
                              )}
                            </li>
                          ))}
                        </ul>
                      )}
                    </td>

                    <td className="py-3 px-3 align-top text-slate-300">
                      <div>
                        {m.source === 'contract' ? (
                          <span className="text-sky-300/90">Map menu anytime</span>
                        ) : (
                          <span>{m.giverName || 'Visit giver on map'}</span>
                        )}
                      </div>
                      {m.source === 'contract' && m.giverName && (
                        <div className="text-[11px] text-slate-500 mt-0.5">{m.giverName}</div>
                      )}
                    </td>

                    <td className="py-3 px-3 align-top text-right font-mono-num whitespace-nowrap">
                      <div className="text-slate-100">{formatCurrency(m.money)}</div>
                      {m.exp > 0 && <div className="text-[11px] text-slate-400">{m.exp} XP</div>}
                    </td>

                    <td className="py-3 pl-3 pr-6 align-top text-right whitespace-nowrap">
                      <div className="inline-flex items-center gap-1.5">
                        <button
                          type="button"
                          onClick={() => onTrackMission(m.id)}
                          aria-pressed={isTracked}
                          title="Set as HUD focused mission"
                          className={`inline-flex items-center gap-1 px-2 py-1 text-xs font-medium rounded border transition-colors cursor-pointer ${
                            isTracked
                              ? 'bg-sky-500 text-slate-950 border-sky-400'
                              : 'border-slate-700 bg-slate-800/80 text-slate-200 hover:bg-slate-700'
                          }`}
                        >
                          <Crosshair className="h-3 w-3" aria-hidden="true" />
                          <span>{isTracked ? 'Tracked' : 'Track'}</span>
                        </button>

                        <button
                          type="button"
                          disabled={isTracked}
                          onClick={() => onToggleParallel(m.id)}
                          aria-pressed={isParallel}
                          title={
                            isTracked
                              ? 'Focused on HUD (already active)'
                              : 'Accept or run in parallel alongside tracked mission'
                          }
                          className={`inline-flex items-center gap-1 px-2 py-1 text-xs font-medium rounded border transition-colors ${
                            isTracked
                              ? 'border-sky-500/30 bg-sky-500/10 text-sky-300/60 cursor-not-allowed'
                              : isParallel
                                ? 'bg-emerald-500/20 text-emerald-300 border-emerald-500/50 cursor-pointer'
                                : 'border-slate-700 bg-slate-800/60 text-slate-300 hover:bg-slate-700 cursor-pointer'
                          }`}
                        >
                          <Layers className="h-3 w-3" aria-hidden="true" />
                          <span>{isTracked ? 'HUD' : isParallel ? 'Active' : 'Parallel'}</span>
                        </button>

                        <button
                          type="button"
                          onClick={() => onToggleCompleted(m.id)}
                          aria-pressed={isCompleted}
                          title="Mark completed (opens associated bridges & unlocks contracts)"
                          className={`inline-flex items-center gap-1 px-2 py-1 text-xs font-medium rounded border transition-colors cursor-pointer ${
                            isCompleted
                              ? 'bg-emerald-600/25 text-emerald-300 border-emerald-500/50'
                              : 'border-slate-700 bg-slate-800/60 text-slate-300 hover:bg-slate-700'
                          }`}
                        >
                          <CheckCircle2 className="h-3 w-3" aria-hidden="true" />
                          <span>{isCompleted ? 'Done' : 'Complete'}</span>
                        </button>

                        <button
                          type="button"
                          onClick={() => onLocateMission(m, true)}
                          title="Locate & route to mission on map"
                          className="inline-flex items-center gap-1 px-2 py-1 text-xs font-medium rounded border border-slate-700 bg-slate-800/80 text-slate-200 hover:bg-slate-700 hover:text-white transition-colors cursor-pointer"
                        >
                          <Navigation className="h-3 w-3 text-sky-400" aria-hidden="true" />
                          <span className="sr-only">Locate and Route</span>
                          <MapPin className="h-3 w-3 hidden" aria-hidden="true" />
                        </button>
                      </div>
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        )}
      </div>
    </main>
  );
}
