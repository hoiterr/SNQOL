import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { buildRoadMaskDownsampled, computeRoadRoute, parseRnavBuffer } from './rnav';
import { parseProbeText, SAMPLE_PROBE_TEXT } from './probeParser';

const DATA_ROADS_DIR = path.resolve(process.cwd(), 'data', 'roads');

test('all 66 real .rnav files parse cleanly with valid headers and road coverage', () => {
  const files = fs.readdirSync(DATA_ROADS_DIR).filter((f) => f.endsWith('.rnav')).sort();
  assert.equal(files.length, 66, `Expected 66 .rnav files, found ${files.length}`);

  for (const file of files) {
    const buf = fs.readFileSync(path.join(DATA_ROADS_DIR, file));
    const grid = parseRnavBuffer(buf);
    assert.equal(grid.version, 1, `${file}: version must be 1`);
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

test('probeParser parses SAMPLE_PROBE_TEXT and detects null pointer roots as warnings', () => {
  const parsed = parseProbeText(SAMPLE_PROBE_TEXT);
  assert.equal(parsed.valid, true);
  assert.equal(parsed.levelId, 'level_us_01_01');
  assert.equal(parsed.trackedQuest, 'US_01_01_BUILD_A_BRIDGE_OBJ');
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
});
