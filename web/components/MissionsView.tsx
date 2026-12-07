import { useMemo, useState } from 'react';
import { Search, MapPin, Wrench } from 'lucide-react';
import type { LevelDetailResponse, MissionEntry } from '../../server/types';
import { formatCurrency } from '../lib/api';

interface MissionsViewProps {
  level: LevelDetailResponse;
  onLocateMission: (mission: MissionEntry) => void;
}

type MissionFilter = 'all' | 'contract' | 'task' | 'infra';

export function MissionsView({ level, onLocateMission }: MissionsViewProps) {
  const [query, setQuery] = useState('');
  const [filter, setFilter] = useState<MissionFilter>('all');

  const counts = useMemo(() => {
    let contracts = 0;
    let tasks = 0;
    let infra = 0;
    for (const m of level.missions) {
      if (m.source === 'contract') contracts++;
      else tasks++;
      if (m.infra) infra++;
    }
    return { all: level.missions.length, contracts, tasks, infra };
  }, [level.missions]);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return level.missions.filter((m) => {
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
  }, [level.missions, filter, query]);

  const totalCargoUnits = useMemo(() => {
    return filtered.reduce(
      (sum, m) => sum + m.cargoSummary.reduce((s, c) => s + c.count, 0),
      0,
    );
  }, [filtered]);

  return (
    <main className="flex-1 min-w-0 min-h-0 flex flex-col bg-[#0B1120] overflow-hidden">
      {/* Header & Filters */}
      <div className="px-6 py-4 border-b border-slate-800 bg-[#0F172A] flex flex-wrap items-center justify-between gap-4">
        <div>
          <h1 className="text-base font-semibold text-slate-50">
            {level.name} &mdash; Missions &amp; Cargo Demand
          </h1>
          <p className="text-xs text-slate-400 mt-0.5 font-mono-num">
            {filtered.length} shown &middot; {totalCargoUnits} cargo units required &middot;{' '}
            {level.regionLabel}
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
                ['contract', `Contracts (${counts.contracts})`],
                ['task', `Tasks (${counts.tasks})`],
                ['infra', `Infrastructure (${counts.infra})`],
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

          <div className="relative w-60">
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
                <th className="py-2.5 px-3 font-semibold">Type</th>
                <th className="py-2.5 px-3 font-semibold">Cargo Required</th>
                <th className="py-2.5 px-3 font-semibold">Giver / Zone</th>
                <th className="py-2.5 px-3 font-semibold text-right">Reward</th>
                <th className="py-2.5 pl-3 pr-6 font-semibold text-right">Map</th>
              </tr>
            </thead>
            <tbody className="divide-y divide-slate-800/70 text-xs">
              {filtered.map((m) => (
                <tr
                  key={`${m.source}-${m.id}`}
                  className="hover:bg-slate-900/60 transition-colors"
                >
                  <td className="py-3 pl-6 pr-3 align-top">
                    <div className="font-medium text-slate-100 flex items-center gap-1.5">
                      <span>{m.name}</span>
                      {m.infra && (
                        <Wrench
                          className="h-3 w-3 text-amber-400 shrink-0"
                          aria-label="Infrastructure unlock"
                        />
                      )}
                    </div>
                    <div className="font-mono-num text-[11px] text-slate-500 mt-0.5">{m.id}</div>
                  </td>
                  <td className="py-3 px-3 align-top whitespace-nowrap">
                    <span
                      className={`text-xs font-medium ${
                        m.source === 'contract' ? 'text-sky-400' : 'text-amber-400'
                      }`}
                    >
                      {m.source === 'contract' ? 'Contract' : 'Task'}
                    </span>
                    {m.infra && (
                      <div className="text-[11px] text-slate-400">Infrastructure</div>
                    )}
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
                                ({c.slots * c.count} slots)
                              </span>
                            )}
                          </li>
                        ))}
                      </ul>
                    )}
                  </td>
                  <td className="py-3 px-3 align-top text-slate-300">
                    {m.giverName || '—'}
                  </td>
                  <td className="py-3 px-3 align-top text-right font-mono-num whitespace-nowrap">
                    <div className="text-slate-100">{formatCurrency(m.money)}</div>
                    {m.exp > 0 && <div className="text-[11px] text-slate-400">{m.exp} XP</div>}
                  </td>
                  <td className="py-3 pl-3 pr-6 align-top text-right whitespace-nowrap">
                    <button
                      type="button"
                      onClick={() => onLocateMission(m)}
                      className="inline-flex items-center gap-1 px-2.5 py-1 text-xs font-medium rounded border border-slate-700 bg-slate-800/80 text-slate-200 hover:bg-slate-700 hover:text-white transition-colors cursor-pointer"
                    >
                      <MapPin className="h-3 w-3 text-sky-400" aria-hidden="true" />
                      <span>Locate</span>
                    </button>
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </div>
    </main>
  );
}
