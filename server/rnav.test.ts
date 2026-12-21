import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { buildRoadMaskDownsampled, computeRoadRoute, parseRnavBuffer } from './rnav';
import { parseProbeText, SAMPLE_PROBE_TEXT } from './probeParser';
import {
  aggregateParallelCargoDemand,
  applyProbeToSession,
  createNormalizedQuestSet,
  evaluateMissionStatus,
  getZoneCargoDemand,
  getZoneCargoSupplyStatus,
  groupBlockersByQuest,
  isQuestIdInSet,
  setQuestsCompleted,
  toggleMissionCompleted,
  toggleParallelActive,
  trackMission,
  type MissionSessionState,
} from '../web/lib/missionLifecycle';
import type { MissionEntry } from './types';

const DATA_ROADS_DIR = path.resolve(process.cwd(), 'data', 'roads');

test('all 66 real .rnav files parse cleanly with valid headers and road coverage', () => {
  const files = fs.readdirSync(DATA_ROADS_DIR).filter((f) => f.endsWith('.rnav')).sort();
  assert.equal(files.length, 66, `Expected 66 .rnav files, found ${files.length}`);

  for (const file of files) {
    const buf = fs.readFileSync(path.join(DATA_ROADS_DIR, file));
    const grid = parseRnavBuffer(buf);
    assert.ok(grid.version === 1 || grid.version === 2, `${file}: version must be 1 or 2`);
    assert.ok(grid.gridW > 0 && grid.gridH > 0, `${file}: positive grid dimensions`);
    assert.ok(grid.cellMeters > 0, `${file}: positive cellMeters`);
    assert.ok(grid.roadCells > 0, `${file}: must have road cells`);
  }
});

test('Pedro Bay (level_us_02_04_new) computes realistic road-following route and caches cost layers', () => {
  const buf = fs.readFileSync(path.join(DATA_ROADS_DIR, 'level_us_02_04_new.rnav'));
  const grid = parseRnavBuffer(buf);

  const first = computeRoadRoute(grid, {
    levelId: 'level_us_02_04_new',
    startX: -390,
    startZ: -340,
    goalX: 540,
    goalZ: 210,
    respectRoadblocks: true,
  });

  assert.equal(first.valid, true, first.error);
  assert.ok(first.points.length >= 6, 'Route should contain smoothed road waypoints');
  assert.ok(first.roadMeters >= first.straightMeters, 'Road distance must be >= straight-line distance');

  const second = computeRoadRoute(grid, {
    levelId: 'level_us_02_04_new',
    startX: -390,
    startZ: -340,
    goalX: 540,
    goalZ: 210,
    respectRoadblocks: true,
  });
  assert.equal(second.valid, true);
  assert.equal(second.cacheHit, true, 'Second route with same blocker mask must hit memoized cost layer');
  assert.equal(second.roadMeters, first.roadMeters);
});

test('Black River (level_us_01_01) responds to roadblock completion toggles and generates road mask', () => {
  const buf = fs.readFileSync(path.join(DATA_ROADS_DIR, 'level_us_01_01.rnav'));
  const grid = parseRnavBuffer(buf);
  assert.ok(grid.blockers.length > 0, 'Black River must expose roadblock/bridge blockers');

  const blocked = computeRoadRoute(grid, {
    levelId: 'level_us_01_01',
    startX: -400,
    startZ: -120,
    goalX: 380,
    goalZ: -640,
    finishedQuests: new Set(),
    respectRoadblocks: true,
  });
  assert.equal(blocked.valid, true, blocked.error);

  const allFinished = new Set(grid.blockers.map((b) => b.questId));
  const cleared = computeRoadRoute(grid, {
    levelId: 'level_us_01_01',
    startX: -400,
    startZ: -120,
    goalX: 380,
    goalZ: -640,
    finishedQuests: allFinished,
    respectRoadblocks: true,
  });
  assert.equal(cleared.valid, true, cleared.error);
  assert.equal(cleared.avoidedBlockers.length, 0);

  const mask = buildRoadMaskDownsampled(grid, 256);
  assert.ok(mask.width > 0 && mask.width <= 256);
  assert.ok(mask.height > 0 && mask.height <= 256);
  assert.equal(mask.data.length, mask.width * mask.height);
});

