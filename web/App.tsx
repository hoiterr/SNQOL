import { useCallback, useEffect, useRef, useState } from 'react';
import type {
  LevelDetailResponse,
  LevelIndexEntry,
  MissionEntry,
  RouteResult,
} from '../server/types';
import type { ParsedProbeReport } from '../server/probeParser';
import {
  classifyZone,
  fetchLevelDetail,
  fetchLevelIndex,
  fetchRoadMask,
  fetchSampleProbe,
  parseProbeViaApi,
  requestRoute,
  type RoadMaskPayload,
} from './lib/api';
import { TopBar, type ActiveTab } from './components/TopBar';
import { MapSidebar } from './components/MapSidebar';
import {
  MapCanvas,
  type RouteEndpoint,
  type SelectedFeature,
} from './components/MapCanvas';
import { ZoneInspector } from './components/ZoneInspector';
import { MissionsView } from './components/MissionsView';
import { ProbeInspectorView } from './components/ProbeInspectorView';

const DEFAULT_LEVEL_ID = 'level_us_01_01';

function pickInitialRouteEndpoints(
  level: LevelDetailResponse,
): { start: RouteEndpoint; goal: RouteEndpoint } | null {
  const garages = level.zones.filter((z) => classifyZone(z) === 'garage');
  const supplies = level.zones.filter((z) => classifyZone(z) === 'supply');
  const fuels = level.zones.filter((z) => classifyZone(z) === 'fuel');

  const startZone = garages[0] || fuels[0] || supplies[0] || level.zones[0];
  if (!startZone) return null;

  // Pick a supply or fuel zone at least 350m away so the initial route visibly follows roads
  const candidates = [...supplies, ...fuels, ...level.zones].filter((z) => z.n !== startZone.n);
  let bestGoal = candidates[0];
  let bestScore = -1;
  for (const c of candidates) {
    const d = Math.hypot(c.x - startZone.x, c.z - startZone.z);
    if (d >= 350 && d <= 1250 && d > bestScore) {
      bestScore = d;
      bestGoal = c;
    }
  }
  if (!bestGoal) return null;

  return {
    start: { x: startZone.x, z: startZone.z, label: startZone.displayName },
    goal: { x: bestGoal.x, z: bestGoal.z, label: bestGoal.displayName },
  };
}

