# SnowRunner QoL — implementation brief

Work in the native C++ HUD and logistics core, not the React inspector. Read `docs/AGENT_GUIDE.md`. Preserve local edits, locks, pins, exclusions, manual hub/slot choices and Alt+K. Do not install or overwrite ASI/DLLs. Do one numbered step per change. Start with **1 only**, then show test output.

**Goal:** Give a useful full itinerary, not just a full truck. Same feasibility rules, two objectives:
- **Mission:** finish the tracked objective first, including prerequisites. If untracked, prefer chains that complete jobs or unlock useful routes/supply. Add jobs only when they fit without materially delaying the target.
- **Haul:** for the same reachable demand, minimize runs, then travel time including empty legs. Prefer useful deliveries over spare-slot filler. Staging is not delivery. `HaulScope`: 1 open, 0 open + future, 2 also locked.

### 1. Fix packing and distance first
In `src/logistics/campaign_planner.cpp` around 1477–1590 and 1749–1905, compare several load combinations per hub, not just the first fit. Keep the existing greedy option. Simulate the next two runs as well as the current one; debit finite stock and remaining demand once, carry the previous end position forward. Charge every leg once, including return to pickup. Use road costs when available, labeled estimates otherwise; never subtract coordinates across maps. Bound search, retain a fast fallback. Check the chosen first load matches `loadPlan`, `route.stops` and the board after merging in `route_optimizer.cpp:2548+`.

**Test first:** extend `tools/test_horizon.cpp` fixture 38d. Three slots, two 1-slot planks and two 2-slot beams, same source, two destinations. Expect two mixed runs, not three. No duplicate cargo or overpacking. A connected straight-line replay of the proposed order is ~992 m. Do not hardcode distances or cargo IDs.

### 2. Make staging honest
Gate `opportunities.cpp:2792–2868` by haul scope when hauling, including onboard suggestions. Carry stage/lock flags through `logistics.h:RouteStopItem`, `campaign_planner.cpp:2321+`, merges and HUD. Label each item **Deliver**, **Stage nearby**, or **Retrieve & pack**. Recheck unlocks at arrival. Never credit staged cargo as delivered, assume an inactive zone accepts it, or assume a loose pallet is recoverable. Require a reachable spot and a feasible unload/reload method. Reconcile observed or user-confirmed stock by map, location, cargo and quantity; reserve once, invalidate stale evidence. Show uncertain matches for confirmation. Test locked → staged → unlocked → retrieved → delivered, missing cargo, and mixed stops.

### 3. Extend the itinerary
Mission: reuse `campaign.unlockSteps` and simulate stage completion and newly accessible sources; include acceptance, visits, crafting and gateways. Haul: keep one-hub default; offer an optional en-route second pickup. Test six slots: North planks → South beams → Bridge → Mill, one run, ~420 m. Validate capacity at every leg, rig/log compatibility and available stock. Keep later stops tentative; replan on actual cargo, stage or map changes. Benchmark against baseline.

### 4. HUD
Driving: one destination + distance + action; nearby danger takes priority. Separate packed units, loose units and known slot capacity; unknown = “?”. Parked: show ordered stops, added detour, slots, jobs finished vs advanced and remaining cargo. Keep full catalogue secondary. See `sketches/001-road-focus/index.html`. Run native snapshot and host tests; report what remains unverified in game.