test('Built-bridge deck paving routes directly across previously water-disconnected & high-cost bridges', () => {
  // 1. Black River US_01_01_WOODEN_BRIDGE_TSK (100% water-disconnected in raw .rnav)
  const brGrid = parseRnavBuffer(fs.readFileSync(path.join(DATA_ROADS_DIR, 'level_us_01_01.rnav')));
  const wooden = brGrid.blockers.find((b) => b.questId === 'US_01_01_WOODEN_BRIDGE_TSK');
  assert.ok(wooden, 'Expected US_01_01_WOODEN_BRIDGE_TSK blocker in Black River');
  assert.ok((wooden.deckCells?.length ?? 0) > 0, 'Wooden Bridge must precompute deck corridor cells');

  const sx = wooden.x - 140;
  const sz = wooden.z + 20;
  const gx = wooden.x + 140;
  const gz = wooden.z - 20;

  const unbuiltWood = computeRoadRoute(brGrid, {
    levelId: 'level_us_01_01',
    startX: sx,
    startZ: sz,
    goalX: gx,
    goalZ: gz,
    finishedQuests: new Set(),
    respectRoadblocks: true,
  });
  const builtWood = computeRoadRoute(brGrid, {
    levelId: 'level_us_01_01',
    startX: sx,
    startZ: sz,
    goalX: gx,
    goalZ: gz,
    finishedQuests: new Set(['US_01_01_WOODEN_BRIDGE_TSK']),
    respectRoadblocks: true,
  });

  assert.equal(unbuiltWood.valid, true);
  assert.equal(builtWood.valid, true);
  assert.ok(
    builtWood.roadMeters + 100 < unbuiltWood.roadMeters,
    `Expected built Wooden Bridge (${builtWood.roadMeters}m) to be much shorter than unbuilt detour (${unbuiltWood.roadMeters}m)`,
  );
  assert.ok(
    builtWood.crossedBuiltBlockers?.includes('US_01_01_WOODEN_BRIDGE_TSK'),
    'Built route must report crossing US_01_01_WOODEN_BRIDGE_TSK',
  );
  assert.equal(
    builtWood.avoidedBlockers.includes('US_01_01_WOODEN_BRIDGE_TSK'),
    false,
    'Built Wooden Bridge must not appear in avoidedBlockers',
  );

  // Case-insensitive finishedQuests lookup + route LRU cache hit
  const builtLower = computeRoadRoute(brGrid, {
    levelId: 'level_us_01_01',
    startX: sx,
    startZ: sz,
    goalX: gx,
    goalZ: gz,
    finishedQuests: new Set(['us_01_01_wooden_bridge_tsk']),
    respectRoadblocks: true,
  });
  assert.equal(builtLower.valid, true);
  assert.equal(builtLower.roadMeters, builtWood.roadMeters);
  assert.equal(builtLower.cacheHit, true);

  // 2. Black River main steel river bridge (US_01_01_BUILD_A_BRIDGE_OBJ at -624, -542)
  const mainBridge = brGrid.blockers.find((b) => b.questId === 'US_01_01_BUILD_A_BRIDGE_OBJ');
  assert.ok(mainBridge, 'Expected US_01_01_BUILD_A_BRIDGE_OBJ blocker in Black River');
  const msx = mainBridge.x - 130;
  const msz = mainBridge.z + 10;
  const mgx = mainBridge.x + 130;
  const mgz = mainBridge.z - 10;

  const unbuiltMain = computeRoadRoute(brGrid, {
    levelId: 'level_us_01_01',
    startX: msx,
    startZ: msz,
    goalX: mgx,
    goalZ: mgz,
    finishedQuests: new Set(),
    respectRoadblocks: true,
  });
  const builtMain = computeRoadRoute(brGrid, {
    levelId: 'level_us_01_01',
    startX: msx,
    startZ: msz,
    goalX: mgx,
    goalZ: mgz,
    finishedQuests: new Set(['US_01_01_BUILD_A_BRIDGE_OBJ']),
    respectRoadblocks: true,
  });
  assert.equal(unbuiltMain.valid, true);
  assert.equal(builtMain.valid, true);
  assert.ok(unbuiltMain.avoidedBlockers.includes('US_01_01_BUILD_A_BRIDGE_OBJ'));
  assert.ok((unbuiltMain.detourSavedMeters ?? 0) > 100);
  assert.ok(builtMain.roadMeters + 100 < unbuiltMain.roadMeters);
  assert.ok(builtMain.crossedBuiltBlockers?.includes('US_01_01_BUILD_A_BRIDGE_OBJ'));
});

