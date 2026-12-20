# Planner correctness and optimization — implementation plan

**For the next coding agent.** This is a logic-first session. Do not redesign the HUD, web inspector, or game binaries. Read `docs/AGENT_GUIDE.md`, then read this whole file before editing. The plan is based on the committed work at `6d5bd5a`; the earlier baseline is `bee6411`.

## Executive verdict

The three logistics commits add useful mechanisms, and the existing host tests pass, but the planner is **not yet safe to ship as an optimizer**:

- The planner and the route handed to the player can disagree. With overpack off, a six-slot truck can be told to collect ten slots at one stop.
- The mission forecast marks a mission finished and unlocks its successors even when a stage received nothing or only part of its cargo. It also ignores cargo already on the truck and completed visits.
- The new mission itinerary is not connected to any playable route or UI consumer. `campaign.trips` is read only inside its own file; the route converter is Hauling-only.
- Staged-cargo support is honest in unit tests but not operational: nothing in the product populates `SaveState.stagedCargoEvidence`, and the mission/Haul campaign builders deliberately skip staged sources. Contradictory observations can also be merged into a "usable" record.
- The trip packer still fails simple cases. On the 252-case two-cargo grid it makes too many trips in 15 cases (old code: 8) and emits an over-capacity route in 17 cases. The added generic lookahead fixed some cases and regressed others.
- On the real Pedro Bay fixture, the emitted route reports 1,167.67 m while replaying the same stop coordinates through the project's road grid with the same cleared mask gives 3,071.97 m. The final bulk merge overwrites road distances with straight-line distances.

Do not build a cleverer solver on top of these foundations. **First make the output a faithful, feasible projection of the plan. Then make the plan state transitions exact. Then improve the optimiser.**

## Provenance and baseline

- Repo: `/home/mike/Documents/Orca, proj#1/snowrunner-qol`
- Audited commit: `6d5bd5a8ad458e060f2eba739d79459c40580ae4` (`main`, three commits ahead of `origin/main`).
- Previous audit baseline: `bee6414dd4dbc88a20f0c8c7950c2a5c9b7c463`.
- Do not disturb pre-existing staged edits in `dist/`, `src/ui/*`, `src/ui/internal.h` or `tools/snapshot.cpp`, or untracked `docs/HUD_PLANNER_HANDOFF.md` and `sketches/`. Never `git reset`, `git checkout --`, or `git add -A`.
- Build and tests were run in scratch from a clean extraction. All 9 CTest suites pass at `6d5bd5a`; this means the tests cover the happy paths, not that the invariants hold.
- Audit evidence: `/home/mike/Documents/SnowRunner-HUD-review/logic-6d5bd5a/`.
  - `replay.cpp`, `replay.sh`, `gate.py` — rerunnable deterministic C++ scenarios and grid.
  - `6d5bd5a.txt`, `6d5bd5a.csv` — current results.
  - `bee6411.txt`, `bee6411.csv` — before-handoff results.
  - `ctest.txt`, `original-fixtures.txt` — existing test status and earlier core fixture replay.

## Reproduction (read-only)

From the repo root, create a scratch build and preserve the evidence:

```bash
AUD="${TMPDIR:?}/sr-plan-audit"; mkdir -p "$AUD"
cmake -S . -B "$AUD/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build "$AUD/build" --parallel 6
ctest --test-dir "$AUD/build" --output-on-failure
E=/home/mike/Documents/SnowRunner-HUD-review/logic-6d5bd5a
bash "$E/replay.sh" "$AUD/build" > "$AUD/before.txt"
python3 "$E/gate.py" "$AUD/before.txt" "$AUD/before.csv"   # expected exit 1 at 6d5bd5a
```

On a machine where the tests contend for fixed `/tmp` PNG names, run them under `bwrap` with a private `/tmp` or serial. Use a release build so performance checks are meaningful; the host test helper explicitly uses `-UNDEBUG`.

`gate.py` is intentionally diagnostic: at `6d5bd5a` it reports 17 `capacity`, 17 `manifest` and 15 `extra_run` cases per auto setting (`--packing` ignores only `extra_run`). `forecast` and `supply_or_empty` may become nonzero on bad fixes. A clean tree must pass **with no flags**, strict `exit 0`.

## What is already correct / worth retaining

- 9/9 host suites pass.
- The small fixed fixture (three slots, two planks + two beams) now uses 2 mixed runs and 992.029 m including returns, versus 3 greedy runs before. Do not regress it.
- The two-pickup fixture now produces one 420 m run (`H3_NORTH` → `H3_SOUTH` → `H3_BRIDGE` → `H3_MILL`).
- Existing locks, manually pinned stops, hub override, slot budgets, visited-pickup keys and overpack configuration must keep their current tests passing.
- Signed cargo inventory was balanced in the diagnostic grid (`unbalanced=0`, `lost=0`); the failures are in capacity and cross-run projection, not (yet) in unaccounted cargo totals.

