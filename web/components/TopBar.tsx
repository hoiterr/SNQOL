import { Compass, ClipboardList, Cpu, RotateCcw, FileSearch } from 'lucide-react';

export type ActiveTab = 'map' | 'missions' | 'probe';

interface TopBarProps {
  activeTab: ActiveTab;
  onSelectTab: (tab: ActiveTab) => void;
  hasActiveRoute: boolean;
  onClearRoute: () => void;
  onLoadSampleProbe: () => void;
  mapCount: number;
}

export function TopBar({
  activeTab,
  onSelectTab,
  hasActiveRoute,
  onClearRoute,
  onLoadSampleProbe,
  mapCount,
}: TopBarProps) {
  const navItems: Array<{ id: ActiveTab; label: string; icon: typeof Compass }> = [
    { id: 'map', label: 'Map & Routes', icon: Compass },
    { id: 'missions', label: 'Missions', icon: ClipboardList },
    { id: 'probe', label: 'Probe Inspector', icon: Cpu },
  ];

  return (
    <header className="h-14 shrink-0 border-b border-slate-800 bg-[#0F172A] px-4 flex items-center justify-between gap-4">
      {/* Zone 1: Brand Identity */}
      <div className="flex items-center gap-3 min-w-0 shrink-0">
        <div className="h-8 w-8 rounded-md bg-sky-500/15 border border-sky-500/30 flex items-center justify-center shrink-0">
          <Compass className="h-4 w-4 text-sky-400" aria-hidden="true" />
        </div>
        <div className="flex items-baseline gap-2.5 whitespace-nowrap">
          <span className="text-sm font-semibold tracking-tight text-slate-50">
            VXNQR SnowRunner QoL
          </span>
          <span className="hidden sm:inline text-xs font-mono-num text-slate-400">
            {mapCount > 0 ? `${mapCount} maps` : 'Tactical Inspector'}
          </span>
        </div>
      </div>

      {/* Zone 2: Primary Navigation */}
      <nav
        aria-label="Primary workspace views"
        role="tablist"
        className="flex items-center gap-1 bg-[#0B1120] p-1 rounded-md border border-slate-800"
      >
        {navItems.map((item) => {
          const Icon = item.icon;
          const active = activeTab === item.id;
          return (
            <button
              key={item.id}
              type="button"
              role="tab"
              aria-selected={active}
              onClick={() => onSelectTab(item.id)}
              className={`flex items-center gap-1.5 px-3 py-1.5 text-xs font-medium rounded transition-colors whitespace-nowrap shrink-0 cursor-pointer ${
                active
                  ? 'bg-slate-800 text-slate-50'
                  : 'text-slate-400 hover:text-slate-200 hover:bg-slate-800/50'
              }`}
            >
              <Icon className="h-3.5 w-3.5" aria-hidden="true" />
              <span>{item.label}</span>
            </button>
          );
        })}
      </nav>

      {/* Zone 3: Single Primary Action */}
      <div className="flex items-center justify-end shrink-0">
        {activeTab === 'map' && (
          <button
            type="button"
            onClick={onClearRoute}
            disabled={!hasActiveRoute}
            className="flex items-center gap-1.5 px-3 py-1.5 text-xs font-medium rounded-md border border-slate-700 bg-slate-800/80 text-slate-100 hover:bg-slate-700 disabled:opacity-40 disabled:cursor-not-allowed transition-colors whitespace-nowrap shrink-0 cursor-pointer"
          >
            <RotateCcw className="h-3.5 w-3.5" aria-hidden="true" />
            <span>Clear Route</span>
          </button>
        )}
        {activeTab === 'missions' && (
          <button
            type="button"
            onClick={() => onSelectTab('map')}
            className="flex items-center gap-1.5 px-3 py-1.5 text-xs font-medium rounded-md bg-sky-500 text-slate-950 hover:bg-sky-400 transition-colors whitespace-nowrap shrink-0 cursor-pointer"
          >
            <Compass className="h-3.5 w-3.5" aria-hidden="true" />
            <span>Open Tactical Map</span>
          </button>
        )}
        {activeTab === 'probe' && (
          <button
            type="button"
            onClick={onLoadSampleProbe}
            className="flex items-center gap-1.5 px-3 py-1.5 text-xs font-medium rounded-md bg-sky-500 text-slate-950 hover:bg-sky-400 transition-colors whitespace-nowrap shrink-0 cursor-pointer"
          >
            <FileSearch className="h-3.5 w-3.5" aria-hidden="true" />
            <span>Load Sample Probe</span>
          </button>
        )}
      </div>
    </header>
  );
}