test('SnowRunner missionLifecycle models 1 HUD tracked mission + multiple parallel active missions & prerequisites', () => {
  const bridgeTask: MissionEntry = {
    id: 'US_01_01_BUILD_A_BRIDGE_OBJ',
    name: 'Bridge to Town',
    source: 'task',
    kind: 'task',
    giver: 'US_01_01_GIVER',
    giverName: 'Bridge Giver',
    stages: [],
    unlocks: [],
    infra: true,
    money: 2400,
    exp: 250,
    blockers: [],
    blockerNames: [],
    canStartFromMenu: false,
    cargoSummary: [{ cargoId: 'CargoMetalPlanks', cargoName: 'Metal Beams', count: 1, slots: 2, zone: 'US_01_01_BRIDGE' }],
  };
  const contractAfterBridge: MissionEntry = {
    id: 'US_01_01_CONTRACT_01',
    name: 'Timber for the Locals',
    source: 'contract',
    kind: 'contract',
    giver: '',
    giverName: '',
    stages: [],
    unlocks: [],
    infra: false,
    money: 5000,
    exp: 500,
    blockers: ['US_01_01_BUILD_A_BRIDGE_OBJ'],
    blockerNames: ['Bridge to Town'],
    canStartFromMenu: true,
    cargoSummary: [
      { cargoId: 'CargoWoodenPlanks', cargoName: 'Wooden Planks', count: 2, slots: 1, zone: 'US_01_01_TOWN' },
      { cargoId: 'CargoMetalPlanks', cargoName: 'Metal Beams', count: 1, slots: 2, zone: 'US_01_01_TOWN' },
    ],
  };
  const openContract: MissionEntry = {
    id: 'US_01_01_CONTRACT_02',
    name: 'Supplies to Farm',
    source: 'contract',
    kind: 'contract',
    giver: '',
    giverName: '',
    stages: [],
    unlocks: [],
    infra: false,
    money: 3200,
    exp: 300,
    blockers: [],
    blockerNames: [],
    canStartFromMenu: true,
    cargoSummary: [{ cargoId: 'CargoBricks', cargoName: 'Bricks', count: 2, slots: 1, zone: 'US_01_01_FARM' }],
  };

  let session: MissionSessionState = {
    trackedQuestId: null,
    activeQuestIds: [],
    finishedQuestIds: [],
  };
  assert.equal(evaluateMissionStatus(bridgeTask, session).status, 'task_at_giver');
  assert.equal(evaluateMissionStatus(contractAfterBridge, session).status, 'locked');
  assert.equal(evaluateMissionStatus(openContract, session).status, 'ready_contract');

  // Track bridgeTask and mark openContract active in parallel
  session = trackMission(session, bridgeTask.id);
  session = toggleParallelActive(session, openContract.id);
  assert.equal(evaluateMissionStatus(bridgeTask, session).status, 'tracked');
  assert.equal(evaluateMissionStatus(openContract, session).status, 'active_parallel');

  // Combined cargo demand aggregates tracked + parallel missions
  const demand = aggregateParallelCargoDemand(
    [bridgeTask, contractAfterBridge, openContract],
    session,
  );
  assert.equal(demand.length, 2);
  const byCargo = new Map(demand.map((d) => [d.cargoId, d]));
  assert.equal(byCargo.get('CargoMetalPlanks')?.trackedUnits, 1);
  assert.equal(byCargo.get('CargoMetalPlanks')?.totalSlots, 2);
  assert.equal(byCargo.get('CargoBricks')?.parallelUnits, 2);
  assert.equal(byCargo.get('CargoBricks')?.totalSlots, 2);

  // Completing bridgeTask clears it from tracked/active and unlocks contractAfterBridge (ready_contract)
  session = toggleMissionCompleted(session, bridgeTask.id);
  assert.equal(evaluateMissionStatus(bridgeTask, session).status, 'completed');
  assert.equal(session.trackedQuestId, null);
  assert.equal(evaluateMissionStatus(contractAfterBridge, session).status, 'ready_contract');
});