## Required invariants

Write tests for these before changing behaviour. Any optimiser must satisfy all of them.

1. **One authority for the visible trip.** `loadPlan`, the ordered `route.stops`, and `campaign.trips[0]` describe the same first trip. A later post-processing pass may enrich paths, not add cargo from a different run.
2. **Feasibility at every point.** With normal rig capacity and overpack disabled, cumulative slots on a trip never exceed capacity after any pickup. A single indivisible oversized item is a separate declared trailer/overpack case, never silently packed. If the plan cannot fit all demand, return an explicit partial/infeasible result and missing items; never present it as complete.
3. **Exact mission transition.** A stage is complete only when *all* delivery, visit and action requirements are satisfied, across as many trips as needed. Only then may the next stage begin and may quest unlocks (sources, gateways, garages) become available. A successful pickup or a non-empty trip is not completion.
4. **Single inventory ledger.** Already-carried cargo, staged usable cargo, warehouse stock and spawned/dropped cargo are debited once and reserved for only one requirement. A plan must not pick a replacement for cargo already on the truck if it can deliver it. Staged cargo is never counted as delivered. Staging instructions must name a real, compatible location and an explicit later retrieval step.
5. **Distance has a declared basis.** Every leg cost is either a road path computed with the current finished quests/partial bridge-cleared mask or a labelled straight-line estimate. Sum the connected itinerary, including empty return from each run's last drop to the next pickup. Never sum unrelated coordinates across maps. Never overwrite a road cost with a straight-line cost during route merging.
6. **User constraints survive.** Hub override, slot budget/manual mode, pins, exact and wildcard exclusions, visited-pickup keys, locked routes and overpack mode must be honoured by the campaign planner and not reintroduced by `RefineAndSelectQuickWins`.
7. **No silent truncation.** Search work limits may shorten search quality, but never remove unserved cargo or later stages without an explicit status (`truncated`, `unserved`, `missingStock`, `infeasible`, etc.). A plan is deterministic for identical inputs.

## Findings with evidence (priority order)

### P0-1. Final route can violate capacity and load-plan manifest
On `H3` fixture with capacity 6, 4 planks at `H3_NORTH` → `H3_BRIDGE`, 3 beams at `H3_NORTH` → `H3_MILL`, `plan.allowOverpack=false`:

- Campaign correctly picks two trips: beams 3 first (6 slots), planks 4 second (4 slots).
- Emitted route after `EvaluateOpportunities` contains `H3_NORTH(10)` with all 4 planks and 3 beams at one pickup, then Bridge −4 and Mill −6. `route.peakSlots == 10`, `loadPlan.units == 3`, nickname "manifest mismatch".
- 17/252 grid cases fail capacity/manifest; examples capacities 6 with planks 4–5, capacity 8 with planks 4–6.

Likely interaction: `ApplyCampaignHaulPlanToOutput` and `ApplyCampaignRouteToOutput` (`src/logistics/campaign_planner.cpp:2970–3320`) install the first trip, then `RefineAndSelectQuickWins` is called afterward (`src/logistics/opportunities.cpp:3570–3572`) and auto-bundling can add stops from another trip. The bulk merge in `src/logistics/route_optimizer.cpp:2597–2800` can also merge same-zone stops without checking the planned trip's cargo. Confirm with a focused trace before editing; solve structurally, not with a clamp that hides cargo.

