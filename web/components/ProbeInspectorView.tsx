import { useRef } from 'react';
import {
  Upload,
  Play,
  Trash2,
  AlertTriangle,
  CheckCircle2,
  XCircle,
  MapPin,
  Navigation,
} from 'lucide-react';
import type { ParsedProbeReport } from '../../server/probeParser';

interface ProbeInspectorViewProps {
  rawText: string;
  report: ParsedProbeReport | null;
  loading: boolean;
  onChangeRawText: (text: string) => void;
  onAnalyze: () => void;
  onLoadSample: () => void;
  onClear: () => void;
  onOpenLevelFromProbe: (levelId: string) => void;
  onApplyProbeToMap: (report: ParsedProbeReport) => void;
}

const PROVENANCE_LABEL: Record<string, { text: string; cls: string }> = {
  LIVE_NET: { text: 'Live Net Memory', cls: 'text-emerald-400' },
  LIVE_COLLISION: { text: 'Live World Scan', cls: 'text-sky-400' },
  SAVE_SSL: { text: 'Live Save SSL', cls: 'text-cyan-300' },
  INFERRED: { text: 'Inferred / Heuristic', cls: 'text-amber-300' },
};

export function ProbeInspectorView({
  rawText,
  report,
  loading,
  onChangeRawText,
  onAnalyze,
  onLoadSample,
  onClear,
  onOpenLevelFromProbe,
  onApplyProbeToMap,
}: ProbeInspectorViewProps) {
  const fileInputRef = useRef<HTMLInputElement | null>(null);

  const handleFileChange = (e: React.ChangeEvent<HTMLInputElement>) => {
    const file = e.target.files?.[0];
    if (!file) return;
    const reader = new FileReader();
    reader.onload = () => {
      const content = typeof reader.result === 'string' ? reader.result : '';
      onChangeRawText(content);
    };
    reader.readAsText(file);
    e.target.value = '';
  };

  return (
    <main className="flex-1 min-w-0 min-h-0 flex flex-col lg:flex-row bg-[#0B1120] overflow-hidden">
      {/* Left Input Column */}
      <section className="w-full lg:w-[420px] shrink-0 border-b lg:border-b-0 lg:border-r border-slate-800 bg-[#0F172A] flex flex-col min-h-0 p-4 gap-3">
        <div className="flex items-center justify-between gap-2">
          <div>
            <h1 className="text-sm font-semibold text-slate-50">VXNQRQoL-probe.txt Input</h1>
            <p className="text-xs text-slate-400">
              Paste or open an in-game memory probe dump (F9) to audit live SSL roots, bridge
              phases, and onboard cargo provenance.
            </p>
          </div>
        </div>

        <div className="flex flex-wrap items-center gap-2">
          <input
            ref={fileInputRef}
            type="file"
            accept=".txt,.log"
            onChange={handleFileChange}
            className="hidden"
          />
          <button
            type="button"
            onClick={() => fileInputRef.current?.click()}
            className="inline-flex items-center gap-1.5 px-2.5 py-1.5 text-xs font-medium rounded-md border border-slate-700 bg-slate-800 text-slate-100 hover:bg-slate-700 cursor-pointer"
          >
            <Upload className="h-3.5 w-3.5" aria-hidden="true" />
            <span>Open File</span>
          </button>
          <button
            type="button"
            onClick={onAnalyze}
            disabled={!rawText.trim() || loading}
            className="inline-flex items-center gap-1.5 px-3 py-1.5 text-xs font-medium rounded-md bg-sky-500 text-slate-950 hover:bg-sky-400 disabled:opacity-40 cursor-pointer"
          >
            <Play className="h-3.5 w-3.5" aria-hidden="true" />
            <span>{loading ? 'Analyzing...' : 'Analyze Dump'}</span>
          </button>
          <button
            type="button"
            onClick={onClear}
            disabled={!rawText && !report}
            className="inline-flex items-center gap-1 px-2.5 py-1.5 text-xs font-medium rounded-md border border-slate-800 text-slate-400 hover:text-slate-200 hover:bg-slate-800 disabled:opacity-40 cursor-pointer"
          >
            <Trash2 className="h-3.5 w-3.5" aria-hidden="true" />
            <span>Clear</span>
          </button>
        </div>

        <label htmlFor="probe-dump-textarea" className="sr-only">
          VXNQRQoL probe dump text
        </label>
        <textarea
          id="probe-dump-textarea"
          value={rawText}
          onChange={(e) => onChangeRawText(e.target.value)}
          spellCheck={false}
          placeholder="Paste VXNQRQoL-probe.txt contents here, or click Load Sample Probe in the top bar..."
          className="flex-1 min-h-[220px] w-full resize-none bg-[#0B1120] border border-slate-800 rounded-md p-3 font-mono-num text-xs text-slate-200 placeholder:text-slate-600 focus:outline-none focus:border-sky-500 leading-relaxed"
        />
      </section>

      {/* Right Diagnostic Output */}
      <section className="flex-1 min-w-0 overflow-y-auto p-6 space-y-6">
        {!report ? (
          <div className="max-w-lg mx-auto my-12 bg-[#0F172A] border border-slate-800 rounded-lg p-6 text-center space-y-3">
            <h2 className="text-base font-semibold text-slate-100">No Probe Loaded</h2>
            <p className="text-xs text-slate-400 leading-relaxed">
              Load a <span className="font-mono-num text-slate-200">VXNQRQoL-probe.txt</span> file
              captured from the C++20 overlay to verify{' '}
              <span className="font-mono-num text-slate-200">SaveSystem</span>,{' '}
              <span className="font-mono-num text-slate-200">TrackedCtrl</span>,{' '}
              <span className="font-mono-num text-slate-200">ModelsPhaseBuildingManager</span>, and{' '}
              <span className="font-mono-num text-slate-200">MrNetEntityManager[8]</span>.
            </p>
            <button
              type="button"
              onClick={onLoadSample}
              className="inline-flex items-center gap-1.5 px-3.5 py-2 text-xs font-medium rounded-md bg-sky-500 text-slate-950 hover:bg-sky-400 cursor-pointer"
            >
              <span>Load Sample Probe</span>
            </button>
          </div>
        ) : (
          <>
            {/* Actionable Sync Bar */}
            <div className="bg-[#0F172A] border border-slate-800 rounded-md px-4 py-3 flex flex-wrap items-center justify-between gap-3">
              <div className="text-xs space-y-0.5">
                <div className="flex items-center gap-2">
                  <span className="font-semibold text-slate-100">Telemetry Provenance:</span>
                  <span
                    className={`font-mono-num font-semibold ${
                      report.dataSource === 'LIVE_MEMORY'
                        ? 'text-emerald-400'
                        : report.dataSource === 'DISK_FALLBACK'
                          ? 'text-amber-400'
                          : 'text-slate-400'
                    }`}
                  >
                    {report.dataSource}
                  </span>
                  {report.finishedCount !== null && (
                    <span className="font-mono-num text-slate-400">
                      &middot; {report.finishedCount} finished quests
                    </span>
                  )}
                </div>
                <div className="text-[11px] text-slate-400">
                  Direct SSL reads are authoritative; inferred rows indicate heuristics used when
                  single-player hides packed crates.
                </div>
              </div>

              {(report.levelId || report.truckPos || report.trackedQuest) && (
                <button
                  type="button"
                  data-testid="apply-probe-to-map-btn"
                  onClick={() => onApplyProbeToMap(report)}
                  className="inline-flex items-center gap-1.5 px-3 py-1.5 text-xs font-medium rounded-md bg-sky-500 text-slate-950 hover:bg-sky-400 cursor-pointer whitespace-nowrap"
                >
                  <Navigation className="h-3.5 w-3.5" aria-hidden="true" />
                  <span>Apply Probe State to Map</span>
                </button>
              )}
            </div>

            {/* Summary Strip */}
            <div className="grid grid-cols-2 md:grid-cols-4 gap-3">
              <div className="bg-[#0F172A] border border-slate-800 rounded-md p-3">
                <div className="text-[11px] text-slate-400">Active Level</div>
                <div className="mt-1 flex items-center justify-between gap-2">
                  <span
                    data-testid="probe-level-id"
                    className="text-sm font-semibold font-mono-num text-slate-50 truncate"
                  >
                    {report.levelId || 'Unknown'}
                  </span>
                  {report.levelId && (
                    <button
                      type="button"
                      onClick={() => onOpenLevelFromProbe(report.levelId!)}
                      className="text-sky-400 hover:text-sky-300 shrink-0 cursor-pointer"
                      aria-label={`Open ${report.levelId} on map`}
                    >
                      <MapPin className="h-3.5 w-3.5" aria-hidden="true" />
                    </button>
                  )}
                </div>
              </div>

              <div className="bg-[#0F172A] border border-slate-800 rounded-md p-3">
                <div className="text-[11px] text-slate-400">SSL Roots Resolved</div>
                <div className="mt-1 text-sm font-semibold font-mono-num text-slate-50">
                  {report.roots.filter((r) => r.status === 'ok').length} / {report.roots.length}
                </div>
              </div>

              <div className="bg-[#0F172A] border border-slate-800 rounded-md p-3">
                <div className="text-[11px] text-slate-400">Detected Cargos</div>
                <div className="mt-1 text-sm font-semibold font-mono-num text-emerald-400">
                  {report.cargos.length} ({report.cargos.filter((c) => c.packed).length} packed)
                </div>
              </div>

              <div className="bg-[#0F172A] border border-slate-800 rounded-md p-3">
                <div className="text-[11px] text-slate-400">Truck Position</div>
                <div className="mt-1 text-xs font-mono-num text-slate-200 truncate">
                  {report.truckPos
                    ? `${report.truckPos.x.toFixed(1)}, ${report.truckPos.z.toFixed(1)}`
                    : '—'}
                </div>
              </div>
            </div>

            {report.warnings.length > 0 && (
              <div className="bg-rose-950/30 border border-rose-900/60 rounded-md p-3.5 space-y-1.5">
                <div className="flex items-center gap-1.5 text-xs font-semibold text-rose-300">
                  <AlertTriangle className="h-4 w-4 shrink-0" aria-hidden="true" />
                  <span>Diagnostics &amp; Warnings ({report.warnings.length})</span>
                </div>
                <ul className="space-y-1 text-xs font-mono-num text-rose-200/90">
                  {report.warnings.map((w, i) => (
                    <li key={i}>{w}</li>
                  ))}
                </ul>
              </div>
            )}

            {/* SSL Roots Table */}
            <div className="bg-[#0F172A] border border-slate-800 rounded-md overflow-hidden">
              <div className="px-4 py-2.5 border-b border-slate-800 flex items-center justify-between">
                <h2 className="text-xs font-semibold uppercase tracking-wider text-slate-400">
                  Engine &amp; SSL Root Pointers
                </h2>
                {report.trackedQuest && (
                  <span className="text-[11px] font-mono-num text-sky-400">
                    Tracked: {report.trackedQuest}
                  </span>
                )}
              </div>
              <table className="w-full text-left border-collapse text-xs">
                <thead className="border-b border-slate-800/80 text-[11px] text-slate-400">
                  <tr>
                    <th className="py-2 pl-4 pr-3 font-medium">Root</th>
                    <th className="py-2 px-3 font-medium">Address</th>
                    <th className="py-2 px-3 font-medium">Status</th>
                    <th className="py-2 pl-3 pr-4 font-medium">Detail</th>
                  </tr>
                </thead>
                <tbody className="divide-y divide-slate-800/60">
                  {report.roots.map((r) => (
                    <tr key={r.name}>
                      <td className="py-2 pl-4 pr-3 font-mono-num font-medium text-slate-100">
                        {r.name}
                      </td>
                      <td className="py-2 px-3 font-mono-num text-slate-300">{r.address}</td>
                      <td className="py-2 px-3">
                        <span
                          className={`inline-flex items-center gap-1 font-medium ${
                            r.status === 'ok'
                              ? 'text-emerald-400'
                              : r.status === 'null'
                                ? 'text-rose-400'
                                : 'text-amber-400'
                          }`}
                        >
                          {r.status === 'ok' ? (
                            <CheckCircle2 className="h-3.5 w-3.5" aria-hidden="true" />
                          ) : (
                            <XCircle className="h-3.5 w-3.5" aria-hidden="true" />
                          )}
                          <span>{r.status.toUpperCase()}</span>
                        </span>
                      </td>
                      <td className="py-2 pl-3 pr-4 font-mono-num text-slate-400">{r.detail}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>

            {/* Onboard & Nearby Cargos */}
            <div className="bg-[#0F172A] border border-slate-800 rounded-md overflow-hidden">
              <div className="px-4 py-2.5 border-b border-slate-800 flex items-center justify-between">
                <h2 className="text-xs font-semibold uppercase tracking-wider text-slate-400">
                  Detected Onboard &amp; Nearby Cargos ({report.cargos.length})
                </h2>
                {report.combineTruckCargoes.length > 0 && (
                  <span className="text-[11px] font-mono-num text-slate-400">
                    TRUCK_CARGOES: {report.combineTruckCargoes.join(', ')}
                  </span>
                )}
              </div>
              {report.cargos.length === 0 ? (
                <div className="p-4 text-xs text-slate-500">
                  No cargo entries detected in this probe dump.
                </div>
              ) : (
                <table className="w-full text-left border-collapse text-xs">
                  <thead className="border-b border-slate-800/80 text-[11px] text-slate-400">
                    <tr>
                      <th className="py-2 pl-4 pr-3 font-medium">Cargo ID</th>
                      <th className="py-2 px-3 font-medium">State</th>
                      <th className="py-2 px-3 font-medium text-right">Distance</th>
                      <th className="py-2 px-3 font-medium">Provenance</th>
                      <th className="py-2 pl-3 pr-4 font-medium">Source</th>
                    </tr>
                  </thead>
                  <tbody className="divide-y divide-slate-800/60 font-mono-num">
                    {report.cargos.map((c, idx) => {
                      const prov = PROVENANCE_LABEL[c.provenance] || PROVENANCE_LABEL.INFERRED;
                      return (
                        <tr key={`${c.cargoId}-${idx}`}>
                          <td className="py-2 pl-4 pr-3 text-slate-100">{c.cargoId}</td>
                          <td className="py-2 px-3">
                            <span className={c.packed ? 'text-emerald-400' : 'text-amber-400'}>
                              {c.packed ? 'Packed' : 'Loose'}
                            </span>
                          </td>
                          <td className="py-2 px-3 text-right text-slate-200">
                            {c.distanceM !== null ? `${c.distanceM.toFixed(1)} m` : '—'}
                          </td>
                          <td className={`py-2 px-3 ${prov.cls}`}>{prov.text}</td>
                          <td className="py-2 pl-3 pr-4 text-slate-400">{c.source}</td>
                        </tr>
                      );
                    })}
                  </tbody>
                </table>
              )}
            </div>

            {/* Phased Buildings / Bridges (GameSession[17]) */}
            {report.phasedBuildings && report.phasedBuildings.length > 0 && (
              <div className="bg-[#0F172A] border border-slate-800 rounded-md overflow-hidden">
                <div className="px-4 py-2.5 border-b border-slate-800">
                  <h2 className="text-xs font-semibold uppercase tracking-wider text-slate-400">
                    Phased Buildings &amp; Bridges ({report.phasedBuildings.length})
                  </h2>
                </div>
                <table className="w-full text-left border-collapse text-xs font-mono-num">
                  <thead className="border-b border-slate-800/80 text-[11px] text-slate-400">
                    <tr>
                      <th className="py-2 pl-4 pr-3 font-medium">Model Tag</th>
                      <th className="py-2 px-3 font-medium">Bridge / Phase Status</th>
                      <th className="py-2 pl-3 pr-4 font-medium">Live Phase State</th>
                    </tr>
                  </thead>
                  <tbody className="divide-y divide-slate-800/60">
                    {report.phasedBuildings.map((pb) => (
                      <tr key={pb.tag}>
                        <td className="py-2 pl-4 pr-3 text-slate-100">{pb.tag}</td>
                        <td className="py-2 px-3">
                          <span className={pb.built ? 'text-emerald-400' : 'text-amber-400'}>
                            {pb.built ? 'Built' : 'Unbuilt'}
                          </span>
                        </td>
                        <td
                          className={`py-2 pl-3 pr-4 ${pb.built ? 'text-emerald-300' : 'text-slate-400'}`}
                        >
                          {pb.state}
                        </td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            )}

            {/* MrNetEntityManager Slots */}
            {report.netManagerSlots.length > 0 && (
              <div className="bg-[#0F172A] border border-slate-800 rounded-md overflow-hidden">
                <div className="px-4 py-2.5 border-b border-slate-800">
                  <h2 className="text-xs font-semibold uppercase tracking-wider text-slate-400">
                    MrNetEntityManager Container Slots
                  </h2>
                </div>
                <table className="w-full text-left border-collapse text-xs font-mono-num">
                  <thead className="border-b border-slate-800/80 text-[11px] text-slate-400">
                    <tr>
                      <th className="py-2 pl-4 pr-3 font-medium">Slot</th>
                      <th className="py-2 px-3 font-medium">Container Ptr</th>
                      <th className="py-2 px-3 font-medium text-right">Entries</th>
                      <th className="py-2 px-3 font-medium text-right">Cargos</th>
                      <th className="py-2 pl-3 pr-4 font-medium">Notes</th>
                    </tr>
                  </thead>
                  <tbody className="divide-y divide-slate-800/60">
                    {report.netManagerSlots.map((s) => (
                      <tr
                        key={s.slotIndex}
                        className={s.slotIndex === 8 ? 'bg-sky-500/10' : undefined}
                      >
                        <td className="py-2 pl-4 pr-3 text-slate-100">slot[{s.slotIndex}]</td>
                        <td className="py-2 px-3 text-slate-300">{s.containerPtr}</td>
                        <td className="py-2 px-3 text-right text-slate-200">{s.entries}</td>
                        <td className="py-2 px-3 text-right text-emerald-400">{s.cargosFound}</td>
                        <td className="py-2 pl-3 pr-4 text-slate-400">{s.sample || '—'}</td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            )}
          </>
        )}
      </section>
    </main>
  );
}