test('probeParser parses SAMPLE_PROBE_TEXT, phased buildings, and telemetry provenance', () => {
  const parsed = parseProbeText(SAMPLE_PROBE_TEXT);
  assert.equal(parsed.valid, true);
  assert.equal(parsed.levelId, 'level_us_01_01');
  assert.equal(parsed.trackedQuest, 'US_01_01_BUILD_A_BRIDGE_OBJ');
  assert.equal(parsed.dataSource, 'LIVE_MEMORY');
  assert.ok(parsed.truckPos !== null);
  assert.equal(parsed.roots.length, 5);
  assert.equal(parsed.cargos.length, 4);
  assert.equal(parsed.cargos.filter((c) => c.packed).length, 2);
  assert.equal(parsed.netManagerSlots.length, 3);
  assert.deepEqual(parsed.combineTruckCargoes, ['CargoMetalPlanks', 'CargoWoodenPlanks']);

  const broken = parseProbeText(`
Level: level_us_02_04_new
SaveSystem = 0x0000000000000000
TrackedCtrl = 0x000001E8B9124C40 | ok
WARN: slot[8] empty
  `);
  assert.equal(broken.valid, true);
  assert.equal(broken.roots[0].status, 'null');
  assert.ok(broken.warnings.length >= 2);

  // startIdx === goalIdx regression test on real Black River grid
  const brGrid = parseRnavBuffer(fs.readFileSync(path.join(DATA_ROADS_DIR, 'level_us_01_01.rnav')));
  const shortRoute = computeRoadRoute(brGrid, {
    levelId: 'level_us_01_01',
    startX: -400,
    startZ: 160,
    goalX: -384,
    goalZ: 160,
  });
  assert.equal(shortRoute.valid, true);
  assert.ok(shortRoute.points.length >= 2);
  assert.ok(shortRoute.roadMeters >= shortRoute.straightMeters);

  // Real DumpLiveSslProbe formatting + ModelsPhaseBuildingManager regression test
  const realDump = parseProbeText(`
Level: level_us_01_02
tracked= active=4 finished=123
tracked= map=level_us_01_02
truck: valid=1 id=gmc_mh9500 level=level_us_01_02 pos=(814.7, 115.8, 777.2) speed=0.0
--- Carried / Overpacked Cargo Near Truck ---
  CargoMetalPlanks: packed=0 loose=2 minDist=19.4m
--- Spawned Cargo Diagnostics (GameSession[69]->TruckCollisionController[30]) ---
  containerClass=TruckCollisionController ok=1 entries=6 matchedSpawned=1
  [0] obj=0x11223344 cls=SpawnedCargoData cargo=CargoWoodenPlanks slot=slot_0 havePos=1 pos=(815.0,116.0,777.0) dist=1.2m
  +0040 -> CargoMetalPlanks
  hudCargoSlots=ok [5/5] truckCap=5 trlCap=0 CargoMetalPlanks=1p
  onTruck inferred: CargoBricks=1 level=level_us_01_02
--- Phased Building States (GameSession[17]->ModelsPhaseBuildingManager[4]) ---
  managerClass=ModelsPhaseBuildingManager states=2
  [0] tag=US_01_02_BRIDGE_01 state=built_phase_2
  [1] tag=US_01_02_ROCKSLIDE_01 state=0
  `);
  assert.equal(realDump.trackedQuest, null);
  assert.equal(realDump.dataSource, 'LIVE_MEMORY');
  assert.equal(realDump.finishedCount, 123);
  assert.equal(realDump.activeCount, 4);
  assert.equal(realDump.cargos.length, 2);
  assert.equal(realDump.cargos[0].distanceM, 19.4);
  assert.equal(realDump.cargos[0].provenance, 'INFERRED');
  assert.equal(realDump.cargos[1].packed, true);
  assert.equal(realDump.cargos[1].provenance, 'LIVE_COLLISION');
  assert.equal(parsed.cargos[0].provenance, 'LIVE_NET');
  assert.equal(realDump.netManagerSlots.length, 1);
  assert.deepEqual(realDump.combineTruckCargoes, ['CargoMetalPlanks']);
  assert.equal(realDump.phasedBuildings?.length, 2);
  assert.equal(realDump.phasedBuildings?.[0].tag, 'US_01_02_BRIDGE_01');
  assert.equal(realDump.phasedBuildings?.[0].built, true);
  assert.equal(realDump.phasedBuildings?.[1].built, false);
});

