import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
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
import {
  applyProbeToSession,
  createNormalizedQuestSet,
  setQuestsCompleted,
  toggleMissionCompleted,
  toggleParallelActive,
  trackMission,
  type MissionSessionState,
} from './lib/missionLifecycle';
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
const SESSION_STORAGE_KEY = 'snqol_mission_sessions_v1';

const EMPTY_SESSION: MissionSessionState = {
  trackedQuestId: null,
  activeQuestIds: [],
  finishedQuestIds: [],
};

function loadStoredSessions(): Record<string, MissionSessionState> {
  try {
    const raw = window.localStorage.getItem(SESSION_STORAGE_KEY);
    if (!raw) return {};
    const parsed = JSON.parse(raw);
    if (parsed && typeof parsed === 'object') return parsed;
  } catch {
    // Ignore storage quota or malformed JSON
  }
  return {};
}

function pickInitialRouteEndpoints(
  level: LevelDetailResponse,
): { start: RouteEndpoint; goal: RouteEndpoint } | null {
  const garages = level.zones.filter((z) => classifyZone(z) === 'garage');
  const supplies = level.zones.filter((z) => classifyZone(z) === 'supply');
  const fuels = level.zones.filter((z) => classifyZone(z) === 'fuel');

  const startZone = garages[0] || fuels[0] || supplies[0] || level.zones[0];
  if (!startZone) return null;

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
  const [sessionsByLevel, setSessionsByLevel] = useState<Record<string, MissionSessionState>>(() =>
    loadStoredSessions(),
  );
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
  const pendingProbeStartRef = useRef<{ levelId: string; start: RouteEndpoint } | null>(null);

  // Persist mission/bridge session state locally
  useEffect(() => {
    try {
      window.localStorage.setItem(SESSION_STORAGE_KEY, JSON.stringify(sessionsByLevel));
    } catch {
      // Ignore private-mode storage errors
    }
  }, [sessionsByLevel]);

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

        const pendingProbe = pendingProbeStartRef.current;
        if (pendingProbe && pendingProbe.levelId === detail.id) {
          pendingProbeStartRef.current = null;
          const initial = pickInitialRouteEndpoints(detail);
          setStartPoint(pendingProbe.start);
          setGoalPoint(initial?.goal ?? null);
          setFocusTarget({ x: pendingProbe.start.x, z: pendingProbe.start.z, nonce: Date.now() });
          return;
        }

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

  const currentSession = sessionsByLevel[selectedLevelId] ?? EMPTY_SESSION;
  const finishedQuestsList = currentSession.finishedQuestIds;
  const finishedQuestsSet = useMemo(
    () => createNormalizedQuestSet(finishedQuestsList),
    [finishedQuestsList],
  );

  // Compute real .rnav road-following route whenever endpoints or bridge states change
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
      finishedQuests: sessionsByLevel[levelDetail.id]?.finishedQuestIds || [],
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
  }, [levelDetail, startPoint, goalPoint, respectRoadblocks, sessionsByLevel]);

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
      setSessionsByLevel((prev) => {
        const cur = prev[selectedLevelId] ?? EMPTY_SESSION;
        return {
          ...prev,
          [selectedLevelId]: toggleMissionCompleted(cur, questId),
        };
      });
    },
    [selectedLevelId],
  );

  const handleSetAllBlockersBuilt = useCallback(
    (built: boolean) => {
      if (!levelDetail) return;
      const blockerIds = levelDetail.rnav.blockers.map((b) => b.questId);
      setSessionsByLevel((prev) => ({
        ...prev,
        [selectedLevelId]: setQuestsCompleted(
          prev[selectedLevelId] ?? EMPTY_SESSION,
          blockerIds,
          built,
        ),
      }));
    },
    [levelDetail, selectedLevelId],
  );

  const handleTrackMission = useCallback(
    (questId: string) => {
      setSessionsByLevel((prev) => ({
        ...prev,
        [selectedLevelId]: trackMission(prev[selectedLevelId] ?? EMPTY_SESSION, questId),
      }));
    },
    [selectedLevelId],
  );

  const handleToggleParallelMission = useCallback(
    (questId: string) => {
      setSessionsByLevel((prev) => ({
        ...prev,
        [selectedLevelId]: toggleParallelActive(prev[selectedLevelId] ?? EMPTY_SESSION, questId),
      }));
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
    (mission: MissionEntry, alsoRoute = false) => {
      if (!levelDetail) return;
      const zoneId = mission.giver || mission.cargoSummary[0]?.zone || '';
      const zone = levelDetail.zones.find((z) => z.n === zoneId);
      setActiveTab('map');
      if (zone) {
        setHighlightedZoneId(zone.n);
        setSelectedFeature({ kind: 'zone', zone });
        setFocusTarget({ x: zone.x, z: zone.z, nonce: Date.now() });
        if (alsoRoute) {
          setGoalPoint({ x: zone.x, z: zone.z, label: `${mission.name} (${zone.displayName})` });
        }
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

  const handleApplyProbeToMap = useCallback(
    (report: ParsedProbeReport) => {
      const targetLevel = report.levelId || selectedLevelId;
      const builtTags = (report.phasedBuildings ?? [])
        .filter((pb) => pb.built)
        .map((pb) => pb.tag);
      if (report.trackedQuest || builtTags.length > 0) {
        setSessionsByLevel((prev) => ({
          ...prev,
          [targetLevel]: applyProbeToSession(
            prev[targetLevel] ?? EMPTY_SESSION,
            report.trackedQuest,
            builtTags,
          ),
        }));
      }
      if (report.truckPos) {
        const truckStart: RouteEndpoint = {
          x: report.truckPos.x,
          z: report.truckPos.z,
          label: 'Live Truck (Probe)',
        };
        if (targetLevel === selectedLevelId && levelDetail?.id === targetLevel) {
          setStartPoint(truckStart);
          setFocusTarget({ x: truckStart.x, z: truckStart.z, nonce: Date.now() });
        } else {
          pendingProbeStartRef.current = { levelId: targetLevel, start: truckStart };
        }
      }
      setSelectedLevelId(targetLevel);
      setActiveTab('map');
    },
    [levelDetail, selectedLevelId],
  );

  const trackedMissionName = useMemo(() => {
    if (!levelDetail || !currentSession.trackedQuestId) return null;
    const found = levelDetail.missions.find(
      (m) => m.id.toLowerCase() === currentSession.trackedQuestId!.toLowerCase(),
    );
    return found ? found.name : currentSession.trackedQuestId;
  }, [levelDetail, currentSession.trackedQuestId]);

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
              session={currentSession}
              finishedQuests={finishedQuestsSet}
              trackedMissionName={trackedMissionName}
              parallelActiveCount={Math.max(
                0,
                currentSession.activeQuestIds.length - (currentSession.trackedQuestId ? 1 : 0),
              )}
              selectedFeature={selectedFeature}
              onToggleRespectRoadblocks={() => setRespectRoadblocks((v) => !v)}
              onToggleBlockerFinished={handleToggleBlockerFinished}
              onSetAllBlockersBuilt={handleSetAllBlockersBuilt}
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
          <MissionsView
            level={levelDetail}
            session={currentSession}
            onTrackMission={handleTrackMission}
            onToggleParallel={handleToggleParallelMission}
            onToggleCompleted={handleToggleBlockerFinished}
            onLocateMission={handleLocateMission}
          />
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
            onApplyProbeToMap={handleApplyProbeToMap}
          />
        )}
      </div>
    </div>
  );
}