export function App() {
  const [activeTab, setActiveTab] = useState<ActiveTab>('map');
  const [levels, setLevels] = useState<LevelIndexEntry[]>([]);
  const [selectedLevelId, setSelectedLevelId] = useState<string>(DEFAULT_LEVEL_ID);
  const [levelDetail, setLevelDetail] = useState<LevelDetailResponse | null>(null);
  const [roadMask, setRoadMask] = useState<RoadMaskPayload | null>(null);
  const [loadError, setLoadError] = useState<string | null>(null);

  const [startPoint, setStartPoint] = useState<RouteEndpoint | null>(null);
  const [goalPoint, setGoalPoint] = useState<RouteEndpoint | null>(null);
  const [pickMode, setPickMode] = useState<'auto' | 'start' | 'goal'>('auto');
  const [respectRoadblocks, setRespectRoadblocks] = useState(true);
  const [finishedByLevel, setFinishedByLevel] = useState<Record<string, string[]>>({});
  const [route, setRoute] = useState<RouteResult | null>(null);
  const [routeLoading, setRouteLoading] = useState(false);
  const [routeError, setRouteError] = useState<string | null>(null);

  const [selectedFeature, setSelectedFeature] = useState<SelectedFeature | null>(null);
  const [highlightedZoneId, setHighlightedZoneId] = useState<string | null>(null);
  const [focusTarget, setFocusTarget] = useState<{ x: number; z: number; nonce: number } | null>(
    null,
  );

  // Probe inspector state
  const [probeRawText, setProbeRawText] = useState('');
  const [probeReport, setProbeReport] = useState<ParsedProbeReport | null>(null);
  const [probeLoading, setProbeLoading] = useState(false);

  const routeReqSeq = useRef(0);

  // Load 66-map index on mount
  useEffect(() => {
    let cancelled = false;
    fetchLevelIndex()
      .then((idx) => {
        if (cancelled) return;
        setLevels(idx.levels);
      })
      .catch((err: Error) => {
        if (!cancelled) setLoadError(err.message);
      });
    return () => {
      cancelled = true;
    };
  }, []);

  // Load selected level detail + road mask
  useEffect(() => {
    let cancelled = false;
    setLoadError(null);
    setSelectedFeature(null);
    setHighlightedZoneId(null);
    setRoute(null);
    setRouteError(null);

    Promise.all([fetchLevelDetail(selectedLevelId), fetchRoadMask(selectedLevelId)])
      .then(([detail, mask]) => {
        if (cancelled) return;
        setLevelDetail(detail);
        setRoadMask(mask);
        const initial = pickInitialRouteEndpoints(detail);
        if (initial) {
          setStartPoint(initial.start);
          setGoalPoint(initial.goal);
        } else {
          setStartPoint(null);
          setGoalPoint(null);
        }
      })
      .catch((err: Error) => {
        if (!cancelled) setLoadError(err.message);
      });

    return () => {
      cancelled = true;
    };
  }, [selectedLevelId]);

  const finishedQuestsList = finishedByLevel[selectedLevelId] || [];
  const finishedQuestsSet = new Set(finishedQuestsList);

  // Compute real .rnav road-following route whenever endpoints or roadblock states change
  useEffect(() => {
    if (!levelDetail || !startPoint || !goalPoint) {
      setRoute(null);
      setRouteError(null);
      return;
    }

    const seq = ++routeReqSeq.current;
    setRouteLoading(true);
    setRouteError(null);

    requestRoute({
      levelId: levelDetail.id,
      startX: startPoint.x,
      startZ: startPoint.z,
      goalX: goalPoint.x,
      goalZ: goalPoint.z,
      finishedQuests: finishedByLevel[levelDetail.id] || [],
      respectRoadblocks,
    })
      .then((res) => {
        if (seq !== routeReqSeq.current) return;
        setRoute(res);
        setRouteError(res.valid ? null : res.error || 'Unable to compute route');
      })
      .catch((err: Error) => {
        if (seq !== routeReqSeq.current) return;
        setRoute(null);
        setRouteError(err.message);
      })
      .finally(() => {
        if (seq === routeReqSeq.current) setRouteLoading(false);
      });
  }, [levelDetail, startPoint, goalPoint, respectRoadblocks, finishedByLevel]);

  const handleMapPickPoint = useCallback(
    (pt: RouteEndpoint) => {
      if (pickMode === 'start') {
        setStartPoint(pt);
        setPickMode('auto');
        return;
      }
      if (pickMode === 'goal') {
        setGoalPoint(pt);
        setPickMode('auto');
        return;
      }
      if (!startPoint) {
        setStartPoint(pt);
      } else {
        setGoalPoint(pt);
      }
    },
    [pickMode, startPoint],
  );

  const handleToggleBlockerFinished = useCallback(
    (questId: string) => {
      setFinishedByLevel((prev) => {
        const current = prev[selectedLevelId] || [];
        const exists = current.includes(questId);
        return {
          ...prev,
          [selectedLevelId]: exists
            ? current.filter((q) => q !== questId)
            : [...current, questId],
        };
      });
    },
    [selectedLevelId],
  );

  const handleClearRoute = useCallback(() => {
    setStartPoint(null);
    setGoalPoint(null);
    setRoute(null);
    setRouteError(null);
    setPickMode('auto');
  }, []);

  const handleLocateMission = useCallback(
    (mission: MissionEntry) => {
      if (!levelDetail) return;
      const zoneId = mission.giver || mission.cargoSummary[0]?.zone || '';
      const zone = levelDetail.zones.find((z) => z.n === zoneId);
      setActiveTab('map');
      if (zone) {
        setHighlightedZoneId(zone.n);
        setSelectedFeature({ kind: 'zone', zone });
        setFocusTarget({ x: zone.x, z: zone.z, nonce: Date.now() });
      }
    },
    [levelDetail],
  );

  const handleLoadSampleProbe = useCallback(async () => {
    setActiveTab('probe');
    setProbeLoading(true);
    try {
      const sample = await fetchSampleProbe();
      setProbeRawText(sample.raw);
      setProbeReport(sample.parsed);
    } finally {
      setProbeLoading(false);
    }
  }, []);

  const handleAnalyzeProbe = useCallback(async () => {
    if (!probeRawText.trim()) return;
    setProbeLoading(true);
    try {
      const parsed = await parseProbeViaApi(probeRawText);
      setProbeReport(parsed);
    } finally {
      setProbeLoading(false);
    }
  }, [probeRawText]);

  const handleOpenLevelFromProbe = useCallback((levelId: string) => {
    setSelectedLevelId(levelId);
    setActiveTab('map');
  }, []);

  return (
    <div className="h-screen w-screen flex flex-col bg-[#0B1120] text-[#F8FAFC] overflow-hidden">
      <TopBar
        activeTab={activeTab}
        onSelectTab={setActiveTab}
        hasActiveRoute={Boolean(startPoint || goalPoint)}
        onClearRoute={handleClearRoute}
        onLoadSampleProbe={handleLoadSampleProbe}
        mapCount={levels.length}
      />

      <div className="flex-1 flex min-h-0 overflow-hidden">
        {activeTab !== 'probe' && (
          <MapSidebar
            levels={levels}
            selectedLevelId={selectedLevelId}
            onSelectLevel={setSelectedLevelId}
          />
        )}

        {loadError && activeTab !== 'probe' && (
          <main className="flex-1 flex items-center justify-center p-6">
            <div className="bg-rose-950/40 border border-rose-900 rounded-md px-4 py-3 text-sm text-rose-200">
              {loadError}
            </div>
          </main>
        )}

        {!loadError && activeTab === 'map' && levelDetail && (
          <>
            <MapCanvas
              level={levelDetail}
              roadMask={roadMask}
              route={route}
              routeLoading={routeLoading}
              startPoint={startPoint}
              goalPoint={goalPoint}
              finishedQuests={finishedQuestsSet}
              selectedFeature={selectedFeature}
              highlightedZoneId={highlightedZoneId}
              focusTarget={focusTarget}
              pickMode={pickMode}
              onSetPickMode={setPickMode}
              onSelectFeature={setSelectedFeature}
              onMapPickPoint={handleMapPickPoint}
            />
            <ZoneInspector
              level={levelDetail}
              route={route}
              routeError={routeError}
              startPoint={startPoint}
              goalPoint={goalPoint}
              respectRoadblocks={respectRoadblocks}
              finishedQuests={finishedQuestsSet}
              selectedFeature={selectedFeature}
              onToggleRespectRoadblocks={() => setRespectRoadblocks((v) => !v)}
              onToggleBlockerFinished={handleToggleBlockerFinished}
              onSetStart={setStartPoint}
              onSetGoal={setGoalPoint}
              onJumpToLevel={setSelectedLevelId}
            />
          </>
        )}

        {!loadError && activeTab === 'map' && !levelDetail && (
          <main className="flex-1 flex items-center justify-center text-xs text-slate-400 font-mono-num">
            Loading SnowRunner map data...
          </main>
        )}

        {!loadError && activeTab === 'missions' && levelDetail && (
          <MissionsView level={levelDetail} onLocateMission={handleLocateMission} />
        )}

        {activeTab === 'probe' && (
          <ProbeInspectorView
            rawText={probeRawText}
            report={probeReport}
            loading={probeLoading}
            onChangeRawText={setProbeRawText}
            onAnalyze={handleAnalyzeProbe}
            onLoadSample={handleLoadSampleProbe}
            onClear={() => {
              setProbeRawText('');
              setProbeReport(null);
            }}
            onOpenLevelFromProbe={handleOpenLevelFromProbe}
          />
        )}
      </div>
    </div>
  );
}
