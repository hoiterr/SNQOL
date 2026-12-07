import { useMemo, useState } from 'react';
import { Search, MapPin, ChevronDown, ChevronRight } from 'lucide-react';
import type { LevelIndexEntry } from '../../server/types';

interface MapSidebarProps {
  levels: LevelIndexEntry[];
  selectedLevelId: string;
  onSelectLevel: (levelId: string) => void;
}

export function MapSidebar({ levels, selectedLevelId, onSelectLevel }: MapSidebarProps) {
  const [query, setQuery] = useState('');
  const [collapsedRegions, setCollapsedRegions] = useState<Record<string, boolean>>({});

  const grouped = useMemo(() => {
    const q = query.trim().toLowerCase();
    const filtered = q
      ? levels.filter(
          (l) =>
            l.name.toLowerCase().includes(q) ||
            l.id.toLowerCase().includes(q) ||
            l.regionLabel.toLowerCase().includes(q),
        )
      : levels;

    const map = new Map<string, { region: string; regionLabel: string; items: LevelIndexEntry[] }>();
    for (const item of filtered) {
      let group = map.get(item.region);
      if (!group) {
        group = { region: item.region, regionLabel: item.regionLabel, items: [] };
        map.set(item.region, group);
      }
      group.items.push(item);
    }
    return Array.from(map.values());
  }, [levels, query]);

  const toggleRegion = (region: string) => {
    setCollapsedRegions((prev) => ({ ...prev, [region]: !prev[region] }));
  };

  return (
    <aside
      aria-label="SnowRunner maps"
      className="w-64 shrink-0 border-r border-slate-800 bg-[#0F172A] flex flex-col min-h-0"
    >
      <div className="p-3 border-b border-slate-800">
        <label htmlFor="map-search-input" className="sr-only">
          Search maps or regions
        </label>
        <div className="relative">
          <Search
            className="h-3.5 w-3.5 text-slate-400 absolute left-2.5 top-1/2 -translate-y-1/2 pointer-events-none"
            aria-hidden="true"
          />
          <input
            id="map-search-input"
            type="search"
            value={query}
            onChange={(e) => setQuery(e.target.value)}
            placeholder="Filter 66 maps or regions..."
            className="w-full bg-[#0B1120] border border-slate-800 rounded-md pl-8 pr-2.5 py-1.5 text-xs text-slate-100 placeholder:text-slate-500 focus:outline-none focus:border-sky-500"
          />
        </div>
      </div>

      <div className="flex-1 overflow-y-auto px-2 py-2 space-y-1">
        {grouped.length === 0 ? (
          <p className="px-2 py-6 text-center text-xs text-slate-500">
            No maps match &ldquo;{query}&rdquo;.
          </p>
        ) : (
          grouped.map((group) => {
            const isCollapsed = !query && Boolean(collapsedRegions[group.region]);
            return (
              <div key={group.region} className="pb-1">
                <button
                  type="button"
                  onClick={() => toggleRegion(group.region)}
                  aria-expanded={!isCollapsed}
                  className="w-full flex items-center justify-between px-2 py-1.5 text-[11px] font-semibold uppercase tracking-wider text-slate-400 hover:text-slate-200 transition-colors cursor-pointer"
                >
                  <span className="truncate">{group.regionLabel}</span>
                  <span className="flex items-center gap-1 shrink-0 font-mono-num text-slate-500">
                    <span>{group.items.length}</span>
                    {isCollapsed ? (
                      <ChevronRight className="h-3 w-3" aria-hidden="true" />
                    ) : (
                      <ChevronDown className="h-3 w-3" aria-hidden="true" />
                    )}
                  </span>
                </button>
                {!isCollapsed && (
                  <div className="mt-0.5 space-y-0.5">
                    {group.items.map((lvl) => {
                      const active = lvl.id === selectedLevelId;
                      return (
                        <button
                          key={lvl.id}
                          type="button"
                          onClick={() => onSelectLevel(lvl.id)}
                          aria-current={active ? 'location' : undefined}
                          className={`w-full text-left px-2.5 py-1.5 rounded-md flex items-center justify-between gap-2 text-xs transition-colors cursor-pointer ${
                            active
                              ? 'bg-sky-500/15 text-sky-300 font-medium border border-sky-500/30'
                              : 'text-slate-300 hover:bg-slate-800/70 hover:text-slate-50 border border-transparent'
                          }`}
                        >
                          <span className="flex items-center gap-1.5 min-w-0">
                            <MapPin
                              className={`h-3 w-3 shrink-0 ${active ? 'text-sky-400' : 'text-slate-500'}`}
                              aria-hidden="true"
                            />
                            <span className="truncate">{lvl.name}</span>
                          </span>
                          <span className="font-mono-num text-[10px] text-slate-500 shrink-0">
                            {Math.round(lvl.mapX)}m
                          </span>
                        </button>
                      );
                    })}
                  </div>
                )}
              </div>
            );
          })
        )}
      </div>
    </aside>
  );
}