test('missionLifecycle normalizes quest IDs, deduplicates multi-span bridges, and mutates sessions cleanly', () => {
  const norm = createNormalizedQuestSet(['US_01_01_BUILD_A_BRIDGE_OBJ', '  us_10_01_bridge  ']);
  assert.equal(isQuestIdInSet('us_01_01_build_a_bridge_obj', norm), true);
  assert.equal(isQuestIdInSet('US_10_01_BRIDGE', norm), true);
  assert.equal(isQuestIdInSet('US_10_01_OTHER', norm), false);

  // Duncan Bay (level_us_10_01) has 13 physical blocker spans across 11 unique bridge/roadblock quests
  const duncanGrid = parseRnavBuffer(fs.readFileSync(path.join(DATA_ROADS_DIR, 'level_us_10_01.rnav')));
  const grouped = groupBlockersByQuest(
    duncanGrid.blockers.map((b, i) => ({
      index: i,
      questId: b.questId,
      questName: b.questId,
      x: b.x,
      z: b.z,
      radius: b.radius,
    })),
  );
  assert.equal(duncanGrid.blockers.length, 13);
  assert.equal(grouped.length, 11);
  assert.ok(grouped.some((g) => g.spanCount === 2));

  let session: MissionSessionState = {
    trackedQuestId: 'US_01_01_BRIDGE',
    activeQuestIds: ['US_01_01_BRIDGE', 'US_01_01_OTHER'],
    finishedQuestIds: [],
  };
  session = setQuestsCompleted(session, ['us_01_01_bridge'], true);
  assert.equal(session.trackedQuestId, null);
  assert.deepEqual(session.activeQuestIds, ['US_01_01_OTHER']);
  assert.equal(session.finishedQuestIds.length, 1);

  session = applyProbeToSession(session, 'US_01_01_NEXT', ['US_01_01_BUILT_PHASE']);
  assert.equal(session.trackedQuestId, 'US_01_01_NEXT');
  assert.ok(session.activeQuestIds.includes('US_01_01_NEXT'));
  assert.ok(session.finishedQuestIds.includes('US_01_01_BUILT_PHASE'));
});