**Tests:** assert route peak by replaying signed cargo from stop items (not the planner's own `peakSlots` field); assert pickup manifest counts match loadPlan and first campaign trip; assert no item from second trip appears in first route; cover same pickup and different pickup per trip. A `plan` test with the sample above must never show >6 slots when overpack is false. If overpack allowed, return expected declared overage.

### P0-2. Mission simulation declares success when supply is missing or partial
`src/logistics/campaign_planner.cpp` mission loop around `2645–2772` pushes a trip for whatever `addPickupChain` could obtain, then unconditionally `simulatedFinished.insert(q.id)` after the stages. It does not verify stage completion and never tracks partial delivery across trips.

Reproduced with synthetic `M3` fixture (tracked `M3_Q_TARGET` locked by `M3_Q_UNLOCK`: one Concrete Blocks delivery; target stage 0 Bricks at remote sibling; stage 1 Metal Beams crafted from 2 Wooden Planks; plus a visit and action):

- **No concrete source:** forecast still emits F1 `M3_GIVER` with zero load, then F2 picks unlocked source Bricks, F3 crafts Metal Beams. It never has concrete, yet assumes the unlock completed and makes Bricks available.
- **Requirement = 3 concrete, warehouse stock = 1:** F1 picks/drops only 1, yet unlock proceeds to Bricks and crafting.
- **Requirement = 7, capacity = 4:** forecast trip has loadSlots 7/4; the surface load plan caps to 4. This is a separate capacity violation in campaign load itself.
- **Completed visit:** active objective has `M3_VISIT.visited=true`, but the forecast still schedules `M3_VISIT`. `appendVisit` ignores visited state at `src/logistics/campaign_planner.cpp:2712–2737`.
- **Already carried Bricks (1) for active target:** forecast still schedules `M3_UNLOCK_SOURCE` Brick pickup instead of using onboard cargo. Same for the haul fixture with 2 planks onboard: forecast includes another North plank pickup/trip although carried planks can satisfy Bridge.

**Required redesign:** make mission simulation an explicit state machine with a pure transition function: consume carried/free stock → obtain what is feasible → deliver/visit/action → check **all** stage requirements → advance stage and apply unlocks only if satisfied. A trip may carry partial stage cargo and must return for the rest. A stage needing more cargo than stock yields an explicit shortfall result and stops dependent planning. Completed visits/actions are omitted from further plans. Model carried and staged cargo before querying supply. Keep existing acceptance and gateway behavior.

**Tests:** the four cases above, plus exact completion (3/3) unlocks, multi-delivery stage with one missing type, carried 1 reduces pickup 3→2 and preserves stage order, partial visits, step order and locked gating, and a clean re-plan after real completion.

### P0-3. Mission itinerary is not wired to playable output
`campaign.trips` has no source consumer outside `src/logistics/campaign_planner.cpp` (grep across `src` and `web`; only tests iterate it). `ApplyCampaignHaulPlanToOutput` and `ApplyCampaignRouteToOutput` return unless `RouteMode::Hauling`. Repro: `mission` case at `6d5bd5a` has `campaign.trips == 2`, but `route.stops` is empty and `loadPlan` invalid.

This is an integration defect, not a UI polish item. Choose one explicit boundary in the core:

- add a mission-campaign→first-trip adapter producing the same `LoadPlan` and ordered stops as the Haul path, with mission-only accept/visit/craft actions correctly annotated; and
- expose the rest of the itinerary through a stable value object or output field that the future board/HUD can read. Do not rely on an unconsumed parallel struct.

Do not let "mission itinerary" mean only "tests can see internal vector". Tests must read `MapLogistics` outputs as the HUD would. Keep user-facing layout changes out of this session; pure API is enough.

### P1-1. Road-distance claims are wrong after merging
`src/logistics/route_optimizer.cpp:2782–2798` resets every stop's `distFromPrev` to `Dist2D(...)` and recomputes `totalMeters` for all stops after the bulk merge. This discards road distances produced earlier at `1805–1817` and ignores cleared blockers.

Real `Pedro Bay` (`level_us_02_04_new.rnav`, fixture `mGs.position={120,0,-120}`, save revision 3701, mission=0 then hauling) currently emits hauling route `totalMeters=1167.67`; stops are accept/pickup/drop with reported distances 461.362, 0, 448.048, 258.264. Same endpoints replayed with `FindPathWithClearedMask(..., grid->ComputeClearedMask(&save.finished, out.clearedBlockerMask), true)` give 1029.94, 698.404, 1343.63 = **3071.97 m**. Hauling mode even has 21 trips in the campaign; only first trip is projected. Treat this as an estimate-labelling and route-cost defect.

**Fix:** do not recompute raw straight distances in the merge; carry/retain road path points and costs for retained stops. Recompute only the legs whose predecessor changed, using the same map, cleared mask, bridge state and a cache key that includes all of those. Do not silently consume a query budget then label a straight estimate as road-routed. Mission planner also sums raw `Dist2D` at `2748–2767`, while Haul has `legMeters` (`1465–1528`); unify under one travel-cost service with `basis` (`Road`, `Estimate`) and tests.

### P1-2. Campaign ignores pins/exclusions and partly ignores constraints
`PlanCampaignFromForecast` never reads `ctx.planner->excludedKeys` or `selectedKeys`. Repro `Excluded`: excluding `H3_Q_BEAMS\n*` still emits both planks and beams. Exact key `H3_Q_BEAMS\nCargoMetalPlanks` also ignored. `refine` then also auto-bundles because `haulAutoFill` makes `ctx.autoBundle` true in Hauling (`opportunities.cpp:3375–3376`) even if planner autoBundle is false; verify whether that is intended for Haul.

Define exact semantics and implement once: wildcard excludes all cargo for that quest; exact key excludes that quest/cargo pair; selected keys must appear in planning if feasible (first trip may hold only part; rest stays later); exclusions must not be undone by any later auto-fill. Preserve `bulkHubOverrideZoneId`, `slotBudgetManual`, `allowOverpack`, `slotBudget`. Existing locked-plan tests must remain green. Test both exact and wildcard plus hub override, selected over capacity, and excluded tracked/active jobs.

### P1-3. Staged cargo is not actually usable by campaigns
`SaveState.stagedCargoEvidence` is referenced only in `src/types.h:778` and `src/logistics.cpp:81`. No game reader or UI writes it; nothing confirms a record. Therefore in production the only inputs come from `worldCargoPositions`, which `ReconcileStagedCargo` marks `uncertain=true`, `recoverable=false` (so `Usable()` is false). Unit tests inject `stagedCargoEvidence` directly.

Even with valid confirmed records, campaign builders exclude staged sources: hub creation skips `src.isStaged` (`campaign_planner.cpp:1250–1258`), and `missionSourceFor` skips it at `2385`. Only quick-wins/tracked paths call `ReserveStagedSource` (`opportunities.cpp:742`, `tracked_solver.cpp:284`). Thus fetch-at-siting remains suggested after confirming usable staged cargo. Fix the planning source ledger so first-party Haul and Mission itinerary consider confirmed staged cargo as a source at that location, with retrieval/pack leg, and do not count it as a delivered requirement.

Staging logic bugs:
- `StagedCargoRecord::Usable()` at `logistics.h:800` checks `recoverable && reachable && unloadReloadFeasible`; `ReconcileStagedCargo` merge at `logistics.cpp:128–142` ORs these flags across same-key records at the same revision. In replay: record A `reachable=true`, record B `unloadReloadFeasible=true`, both unrecoverable individually → merged `usable=1`. Never splice feasibility across conflicting observations. Same revision+key conflicting facts must be uncertain/unusable until re-observed. Give records stable lot/location identity; do not `max(quantity)` across distinct lots blindly.
- Every evidence revision older than current save revision is marked stale (`logistics.cpp:116–119`). In SnowRunner the revision changes frequently; a user-confirmed staged pallet becomes stale after any save change with no producer to refresh it. Define explicit invalidation on map/location/cargo changes or user confirmation revisions that survive unrelated saves; test.
- `StageTargetActiveAtArrival` (`logistics.cpp:216–248`) returns true when `stageIndex <= activeObj->stageIndex`; an item staged for stage 0 while active stage is 1 gets marked `Deliver`. It also returns true for a non-empty unknown quest id when stage ≤ 0 and no level (replay: `arrival past=1 missing=1`). Must only return true when quest/stage exists and that specific outstanding need remains at the stop location; unknown or past-stage cargo is `unknown`/`stale`, not `Deliver`. `RecheckRouteStopArrivalFlags` should leave stage actions as staging unless exact match.

**Tests:** evidence producer contract in pure helpers; conflict merge; stale-on-unrelated-save and explicit invalidation; confirmed retrieval reduces a planned pickup in both modes; unavailable/unrecoverable never used; reserve across two groups; arrival exact-stage; unknown ID false/unknown; retrieved cargo never counted as delivered; packed cargo sync after retrieval.

### P1-4. Packing quality still fails and regressed some cases
Synthetic grid generated by `replay.cpp`: same-map H3 fixture with both `CargoWoodenPlanks` (a=1..6, 1 slot) and `CargoMetalPlanks` (b=1..6, 2 slots), capacity 2..8, auto flag 0/1; demand at North → Bridge for planks, North → Mill for beams. Exact lower bound for this simple structure: `max(ceil((a+2b)/cap), ceil(b/floor(cap/2)))`; it is achievable by filling with beams up to h per trip and filling remaining slots with unit planks.

`6d5bd5a` vs `bee6411` per auto setting (252 distinct cases; 504 rows because auto flag gives identical results in Haul):

| Metric | before | now |
|---|---:|---:|
| capacity/manifest failures | 63 | 17 |
| extra-run failures | 8 | 15 |
| capacity cases fixed / persistent / new | — | 52 / 11 / 6 |
| extra-run cases fixed / persistent / new | — | 5 / 3 / 12 |

Witnesses: cap 3, planks a=3, beams b=3 → minimum 3 mixed runs; current emits 4 (F1 3 planks, then three 1-beam+1-plank runs). Cap 6, a=4, b=4 → minimum 2; current emits 2 trips but route asks 10 slots. Root limitations: `kMaxOrdersPerTarget=4` (`1602–1630`) only tries base, slot-desc and two rotations; `lookaheadCandidateBudget=24` / 2 future runs (`2180–2300`); greedy choice by weighted score and only first secondary hub with up to 4 hubs (`1753–1888`); hard loop cap 96 (`2221`). Also `search` lacks a feasibility-proved baseline.

Do not add fixture-specific shortcuts. Build trip load patterns and search over trip multisets with hard state transitions. See solver section below.

### P2-1. Silent bounded-output truncation
Haul loop `for (int iter = 0; iter < 96; ++iter)` (`campaign_planner.cpp:2221`) stops planning at 96 trips with no status. A large demand (>96 runs) is silently omitted from `plan.trips` while totals may imply more. Replace with `while` plus explicit search budget and `coverageComplete`/`truncated` status; test 200 units at capacity 2. Mission loop has no explicit iteration bound but can lazily assume completion; handled in P0-2.

### P2-2. Performance/status are under-instrumented
The plan should expose nodes expanded, search milliseconds, budget cut-off, objective bound/basis, and optimality (`provenOptimal` or not). Keep `MapLogistics` cheap enough for existing benchmark (<250 ms average in test). Do not use unbounded exhaustive enumeration on full maps. Deterministic node budget beats wall-clock for tests; add optional wall-clock guard only for runtime. Avoid non-deterministic tie order from unordered maps; sort keys before enumerating.

## Target architecture (keep changes surgical)

Use existing structs where possible. Add internal, testable stages rather than another giant lambda in `PlanCampaignFromForecast`.

1. **Normalised planning state**
   - `CargoLedger`: carried packed/loose by cargo, confirmed staged lots by map/zone/cargo, finite stock per source zone, spawned needs, already delivered/visited facts. Reserve/release methods enforce nonnegative capacity.
   - `QuestState`: for each quest, current stage, remaining delivery counts, outstanding visits/actions, unlocking facts. Build from `SaveState` + `LevelInfo`; cloned for simulation. Live snapshots never mutate.
   - `RigModel`: effective capacity per trip, log capacity, trailer availability/position, overpack/trailer cost rules, manual budget override.

2. **Travel model**
   - Single function/cache returns `{costMeters, path, basis, feasible}` for a leg; uses road grid and exact cleared mask when present, straight line with `Estimate` otherwise. Cross-map includes gateway path costs. Connected tour cost includes start→first pickup and final drop→next pickup. All planning/objective/comparison uses this model.

3. **Trip builder and validator**
   - Input: start position, rig state, eligible demand groups, stocks/ledgers, constraints.
   - Output: a `TripProposal` with per-cargo quantities and source/destination, ordered stops, actions (Deliver/StageNearby/RetrieveAndPack), capacity trajectory, end position and cost basis.
   - A `ValidateTrip(proposal)` pure function asserts feasibility and computes delivered/advanced stage effects. It must not rely on the builder's own cumulative counters.

4. **Solver**
   - **Hard precedence** for Mission (prerequisites/tracked) and hard capacity/stock for both.
   - **Haul objective:** minimize number of runs needed to deliver the selected demand, then connected road travel, then total stops; no filler cargo just to fill slots. Do not trade fewer deliveries for fewer runs; unserved is explicit.
   - **Mission objective:** follow exact tracked/prerequisite chain; for optional jobs, include only if feasible within remaining capacity without delaying tracked chain, with objective stated and tested. If locked and HaulScope allows, staging is a planned future option, clearly tentative.
   - For each hub/target, enumerate feasible load patterns per trip (bounded branch-and-bound over commodity groups by slot cost; cap ≤16 makes patterns manageable), then beam/branch-and-bound across trip multiset. Use an admissible lower bound `ceil(remainingSlots / capacity)` and `ceil(beams / maxBeamsPerRun)` (generalised per group) to prune; memoise canonical state. Re-evaluate several next trips, not only two. Return the best complete plan or explicit partial/truncated status.
   - Keep an existing greedy fallback behind a budget only if required for performance; its plan must still pass validator. Record `searchBudgetHit` so caller knows not proven optimal.
   - Persist multi-stop secondary pickup choices in the search, not a hardcoded best-second-hub heuristic. Initially one source hub + optional second on-route pickup is enough if tested; code should allow N pattern transitions. Do not hardcode coordinate order, cargo IDs, fixture zone names.

5. **Projection**
   - Build visible `loadPlan` and `route.stops` from exactly the first non-complete proposal in both modes. No later separate auto-fill is allowed to mutate an authoritative campaign trip. If campaign is not authoritative (e.g. onboardHold or empty plan), existing quick-wins fallback must not combine with a campaign first trip.
   - Preserve existing non-campaign behaviour while touching guards. Tests for existing fixtures are the contract.

## Deliverables by phase (do in this order)

### Phase 0 — Reproduce and pin (no production edits)
1. Build Release in scratch, run CTest, run replay/gate; save stdout.
2. Record exact status and commit. Confirm expected current failure counts above.
3. Read `docs/AGENT_GUIDE.md` and previous handoff; note pre-existing changes.
4. Copy the replay fixture patterns into a small dedicated test source (or add tests to `test_horizon.cpp`), not into production. Prefer new `tools/test_planner_invariants.cpp` plus CMake registration so the 8,418-line test remains manageable. Keep fixture builders synthetic and deterministic; use real data strings only if needed for `strings.CargoSlots`.
**Done:** clean scratch build + all existing tests, and one failing new invariant test for P0-1 before any fix.

### Phase 1 — One feasible visible trip (P0-1, partial P0-3)
Files: `src/logistics/opportunities.cpp`, `src/logistics/route_optimizer.cpp`, `src/logistics/campaign_planner.cpp`, optional add fields in `src/logistics.h` (defaults preserve ABI/source init).
1. Write tests described in P0-1; initially fail.
2. Instrument with a temporary test only: log which function adds each item to final route and which loadPlan entries exist at each pipeline stage.
3. Make campaign projection authoritative and stop post-merge from adding cross-run cargo. Do not just clamp `peakSlots`; either omit disallowed additions or mark them for a subsequent trip, keeping cargo accounted.
4. Fix same-zone merging so two trips from the same hub are not collapsed into one over-capacity pickup. Preserve order/predecessor semantics.
5. Add mission first-trip projection path (P0-3) and tests reading `route.stops` + `loadPlan`, not just `campaign.trips`.
6. Run replay grid with `--packing`: **zero** `capacity`, `manifest`, `peak`, `forecast`, `supply_or_empty` flags. Extra runs allowed temporarily.
**Done:** test for six-slot case passes, two old fixtures still pass; route validator passes for every grid case; mission route check passes.

### Phase 2 — Exact mission state machine (P0-2, P2-1)
Files: `campaign_planner.cpp`, `logistics.h`/internal if extracting helpers; new tests.
1. Add failing cases: missing concrete, 1-of-3 concrete, 7 demand vs cap 4, completed visit, carried 1 bricks, staged bricks (pending Phase 3 can mark skipped initially), multi-type stage partial.
2. Extract mission simulation from per-stage inline lambda to a pure stage/trip state transition. Track partial progress across trips and do not insert finished/unlocks until all conditions exactly satisfied. Consume carried/staged before adding pickups. Skip completed visits/actions.
3. When acquisition is short, record a `shortfall` diagnostic and stop dependent unlock planning; still return no impossible downstream trip. When capacity restricts, split into multiple trips rather than plan > capacity. Gate on `HaulScope`? Mission mode must plan tracked/prereq regardless of haul scope but should not include optional locked cargo.
4. Add a global "complete deliveries vs visit/action vs stage advance" validator for plan trips (simulate in order).
5. Remove 96-run silent cutoff in Haul; add coverage status and a test with >96 runs.
**Done:** all four mission repros stop/no fake unlock where appropriate; exact complete case progresses; carried reduces pickup; grid still clean under `--packing`.

### Phase 3 — Honest, actually usable staged cargo (P1-3)
Files: `src/logistics.cpp`, `src/logistics.h`, `src/logistics/supply_index.cpp`, `tracked_solver.cpp`, `opportunities.cpp`, `campaign_planner.cpp`, `src/types.h`; tests.
1. Write failing tests for contradictory evidence merge, unknown/past-stage arrival, revision staling, confirmation contract.
2. Define one evidence ingestion API (pure, serializable) and make `ReconcileStagedCargo` reject conflicting facts: require each usable record's reachable+unloadReloadFeasible+recoverable all originate from the same confirmed/matching observation (or a consistent aggregate at same lot/revision); never OR those flags across conflicting lots. Stable lot identity or conservative max + uncertain.
3. Rework staleness: unrelated save revision changes must not drop user-confirmed usable evidence; explicit invalidation on map/location/cargo change or a verified contradiction. Document exact rule and test both.
4. Feed confirmed staged sources into Haul and Mission source ledgers; when a trip retrieves them, emit a RetrieveAndPack leg and reserve qty once. Do not credit as delivery. Update supply/hub filtering to permit confirmed staged cargo where retrieval is physically feasible. If no live writer (UI) exists in this session, implement the pure API and document the single future call site; do not fake evidence from `worldCargoPositions`.
5. Fix `StageTargetActiveAtArrival`: exact quest/stage + outstanding need + location; unknown/past/completed returns false/unknown, not Deliver. Add property tests around stage changes within a live route. Do not invalidate locked plan unless real failure.
**Done:** replay `contradiction usable=0`, `arrival past=0 missing=0`; confirmed staged case in campaign reduces pickup; existing non-staged tests green.

### Phase 4 — Optimise trip packing with a real state search (P1-4, P2-2)
Files: `campaign_planner.cpp` (split helpers into new file if needed; keep CMake sources in sync), `logistics.h`, `tools/test_horizon.cpp` or new invariant test.
1. Start from passing phases 1–3. Add grid acceptance test (252 cases) or direct equivalent C++ property. Use the formula only as test oracle for the deliberately simple same-source two-commodity fixture; don't embed formula in production.
2. Implement feasible load-pattern generation per `(hub, destination, targetMap, log/normal)` using remaining groups/stock/rig. Each pattern is a vector of counts within capacity and not exceeding remaining demand; include mixed patterns. For logs keep compatibility rules and slot semantics.
3. Replace single next-trip greedy choice with bounded beam/best-first over states; state key includes remaining demand/stock and end position, and for missions stage/quest state. Objective comparator: hard feasibility + complete coverage, then trip count, then connected travel cost, then fewer pickups/stops. For mission compare tracked progression first, then optional work only when non-delaying.
4. Keep a deterministic node budget (e.g. expose config constant; measure before choosing), and if exhausted return best valid plan + `truncated` flag. No hardcoded 96 trip cap. Benchmark with H3 and real map jobs under 250 ms avg; record nodes.
5. Expand second-pickup selection to evaluate actual extra distance and slot fill jointly (existing bestSecond maximizes addedCap then legDistance). At minimum test that a nearby second source is chosen when it lowers trip count/travel; don't let it add gain that forces more stops/detour. If scope cannot finish N-hub patterns, return honest status and keep tested 2-pickup behaviour.
**Done:** gate strict exit 0 for all 252×2 rows: no capacity/manifest/peak/forecast/supply flags AND no `extra_run`; `3/3/3` uses 3 trips; `6/4/3` no longer over-capacity; before/after comparator shows no regressions. Existing lanes and benchmarks pass.

### Phase 5 — Road-aware cost everywhere (P1-1)
Files: `campaign_planner.cpp`, `route_optimizer.cpp`, `logistics.h`, tests; possibly `road_graph` only if cache API lacks mask in key.
1. Add failing test on real Pedro fixture comparing visible `route.totalMeters`/stop distances to direct `FindPathWithClearedMask` for each leg using identical current save/cleared mask; include blocked bridge / partially repaired bridge.
2. Stop `OptimizeRoutePlan`/bulk merge from overwriting road costs with straight `Dist2D`. Recompute a leg only when its predecessor changes, via one `TravelCost` helper with map, endpoints, cleared mask, respectRoadblock, and cost basis. Cache key includes all.
3. Unify mission estimate (`Dist2D` in campaign planner 2748–2767) and Haul `legMeters`. If no road path or budget exhausted, return straight only with explicit `estimate` basis; never mark `roadRouted` true falsely. Add status to plan so callers know basis.
4. Make `roadLegQueryBudget` large enough or evict/recompute rather than arbitrary 16 causing silent degradation; if a budget remains, expose `roadBudgetExhausted`.
5. Test connected itinerary: sum all trip leg costs from actual start position, including gap from prior trip end to next pickup (already fixed in campaign but verify projection).
**Done:** real Pedro fixture emitted route matches direct road replay within tolerance for retained stops; no straight overwrite; blocked bridge detour test; grid still passes (cost changes can alter tie-breaks but invariants stay).

### Phase 6 — Constraints and campaign integration (P1-2, remaining P0-3)
Files: `campaign_planner.cpp`, `opportunities.cpp`, `logistics.h`, tests.
1. Add tests for exact/wildcard exclusions, selections, hub override, slot manual/unlimited, overpack, pinned tracked, visited keys. Start failing.
2. Make `PlanCampaignFromForecast` consume a constraints view (excluded keys, selected keys, override/hub, rig) at group/candidate eligibility. Pinned jobs must survive auto-fill and still fit capacity; split them across trips if needed. Exclusions must not come back in `RefineAndSelectQuickWins` or other fillers.
3. Resolve `autoBundle` semantics explicitly: Haul auto-fill should add jobs only when they fit the current authoritative trip and obey exclusions/budget; don't bypass `haulsAutoFill` just because mode is Haul if user disabled auto. Add a test for autoBundle=false vs true so both have defined outcomes.
4. Ensure mission and haul adapters both expose rest-of-itinerary with tentative flags; update API docs in `logistics.h`/README. No UI files.
5. Run complete existing CTest (locks, pins, slot tests, invariant suite) and audit changed behaviours.

### Phase 7 — Scale, determinism, final verification
1. Add randomized small-problem oracle test: generate 2–4 cargo types, capacities 1–8, finite/unlimited stock, 2–3 destinations, multiple prerequisite stages; independent brute-force enumerator (small n) compares minimal trip count and checks all invariants. Skip or bound size. Include one captured seed corpus.
2. Add stress tests at 100+ trips, 20+ cargo groups, many hubs; assert budget status and no silent truncation; measure runtime. Keep tests deterministic.
3. Run strict gate, all CTest, replay baseline after; inspect diff for accidental changes outside logistics/tests. Ensure no `dist/` or `src/ui` touched.
4. Final report to user: which findings fixed with before/after counts, which remain (especially in-game verification limits), and next logical scope (UI surface only after logic).

## Files and ownership

- `src/logistics/campaign_planner.cpp` (main): mission simulator, packing search, source/hub eligibility, projection. Break helpers out if it exceeds comprehension; update CMake.
- `src/logistics/opportunities.cpp`: autoBundle/refine order, constraint propagation, staged source bypass.
- `src/logistics/route_optimizer.cpp`: final merge, road cost overwrite, stop validation.
- `src/logistics/supply_index.cpp`, `tracked_solver.cpp`: staged reservation/retrieval and source accounting.
- `src/logistics/internal.h`: context/state helpers; `src/logistics.h`: public `LoadPlan`/`RouteStop`/campaign result fields; `src/types.h`: evidence metadata only if necessary.
- Tests: `tools/test_horizon.cpp` or new `tools/test_planner_invariants.cpp` registered in `CMakeLists.txt`; avoid moving test-only fixture APIs into production.
- Do not edit: `src/ui/*`, `web/*`, `dist/*`, installed ASI/DLLs.

## Test design requirements

- Assertions must check **derived replay state**, not only planner-owned aggregates: replay pickups/drops per cargo and slots, track peak, verify nonnegative, inventory totals, visited flags, stage completion. `replay.cpp` already models signed counts; copy that idea. Do not trust `route.peakSlots` alone because it can disagree with items (observed).
- Snapshot the fixed existing regression fixtures in tests so old good cases persist; add the grid and mission repros.
- New regression names should encode bug:
  - `route_projection.never_exceeds_capacity_when_overpack_disabled`
  - `route_projection.second_trip_not_merged_into_first`
  - `mission.partial_supply_does_not_unlock`
  - `mission.missing_supply_blocks_dependents`
  - `mission.completed_visit_not_replanned`
  - `mission.carried_cargo_consumed_once`
  - `staging.contradictory_evidence_is_unknown`
  - `staging.confirmed_cargo_reduces_pickup_in_campaign`
  - `arrival.unknown_or_past_stage_never_deliver`
  - `packing.grid_matches_minimum_runs`
  - `distance.road_cost_survives_bulk_merge`
  - `constraints.excluded_keys_survive_campaign`
- Expected test run:
```bash
ctest --test-dir "$AUD/build" --output-on-failure   # all suites
bash "$E/replay.sh" "$AUD/build" > "$AUD/after.txt"
python3 "$E/gate.py" "$AUD/after.txt" "$AUD/after.csv"  # must be 0, no flags
```
- If splitting tests, register `sr_add_host_test(test_planner_invariants tools/test_planner_invariants.cpp)` and `add_test(NAME test_planner_invariants COMMAND test_planner_invariants ...)`; keep `-UNDEBUG` behavior as defined in CMake.

## Acceptance criteria for the session

1. No source files outside logistics/tests changed (unless adding CMake test target); all pre-existing staged UI/dist files untouched.
2. 9/9 existing CTest suites still pass, plus new invariants. Use a fresh clean scratch build.
3. Strict `gate.py` exits 0: all 252 grid cases have zero capacity/manifest/peak/forecast/supply flags and zero extra-run errors for both auto flags.
4. The previous audit's three examples remain improved: 3-slot 2+2 → 2 trips; 2 warehouses 6 slots → 1 trip 420 m connected; no `+1 unpacked` route mismatch.
5. Mission repro cases produce honest plan/no fake unlock, exact stage state; carried/staged cargo used once; completed visit omitted.
6. Real Pedro Bay road distance validation matches direct road graph on identical state; no estimate labelled as road.
7. Campaign honours exact/wildcard exclusions, pins/selections, hub override, slot budget and overpack. Locked plan suite remains green.
8. Benchmark under existing threshold (H3 <250 ms average in test) and stress/status tests pass; truncated/unserved never silent.
9. Report before/after counts, source diff summary, open issues, and explicit caveats: no live game validation, no UI integration, no deploy artifacts changed.

## Decisions / open questions (resolve in code comments + tests, do not block Phase 1–2)

- **Game feasibility unknown without live test:** whether SnowRunner accepts loose cargo at a future drop zone and allows later retrieval. Logic may plan it only with confirmed evidence and must label it tentative; do not assume physics from map data. No UI capture in this session.
- **Scope semantics:** Mission should progress tracked objective even if HaulScope is Open-only; plan definition should state this. Optional jobs in Mission should be tie-break/limited, not displace tracked prerequisites.
- **Optimality claim:** only claim optimality on simple closed-form/bruteforce fixtures or when the search proves it; for heuristics return `provenOptimal=false` and bounds/status.
- **Source of truth for UI:** future board/HUD reads the new `MapLogistics` trip output without changing logic. Do not let UI auto-fill alter final planning invariants.

## Suggested first commit boundary

Commit only Phase 1 + its tests (and, if coupled, the minimal mission projection adapter) with message like `fix(logistics): keep first-trip route feasible and align mission projection`. Do not fold the whole optimiser into one change. Then commit Phase 2 independently. Tag each phase in the handoff comment with failing test names and the exact replay/gate command output.

*Prepared from reproducible synthetic and real-fixture runs at `6d5bd5a`. Source file line numbers are from that commit; re-check if the working tree changes before editing.*