test('getZoneCargoDemand and getZoneCargoSupplyStatus prioritize active missions and flag stock states', () => {
  const mkMission = (
    id: string,
    name: string,
    source: 'task' | 'contract',
    cargoSummary: MissionEntry['cargoSummary'],
    opts?: { blockers?: string[]; infra?: boolean },
  ): MissionEntry => ({
    id,
    name,
    kind: source,
    source,
    giver: '',
    giverName: '',
    stages: [],
    blockers: opts?.blockers ?? [],
    blockerNames: [],
    unlocks: [],
    infra: Boolean(opts?.infra),
    canStartFromMenu: source === 'contract',
    money: 2000,
    exp: 200,
    cargoSummary,
  });

  const mDone = mkMission('M_DONE', 'Old Delivery', 'contract', [
    { cargoId: 'CargoBricks', cargoName: 'Bricks', count: 2, slots: 1, zone: 'US_01_01_TOWN' },
  ]);
  const mParallel = mkMission('M_PAR', 'Parallel Timber', 'contract', [
    { cargoId: 'CargoWoodenPlanks', cargoName: 'Wooden Planks', count: 2, slots: 1, zone: 'us_01_01_town' },
  ]);
  const mTracked = mkMission(
    'M_TRK',
    'Bridge Steel',
    'task',
    [
      { cargoId: 'CargoMetalPlanks', cargoName: 'Metal Beams', count: 3, slots: 2, zone: 'US_01_01_TOWN' },
    ],
    { infra: true },
  );
  const mLocked = mkMission(
    'M_LOCK',
    'Future Concrete',
    'contract',
    [
      { cargoId: 'CargoConcreteBlocks', cargoName: 'Concrete Blocks', count: 1, slots: 1, zone: 'US_01_01_TOWN' },
    ],
    { blockers: ['M_TRK'] },
  );

  const session: MissionSessionState = {
    trackedQuestId: 'M_TRK',
    activeQuestIds: ['M_TRK', 'M_PAR'],
    finishedQuestIds: ['M_DONE'],
  };

  // Inbound cargo demand sorted: tracked -> active_parallel -> locked -> completed
  const zoneDemand = getZoneCargoDemand(
    'US_01_01_TOWN',
    [mDone, mLocked, mParallel, mTracked],
    session,
  );
  assert.equal(zoneDemand.length, 4);
  assert.deepEqual(
    zoneDemand.map((d) => d.status),
    ['tracked', 'active_parallel', 'locked', 'completed'],
  );
  assert.equal(zoneDemand[0].totalSlots, 6); // 3 * 2 slots
  assert.equal(zoneDemand[0].isInfra, true);

  // Warehouse supply cross-referenced against demand: shortage, low, unlimited, depleted
  const supply = getZoneCargoSupplyStatus(
    [
      { c: 'CargoFuel', n: -1, displayName: 'Fuel', slots: 1 },
      { c: 'CargoConcreteBlocks', n: 2, displayName: 'Concrete Blocks', slots: 1 },
      { c: 'CargoWoodenPlanks', n: 0, displayName: 'Wooden Planks', slots: 1 },
      { c: 'CargoMetalPlanks', n: 2, displayName: 'Metal Beams', slots: 2 },
    ],
    [mDone, mLocked, mParallel, mTracked],
    session,
  );
  assert.deepEqual(
    supply.map((s) => s.cargoId),
    ['CargoMetalPlanks', 'CargoWoodenPlanks', 'CargoConcreteBlocks', 'CargoFuel'],
  );
  assert.equal(supply[0].stockState, 'shortage'); // stock 2 < tracked demand 3
  assert.equal(supply[0].demandTier, 'tracked');
  assert.equal(supply[1].stockState, 'depleted'); // stock 0
  assert.equal(supply[1].demandTier, 'parallel');
  assert.equal(supply[2].stockState, 'low'); // stock 2 <= 2
  assert.equal(supply[2].demandTier, 'open');
  assert.equal(supply[3].stockState, 'unlimited');
  assert.equal(supply[3].demandTier, 'idle');
});


