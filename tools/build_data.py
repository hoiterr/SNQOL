#!/usr/bin/env python3
"""Build the SNQOL QoL dataset from maprunner.info and the installed game.

Outputs (relative to the project root):
  data/levels/<level_id>.json   map bounds, zones, tasks/contests
  data/contracts/<region>.json  contracts for the region
  data/maps/<level_id>.png      map image at 1 px per world metre
  data/index.json               generated summary

The maprunner bundle's own transform is used verbatim:
    i = x + mapX/2
    a = z + mapZ/2
    pixel = (pointsX*i/mapX, pointsZ*a/mapZ)
so world coordinates are centred on the map, +x right, +z down the image.

Downloads are cached under tools/cache and are not part of the mod.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import math
import os
import re
import struct
import sys
import time
import urllib.error
import urllib.request
import zlib
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
CACHE = ROOT / "tools" / "cache"
DATA = ROOT / "data"
BASE = "https://cdn2.maprunner.info"
VER = "20.3.0"
HEADERS = {
    "Referer": "https://3d.maprunner.info/",
    "User-Agent": "Mozilla/5.0 (X11; Linux x86_64) SNQOL-QoL-data/1.0",
}
XOR_KEY = b"UI_TUNING_RELIANT_NAME"

TYPE_MAP = {
    "ZonePropertyCargoLoading": "pickup",
    "ZonePropertyManualLoading": "pickup_manual",
    "ZonePropertyUnloadingCargo": "dropoff",
    "ZonePropertyObjectiveZoneToVisit": "objective",
    "ZonePropertyMiniObjectiveCargo": "objective_cargo",
    "ZonePropertyGarageEntrance": "garage",
    "ZonePropertyGarageExit": "garage_exit",
    "ZonePropertyFuelStation": "fuel",
    "ZonePropertyTrailerAttach": "trailer",
    "ZonePropertyWatchpoint": "watchpoint",
    "ZonePropertyGateway": "gateway",
    "ZonePropertyGatewayOut": "gateway_out",
    "ZonePropertyGatewayOutWinch": "gateway_winch",
    "ZonePropertyUpgradesGiver": "upgrade",
    "ZonePropertyRecovery": "recovery",
    "ZonePropertyDeploy": "deploy",
    "ZonePropertyBaseBuilding": "base",
    "ZonePropertyStorehouseCraft": "storehouse",
    "ZonePropertyResupplyRepairParts": "repair_parts",
    "ZonePropertyAutoRefuel": "refuel",
    "ZonePropertyAutoRepairAndRestore": "repair",
    "ZonePropertyWaterStation": "water",
    "ZonePropertyLivingArea": "living",
    "ZonePropertyFarmingArea": "farming",
    "ZonePropertyMinigame": "minigame",
    "ZonePropertyEnergy": "energy",
    "ZonePropertyHiddenHint": "hint",
    "ZonePropertyCoopTaskGiver": "coop_giver",
    "ZonePropertyInventoryStorage": "storage",
    "ZonePropertyInventoryModelBreakageQuest": "breakage",
}


def log(*a):
    print(*a, flush=True)


def fetch(url: str, dest: Path, retries: int = 4) -> bool:
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.exists() and dest.stat().st_size > 0:
        return True
    tmp = dest.with_suffix(dest.suffix + ".part")
    for attempt in range(1, retries + 1):
        try:
            req = urllib.request.Request(url, headers=HEADERS)
            with urllib.request.urlopen(req, timeout=90) as r:
                data = r.read()
            if not data:
                raise RuntimeError("empty response")
            tmp.write_bytes(data)
            tmp.replace(dest)
            return True
        except urllib.error.HTTPError as e:
            if e.code == 404:
                return False
            log(f"  HTTP {e.code} {url} (attempt {attempt})")
        except Exception as e:  # noqa: BLE001
            log(f"  {type(e).__name__}: {e} (attempt {attempt})")
        time.sleep(1.5 * attempt)
    return False


def split_gid(gid: str, default_level: str = "") -> tuple[str, str]:
    if "||" in gid:
        m, z = gid.split("||", 1)
        return m.strip(), z.strip()
    return default_level, gid.strip()


def split_zone(gid: str) -> str:
    return gid.split("||")[-1].strip()


CARGO_UI_KEYS = {
    "CargoBA20": "UI_CARGO_BA20_NAME",
    "CargoBA20Add": "UI_CARGO_BA20_NAME",
    "CargoBags": "UI_CARGO_BAGS_NAME",
    "CargoBags2": "UI_CARGO_BAGS_2_NAME",
    "CargoBarrels": "UI_CARGO_BARRELS_NAME",
    "CargoBarrelsChemicals": "UI_CARGO_BARRELS_CHEMICALS_NAME",
    "CargoBarrelsOil": "UI_CARGO_BARRELS_OIL_NAME",
    "CargoBigDrill": "UI_CARGO_BIG_DRILL_NAME",
    "CargoBigbar": "UI_CARGO_BIGBAR_NAME",
    "CargoBoiler": "UI_CARGO_BOILER_NAME",
    "CargoBricks": "UI_CARGO_BRICKS_NAME",
    "CargoBuildingLifePod": "UI_CARGO_BUILDING_LIFE_POD_NAME",
    "CargoCableCar": "UI_CARGO_CABLE_CAR_NAME",
    "CargoCableCar1": "UI_CARGO_CABLE_CAR_NAME",
    "CargoCableReel": "UI_CARGO_CABLE_REEL_NAME",
    "CargoCellulose": "UI_CARGO_CELLULOSE_NAME",
    "CargoChiller": "UI_CARGO_CHILLER_NAME",
    "CargoConcreteBlocks": "UI_CARGO_BLOCKS_NAME",
    "CargoConcreteSlab": "UI_CARGO_CONCRETE_SLAB_NAME",
    "CargoConsumableFuel": "UI_CARGO_CONSUMABLE_FUEL_NAME",
    "CargoConsumableRepairs": "UI_CARGO_CONSUMABLE_REPAIRS_NAME",
    "CargoContainerLarge": "UI_CARGO_CONTAINER_LARGE_NAME",
    "CargoContainerLargeDrilling": "UI_CARGO_CONTAINER_LARGE_DRILLING_NAME",
    "CargoContainerSmall": "UI_CARGO_CONTAINER_SMALL_NAME",
    "CargoContainerSmallSpecial": "UI_CARGO_CONTAINER_SMALL_SPECIAL_NAME",
    "CargoCrateLarge": "UI_CARGO_CRATE_LARGE_NAME",
    "CargoFertilizer": "UI_CARGO_FERTILIZER_NAME",
    "CargoForcklift": "UI_CARGO_FORKLIFT_NAME",
    "CargoForkliftCaravanContainer2": "UI_CARGO_FORKLIFT_CARAVAN_CONTAINER_2_NAME",
    "CargoGold": "UI_CARGO_GOLD_NAME",
    "CargoIronRoad": "UI_CARGO_IRON_ROAD_NAME",
    "CargoLogsLong": "UI_CARGO_LOGS_LONG_NAME",
    "CargoLogsMedium": "UI_CARGO_LOGS_MEDIUM_NAME",
    "CargoLogsMedium_Burnt": "UI_CARGO_LOGS_MEDIUM_BURNT_NAME",
    "CargoLogsShort": "UI_CARGO_LOGS_SHORT_NAME",
    "CargoMetalJunk": "UI_CARGO_METAL_JUNK_NAME",
    "CargoMetalJunkOpen": "UI_CARGO_METAL_JUNK_OPEN_NAME",
    "CargoMetalPlanks": "UI_CARGO_METAL_PLANKS_NAME",
    "CargoMetalRoll": "UI_CARGO_METAL_ROLL_NAME",
    "CargoMinecart": "UI_CARGO_MINECART_NAME",
    "CargoNPPPump": "UI_CARGO_NPP_PUMP_NAME",
    "CargoPipeLarge": "UI_CARGO_PIPE_LARGE_NAME",
    "CargoPipesMedium": "UI_CARGO_PIPES_MEDIUM_NAME",
    "CargoPipesSmall": "UI_CARGO_PIPES_SMALL_NAME",
    "CargoPlane": "UI_CARGO_PLANE_NAME",
    "CargoPotato": "UI_CARGO_POTATO_NAME",
    "CargoPotatoGmo": "UI_CARGO_POTATO_GMO_NAME",
    "CargoPotatoUS": "UI_CARGO_POTATO_NAME",
    "CargoRadioactive": "UI_CARGO_RADIOACTIVE_NAME",
    "CargoRailway": "UI_CARGO_RAILWAY_NAME",
    "CargoReeferContainer": "UI_CARGO_REEFER_CONTAINER_NAME",
    "CargoRocketEngine": "UI_CARGO_ROCKET_ENGINE_NAME",
    "CargoRocketPart1": "UI_CARGO_ROCKET_PART_1_NAME",
    "CargoRocketPart2": "UI_CARGO_ROCKET_PART_2_NAME",
    "CargoSensoryBuoy": "UI_CARGO_SENSORY_BUOY_NAME",
    "CargoSensoryBuoyAdd2": "UI_CARGO_SENSORY_BUOY_NAME",
    "CargoSensoryBuoyAdd3": "UI_CARGO_SENSORY_BUOY_NAME",
    "CargoSensoryBuoyAdd4": "UI_CARGO_SENSORY_BUOY_NAME",
    "CargoSequoia": "UI_CARGO_SEQUOIA_NAME",
    "CargoServiceSpareParts": "UI_CARGO_SERVICE_SPARE_PARTS_NAME",
    "CargoServiceSparePartsSpecial": "UI_CARGO_SERVICE_SPARE_PARTS_SPECIAL_NAME",
    "CargoServiceSparePartsTown": "UI_CARGO_SERVICE_SPARE_PARTS_TOWN_NAME",
    "CargoSilver": "UI_CARGO_SILVER_NAME",
    "CargoSolarPanel": "UI_CARGO_SOLAR_PANEL_NAME",
    "CargoSoyabean": "UI_CARGO_SOYABEAN_NAME",
    "CargoStack": "UI_CARGO_STACK_NAME",
    "CargoStoneBlock": "UI_CARGO_STONE_BLOCK_NAME",
    "CargoTelescope": "UI_CARGO_TELESCOPE_NAME",
    "CargoTetrapod": "UI_CARGO_TETRAPOD_NAME",
    "CargoTransformer": "UI_CARGO_TRANSFORMER_NAME",
    "CargoTrash": "UI_CARGO_TRASH_NAME",
    "CargoVehiclesSpareParts": "UI_CARGO_VEHICLES_SPARE_PARTS_NAME",
    "CargoWater": "UI_CARGO_WATER_NAME",
    "CargoWaterPipe": "UI_CARGO_WATER_PIPE_NAME",
    "CargoWing1": "UI_CARGO_WING_1_NAME",
    "CargoWing2": "UI_CARGO_WING_2_NAME",
    "CargoWoodenPlanks": "UI_CARGO_WOODEN_PLANKS_NAME",
    "CargoWoodenPlanks2": "UI_CARGO_WOODEN_PLANKS_MEDIUM_NAME",
    "CargoWoodenPlanks4": "UI_CARGO_WOODEN_PLANKS_LONG_NAME",
}

CARGO_ENGLISH_FALLBACK = {
    "CargoBA20": "BA-20 armored car",
    "CargoBA20Add": "BA-20 armored car",
    "CargoBags": "Cement",
    "CargoBags2": "Packaged Sand",
    "CargoBarrels": "Fuel",
    "CargoBarrelsChemicals": "Chemical Barrels",
    "CargoBarrelsOil": "Oil Barrels",
    "CargoBigDrill": "Oil Rig Drill",
    "CargoBigbar": "Cistern",
    "CargoBoiler": "Industrial boiler",
    "CargoBricks": "Bricks",
    "CargoBuildingLifePod": "Rescue Shelter",
    "CargoCableCar": "Cable Car",
    "CargoCableCar1": "Cable Car",
    "CargoCableReel": "Cable Drum",
    "CargoCellulose": "Cellulose",
    "CargoChiller": "Industrial Chiller",
    "CargoConcreteBlocks": "Concrete Blocks",
    "CargoConcreteSlab": "Concrete Slab",
    "CargoConsumableFuel": "Fuel",
    "CargoConsumableRepairs": "Repair Parts",
    "CargoContainerLarge": "Oversized Cargo",
    "CargoContainerLargeDrilling": "Drilling Equipment",
    "CargoContainerSmall": "Cargo Container",
    "CargoContainerSmallSpecial": "Special Cargo",
    "CargoCrateLarge": "Consumables",
    "CargoFertilizer": "Fertilizer",
    "CargoForcklift": "Extended Crew Cabin",
    "CargoForkliftCaravanContainer2": "Cabin",
    "CargoGold": "Gold",
    "CargoIronRoad": "Rails",
    "CargoLogsLong": "Long Logs",
    "CargoLogsMedium": "Medium Logs",
    "CargoLogsMedium_Burnt": "Burnt logs",
    "CargoLogsShort": "Short Logs",
    "CargoMetalJunk": "Filled Container",
    "CargoMetalJunkOpen": "Empty Container",
    "CargoMetalPlanks": "Metal Beams",
    "CargoMetalRoll": "Metal Rolls",
    "CargoMinecart": "Mine Cart",
    "CargoNPPPump": "Multistage Pump",
    "CargoPipeLarge": "Large Pipe",
    "CargoPipesMedium": "Medium Pipes",
    "CargoPipesSmall": "Small Pipes",
    "CargoPlane": "Part of the airplane fuselage",
    "CargoPotato": "Potatoes",
    "CargoPotatoGmo": "Potato Samples",
    "CargoPotatoUS": "Potatoes",
    "CargoRadioactive": "Secure Container",
    "CargoRailway": "Rail Section",
    "CargoReeferContainer": "Freezer",
    "CargoRocketEngine": "Engine Assembly",
    "CargoRocketPart1": "Stage 3 Fuel Tank",
    "CargoRocketPart2": "Stage 2 Fuel Tank",
    "CargoSensoryBuoy": "Data Buoy",
    "CargoSensoryBuoyAdd2": "Data Buoy",
    "CargoSensoryBuoyAdd3": "Data Buoy",
    "CargoSensoryBuoyAdd4": "Data Buoy",
    "CargoSequoia": "Sequoia",
    "CargoServiceSpareParts": "Service Spare Parts",
    "CargoServiceSparePartsSpecial": "Drilling Spare Parts",
    "CargoServiceSparePartsTown": "Consumables for the Town",
    "CargoSilver": "Silver",
    "CargoSolarPanel": "Solar Panels",
    "CargoSoyabean": "Soybeans",
    "CargoStack": "Hay Bale",
    "CargoStoneBlock": "Slate Blocks",
    "CargoTelescope": "Telescope Lens",
    "CargoTetrapod": "Tetrapod",
    "CargoTransformer": "Transformer",
    "CargoTrash": "Garbage",
    "CargoVehiclesSpareParts": "Vehicle Spare Parts",
    "CargoWater": "Water",
    "CargoWaterPipe": "Water Pipe",
    "CargoWing1": "Wing fragments with the engine",
    "CargoWing2": "Piece of the airplane wing",
    "CargoWoodenPlanks": "Wooden Planks",
    "CargoWoodenPlanks2": "Medium Planks",
    "CargoWoodenPlanks4": "Long Planks",
}

CARGO_SLOTS = {
    "CargoBA20": 2,
    "CargoBA20Add": 2,
    "CargoBags": 1,
    "CargoBags2": 1,
    "CargoBarrels": 1,
    "CargoBarrelsChemicals": 1,
    "CargoBarrelsMasut": 1,
    "CargoBarrelsOil": 1,
    "CargoBigDrill": 5,
    "CargoBigbar": 5,
    "CargoBoiler": 5,
    "CargoBricks": 1,
    "CargoBuildingLifePod": 4,
    "CargoCableCar": 2,
    "CargoCableCar1": 2,
    "CargoCableReel": 1,
    "CargoCellulose": 1,
    "CargoChiller": 6,
    "CargoConcreteBlocks": 1,
    "CargoConcreteSlab": 2,
    "CargoConsumableFuel": 1,
    "CargoConsumableRepairs": 1,
    "CargoContainerLarge": 4,
    "CargoContainerLargeDrilling": 4,
    "CargoContainerSmall": 2,
    "CargoContainerSmallSpecial": 2,
    "CargoCrateLarge": 1,
    "CargoFertilizer": 1,
    "CargoForcklift": 4,
    "CargoForkliftCaravanContainer2": 2,
    "CargoGold": 1,
    "CargoIronRoad": 4,
    "CargoLogsLong": -1,
    "CargoLogsMedium": -1,
    "CargoLogsMedium_Burnt": -1,
    "CargoLogsShort": -1,
    "CargoMetalJunk": 2,
    "CargoMetalJunkOpen": 2,
    "CargoMetalPlanks": 2,
    "CargoMetalRoll": 1,
    "CargoMinecart": 2,
    "CargoNPPPump": 2,
    "CargoPipeLarge": 4,
    "CargoPipesMedium": 2,
    "CargoPipesSmall": 2,
    "CargoPlane": 5,
    "CargoPotato": 1,
    "CargoPotatoGmo": 1,
    "CargoPotatoUS": 1,
    "CargoRadioactive": 1,
    "CargoRailway": 5,
    "CargoReeferContainer": 2,
    "CargoRocketEngine": 1,
    "CargoRocketPart1": 3,
    "CargoRocketPart2": 3,
    "CargoSensoryBuoy": 2,
    "CargoSensoryBuoyAdd2": 2,
    "CargoSensoryBuoyAdd3": 2,
    "CargoSensoryBuoyAdd4": 2,
    "CargoSequoia": 5,
    "CargoServiceSpareParts": 1,
    "CargoServiceSparePartsSpecial": 1,
    "CargoServiceSparePartsTown": 1,
    "CargoSilver": 1,
    "CargoSolarPanel": 1,
    "CargoSoyabean": 1,
    "CargoStack": 1,
    "CargoStoneBlock": 2,
    "CargoTelescope": 5,
    "CargoTetrapod": 1,
    "CargoTransformer": 3,
    "CargoTrash": 2,
    "CargoVehiclesSpareParts": 1,
    "CargoWater": 1,
    "CargoWaterPipe": 3,
    "CargoWing1": 5,
    "CargoWing2": 4,
    "CargoWoodenPlanks": 1,
    "CargoWoodenPlanks2": 2,
    "CargoWoodenPlanks4": 4,
}


def extract_loads_crafts(props: dict) -> tuple[list[dict], list[dict]]:
    loads = []
    cl = props.get("ZonePropertyCargoLoading") or {}
    if isinstance(cl, dict):
        for cs in cl.get("cargosSettings") or []:
            if not isinstance(cs, dict) or not cs.get("name"):
                continue
            cnt = cs.get("count")
            loads.append(
                {
                    "c": str(cs["name"]),
                    "n": int(cnt) if cnt is not None else -1,
                }
            )

    crafts = []
    sc = props.get("ZonePropertyStorehouseCraft") or {}
    if isinstance(sc, dict):
        for cs in sc.get("craftSettings") or []:
            if not isinstance(cs, dict) or not cs.get("name"):
                continue
            ins = []
            for comp in cs.get("cargoComponents") or []:
                if isinstance(comp, dict) and comp.get("name"):
                    cn = comp.get("count")
                    ins.append({"c": str(comp["name"]), "n": int(cn) if cn is not None else 1})
            out_n = cs.get("craftCount")
            crafts.append(
                {
                    "out": str(cs["name"]),
                    "n": int(out_n) if out_n is not None else 1,
                    "in": ins,
                }
            )
    return loads, crafts


def classify_unlock_kind(props: dict) -> str:
    if "ZonePropertyGarageEntrance" in props or "ZonePropertyRecovery" in props:
        return "garage"
    if "ZonePropertyGateway" in props:
        return "gateway"
    if "ZonePropertyCargoLoading" in props:
        return "cargo"
    if "ZonePropertyStorehouseCraft" in props:
        return "craft"
    if "ZonePropertyFuelStation" in props or "ZonePropertyAutoRefuel" in props:
        return "fuel"
    if "ZonePropertyAutoRepairAndRestore" in props or "ZonePropertyResupplyRepairParts" in props:
        return "repair"
    if "ZonePropertyTrailerAttach" in props:
        return "trailer"
    if "ZonePropertyWaterStation" in props:
        return "water"
    return ""


def classify_infra_tag(qid: str, q: dict, unlocks: list[dict]) -> str:
    kinds = {u.get("kind") or "" for u in unlocks}
    if "garage" in kinds:
        return "UNLOCKS GARAGE"
    if "gateway" in kinds:
        return "UNLOCKS GATEWAY"
    if "cargo" in kinds or "craft" in kinds:
        return "UNLOCKS SUPPLY"
    if "fuel" in kinds:
        return "UNLOCKS FUEL"
    if "repair" in kinds:
        return "UNLOCKS HUB"
    m = q.get("model")
    mtag = str(m.get("modelTag") or "").lower() if isinstance(m, dict) else ""
    text = f"{mtag} {qid.lower()}"
    if "bridge" in text or "brid_" in text:
        return "BRIDGE"
    for kw in (
        "landslide",
        "block",
        "blokage",
        "power_line",
        "powerline",
        "pipeline",
        "pole",
        "debris",
        "broken_gate",
        "road_block",
    ):
        if kw in text:
            return "ROADBLOCK"
    if re.search(r"rock(?!et)", text):
        return "ROADBLOCK"
    return ""


def walk_zones(obj, out: set[str]) -> None:
    if isinstance(obj, dict):
        for k, v in obj.items():
            if k == "globalZoneId" and isinstance(v, str):
                out.add(split_zone(v))
            elif k == "zones" and isinstance(v, list):
                for x in v:
                    if isinstance(x, str):
                        out.add(split_zone(x))
                    else:
                        walk_zones(x, out)
            else:
                walk_zones(v, out)
    elif isinstance(obj, list):
        for x in obj:
            walk_zones(x, out)


def quest_summary(qid: str, q: dict, kind: str, default_level: str = "") -> dict:
    stages = []
    for st in q.get("stages", []) or []:
        if not isinstance(st, dict):
            continue
        zs: set[str] = set()
        walk_zones(st, zs)

        deliveries = []
        acts = st.get("actions") or {}
        if isinstance(acts, dict):
            for zf in acts.get("zoneToFill") or []:
                if not isinstance(zf, dict):
                    continue
                gid = (zf.get("globalZoneId") or {}).get("globalZoneId") or ""
                m, zn = split_gid(gid, default_level)
                if not zn:
                    continue
                cg = zf.get("cargo")
                if isinstance(cg, dict) and cg.get("name"):
                    cnt = cg.get("count")
                    deliveries.append(
                        {
                            "m": m,
                            "z": zn,
                            "c": str(cg["name"]),
                            "n": int(cnt) if cnt is not None else 1,
                        }
                    )
                else:
                    cargos_dict = zf.get("cargos")
                    if isinstance(cargos_dict, dict) and len(cargos_dict) > 0:
                        for cname, cv in cargos_dict.items():
                            if not cname:
                                continue
                            cnt = cv.get("count") if isinstance(cv, dict) else 1
                            deliveries.append(
                                {
                                    "m": m,
                                    "z": zn,
                                    "c": str(cname),
                                    "n": int(cnt) if cnt is not None else 1,
                                }
                            )

        trucks = []
        for td in st.get("truckDelivery") or []:
            if not isinstance(td, dict):
                continue
            gid = (td.get("globalZoneDeliveryId") or {}).get("globalZoneId") or ""
            m, zn = split_gid(gid, default_level)
            tid = str(td.get("truckId") or "")
            if zn or tid:
                trucks.append({"m": m, "z": zn, "t": tid})

        visits = []
        vz = st.get("visitAllZones")
        if isinstance(vz, dict):
            for item in vz.get("zones") or []:
                if isinstance(item, dict):
                    if item.get("hideZone"):
                        continue
                    gid = (item.get("globalZoneId") or {}).get("globalZoneId") or ""
                    m, zn = split_gid(gid, default_level)
                    if zn:
                        visits.append({"m": m, "z": zn})
                elif isinstance(item, str):
                    m, zn = split_gid(item, default_level)
                    if zn:
                        visits.append({"m": m, "z": zn})

        actions = []
        ma = st.get("makeActionInZone")
        if isinstance(ma, dict):
            for item in ma.get("zones") or []:
                if isinstance(item, dict):
                    if item.get("hideZone"):
                        continue
                    gid = (item.get("globalZoneId") or {}).get("globalZoneId") or ""
                    m, zn = split_gid(gid, default_level)
                    if zn:
                        actions.append({"m": m, "z": zn})
                elif isinstance(item, str):
                    m, zn = split_gid(item, default_level)
                    if zn:
                        actions.append({"m": m, "z": zn})

        repairs = []
        for rp in (st.get("repairTruck") or st.get("truckRepair") or []):
            if not isinstance(rp, dict):
                continue
            gid = (rp.get("globalZoneDeliveryId") or {}).get("globalZoneId") or ""
            m, zn = split_gid(gid, default_level) if gid else (default_level, "")
            tid = str(rp.get("truckId") or "")
            if zn:
                zs.add(zn)
            if zn or tid:
                repairs.append({"m": m, "z": zn, "t": tid})

        spawns = []
        raw_spawns: list = []
        sc_stage = st.get("spawnCargoOnStageActive")
        if isinstance(sc_stage, list):
            raw_spawns.extend(sc_stage)
        sc_zone = st.get("spawnCargoOnZoneActive")
        if isinstance(sc_zone, dict):
            raw_spawns.append(sc_zone)
        elif isinstance(sc_zone, list):
            raw_spawns.extend(sc_zone)
        for sp in raw_spawns:
            if not isinstance(sp, dict):
                continue
            gid = (sp.get("zone") or {}).get("globalZoneId") or ""
            m, zn = split_gid(gid, default_level)
            if not zn:
                continue
            zs.add(zn)
            for cg in sp.get("cargos") or []:
                if not isinstance(cg, dict) or not cg.get("name"):
                    continue
                cnt = cg.get("count")
                spawns.append(
                    {
                        "m": m,
                        "z": zn,
                        "c": str(cg["name"]),
                        "n": int(cnt) if cnt is not None else 1,
                    }
                )

        stage_obj = {
            "zones": sorted(zs),
            "desc": st.get("uiDesc") or "",
            "deliveries": deliveries,
            "trucks": trucks,
            "visits": visits,
            "actions": actions,
        }
        if repairs:
            stage_obj["repairs"] = repairs
        if spawns:
            stage_obj["spawns"] = spawns
        stages.append(stage_obj)
    giver = None
    tg = q.get("taskGiverZone")
    if isinstance(tg, dict):
        gz = tg.get("globalZoneId")
        if isinstance(gz, str):
            giver = split_zone(gz)
    rewards = q.get("rewards", {}) or {}
    money = rewards.get("ObjectiveRewardMoney", {}).get("amount")
    exp = rewards.get("ObjectiveRewardExperience", {}).get("amount")
    blockers = [b for b in (q.get("blockerObjectives") or []) if isinstance(b, str)]

    unlocks = []
    raw_unlocks = list(rewards.get("ArrayObjectiveRewardOpenZoneProperties") or []) + list(
        rewards.get("arrayUpdateZoneSettings") or []
    )
    for u in raw_unlocks:
        if not isinstance(u, dict):
            continue
        uprops = u.get("props") or {}
        if not isinstance(uprops, dict):
            continue
        ukind = classify_unlock_kind(uprops)
        if not ukind:
            continue
        uloads, ucrafts = extract_loads_crafts(uprops)
        unlocks.append(
            {
                "m": str(u.get("mapId") or default_level),
                "z": str(u.get("zoneId") or ""),
                "kind": ukind,
                "loads": uloads,
                "crafts": ucrafts,
            }
        )
    infra = classify_infra_tag(qid, q, unlocks)

    return {
        "id": qid,
        "name": q.get("uiDesc") or qid,
        "kind": kind,
        "giver": giver or "",
        "stages": stages,
        "blockers": blockers,
        "unlocks": unlocks,
        "infra": infra,
        "money": money if money is not None else 0,
        "exp": exp if exp is not None else 0,
        "employer": q.get("employer") or "",
        "region": q.get("region") or "",
        "recommendedTruck": q.get("recommendedTruck") or "",
    }


def decrypt_level(raw: bytes) -> dict:
    dec = bytes(b ^ XOR_KEY[i % len(XOR_KEY)] for i, b in enumerate(raw))
    return json.loads(zlib.decompress(dec, 31))


def map_types(props: dict) -> tuple[list[str], list[str]]:
    keys = sorted(props.keys())
    return sorted({TYPE_MAP.get(k, k) for k in keys}), keys


def build_level(level: str, region: str) -> dict | None:
    cache = CACHE / level
    cache.mkdir(parents=True, exist_ok=True)

    bin_path = cache / f"{level}.pak.bin"
    if not fetch(f"{BASE}/leveljsonb/{level}.pak.bin?v={VER}", bin_path):
        log(f"  {level}: no level json")
        return None
    try:
        level_json = decrypt_level(bin_path.read_bytes())
    except Exception as e:  # noqa: BLE001
        log(f"  {level}: level json decode failed: {e}")
        return None

    zones_path = cache / "mapzones.json"
    fetch(f"{BASE}/mapZones/mapzones{level}.json?v={VER}", zones_path)
    zones_json = {}
    if zones_path.exists():
        try:
            zones_json = json.loads(zones_path.read_text())
        except Exception:  # noqa: BLE001
            zones_json = {}
    zone_desc = zones_json.get("zoneDesc", {}) if isinstance(zones_json, dict) else {}

    tasks_path = cache / "tasks.json"
    fetch(f"{BASE}/taskFiles/tasks_{level}.json?v={VER}", tasks_path)
    tasks_json = {}
    if tasks_path.exists():
        try:
            tasks_json = json.loads(tasks_path.read_text())
        except Exception:  # noqa: BLE001
            tasks_json = {}

    map_size = level_json.get("mapSize", {}) or {}
    map_x = float(map_size.get("mapX", 0) or 0)
    map_z = float(map_size.get("mapZ", 0) or 0)
    points_x = float(map_size.get("pointsX", 0) or 0)
    points_z = float(map_size.get("pointsZ", 0) or 0)
    map_height = float(map_size.get("mapHeight", 0) or 0)
    if map_x <= 0 or map_z <= 0:
        log(f"  {level}: bad mapSize {map_size}")
        return None

    zones = []
    for z in level_json.get("zones", []) or []:
        try:
            x = float(z.get("x"))
            zz = float(z.get("z"))
        except (TypeError, ValueError):
            continue
        if not (math.isfinite(x) and math.isfinite(zz)):
            continue
        name = str(z.get("name", ""))
        zd = zone_desc.get(name, {}) or {}
        props = zd.get("props", {}) or {}
        types, prop_keys = map_types(props)
        loads, crafts = extract_loads_crafts(props)

        gw_to = ""
        gw_zone = ""
        gw = props.get("ZonePropertyGateway") or {}
        if isinstance(gw, dict) and isinstance(gw.get("levelZoneLink"), str):
            gw_to, gw_zone = split_gid(gw["levelZoneLink"], level)

        zones.append(
            {
                "n": name,
                "x": round(x, 3),
                "z": round(zz, 3),
                "sx": z.get("sizeX") if z.get("sizeX") is not None else 0,
                "sz": z.get("sizeZ") if z.get("sizeZ") is not None else 0,
                "icon": z.get("icon") or "",
                "label": z.get("label") or "",
                "show": z.get("show") if z.get("show") is not None else 0,
                "types": types,
                "props": prop_keys,
                "task": zd.get("taskOffer") or "",
                "contract": zd.get("contractOffer") or "",
                "gwTo": gw_to,
                "gwZone": gw_zone,
                "loads": loads,
                "crafts": crafts,
            }
        )
    zones.sort(key=lambda x: x["n"])

    quests = []
    for qid, q in (tasks_json.get("tasks", {}) or {}).items():
        quests.append(quest_summary(qid, q, "task", level))
    for qid, q in (tasks_json.get("contests", {}) or {}).items():
        quests.append(quest_summary(qid, q, "contest", level))
    quests.sort(key=lambda x: x["id"])

    # Map image: source is 2 px/m (2016x4032 for a 1008x2016 m map).
    src = cache / "map.png"
    out_png = DATA / "maps" / f"{level}.png"
    if fetch(f"{BASE}/terrainimages/{level}_map.png?v={VER}", src):
        try:
            img = Image.open(src).convert("RGB")
            tw = max(1, min(2048, int(round(map_x))))
            th = max(1, min(2048, int(round(map_z))))
            if img.width != tw or img.height != th:
                img = img.resize((tw, th), Image.LANCZOS)
            img = img.quantize(colors=256, method=Image.FASTOCTREE)
            out_png.parent.mkdir(parents=True, exist_ok=True)
            img.save(out_png, optimize=True)
        except Exception as e:  # noqa: BLE001
            log(f"  {level}: map resize failed: {e}")
    else:
        log(f"  {level}: no map image")

    return {
        "id": level,
        "region": region,
        "mapX": map_x,
        "mapZ": map_z,
        "mapPointsX": points_x,
        "mapPointsZ": points_z,
        "mapHeight": map_height,
        "image": f"maps/{level}.png",
        "zones": zones,
        "tasks": quests,
    }


def load_strings_table(path: Path) -> dict[str, str]:
    tbl: dict[str, str] = {}
    if not path.exists():
        return tbl
    raw = path.read_bytes().decode("utf-16-le", errors="replace")
    for line in raw.splitlines():
        line = line.lstrip("\ufeff").strip()
        if not line:
            continue
        parts = line.split("\t", 1)
        if len(parts) != 2:
            continue
        k = parts[0].strip()
        v = parts[1].strip()
        if len(v) >= 2 and v.startswith('"') and v.endswith('"'):
            v = v[1:-1]
        v = v.replace("\\n", " ").replace("\r", " ").replace("\n", " ")
        v = " ".join(v.split())
        if k and v:
            tbl[k] = v
    return tbl


def build_strings_json(
    tbl: dict[str, str],
    level_records: list[dict],
    contract_records: list[dict],
) -> dict[str, dict[str, str]]:
    cargos: dict[str, str] = {}
    for cid, fallback in CARGO_ENGLISH_FALLBACK.items():
        ui_key = CARGO_UI_KEYS.get(cid, "")
        cargos[cid] = tbl.get(ui_key) or fallback

    quests: dict[str, str] = {}
    zones: dict[str, str] = {}

    tbl_ci = {k.lower(): v for k, v in tbl.items()}

    def record_quest(q: dict) -> None:
        qid = q.get("id") or ""
        name = q.get("name") or ""
        if qid:
            if qid in tbl:
                quests[qid] = tbl[qid]
            elif qid.lower() in tbl_ci:
                quests[qid] = tbl_ci[qid.lower()]
            elif name and not name.endswith("_DESC") and not name.endswith("_DESCRIPTION"):
                if name in tbl:
                    quests[qid] = tbl[name]
                elif name.lower() in tbl_ci:
                    quests[qid] = tbl_ci[name.lower()]
        for st in q.get("stages") or []:
            for d in st.get("deliveries") or []:
                c = d.get("c") or ""
                if c and c not in cargos:
                    cargos[c] = tbl.get(CARGO_UI_KEYS.get(c, "")) or CARGO_ENGLISH_FALLBACK.get(c, "")
                    if not cargos[c]:
                        del cargos[c]

    for rec in level_records:
        for z in rec.get("zones") or []:
            for key in (z.get("label") or "", z.get("n") or ""):
                if not key or key in zones:
                    continue
                if key in tbl:
                    zones[key] = tbl[key]
                elif key.lower() in tbl_ci:
                    zones[key] = tbl_ci[key.lower()]
            for ld in z.get("loads") or []:
                c = ld.get("c") or ""
                if c and c not in cargos and c in CARGO_ENGLISH_FALLBACK:
                    cargos[c] = CARGO_ENGLISH_FALLBACK[c]
            for cr in z.get("crafts") or []:
                c = cr.get("out") or ""
                if c and c not in cargos and c in CARGO_ENGLISH_FALLBACK:
                    cargos[c] = CARGO_ENGLISH_FALLBACK[c]
        for q in rec.get("tasks") or []:
            record_quest(q)

    for q in contract_records:
        record_quest(q)

    return {
        "cargos": dict(sorted(cargos.items())),
        "slots": dict(sorted(CARGO_SLOTS.items())),
        "quests": dict(sorted(quests.items())),
        "zones": dict(sorted(zones.items())),
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--levels", default=str(ROOT / "tools" / "levels.txt"))
    ap.add_argument("--regions", default=str(ROOT / "tools" / "regions.json"))
    ap.add_argument("--strings", default=str(CACHE / "strings_english.str"))
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    levels = [x.strip() for x in Path(args.levels).read_text().splitlines() if x.strip()]
    if args.limit:
        levels = levels[: args.limit]
    regions = json.loads(Path(args.regions).read_text())

    DATA.mkdir(parents=True, exist_ok=True)
    (DATA / "levels").mkdir(parents=True, exist_ok=True)
    (DATA / "maps").mkdir(parents=True, exist_ok=True)
    (DATA / "contracts").mkdir(parents=True, exist_ok=True)

    log(f"building {len(levels)} levels")
    index = {}
    failed = []
    level_records = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
        futs = {ex.submit(build_level, lv, regions.get(lv, "")): lv for lv in levels}
        for fut in concurrent.futures.as_completed(futs):
            lv = futs[fut]
            try:
                rec = fut.result()
            except Exception as e:  # noqa: BLE001
                log(f"  {lv}: FAILED {type(e).__name__}: {e}")
                failed.append(lv)
                continue
            if not rec:
                failed.append(lv)
                continue
            level_records.append(rec)
            (DATA / "levels" / f"{lv}.json").write_text(
                json.dumps(rec, separators=(",", ":"), ensure_ascii=False)
            )
            index[lv] = {
                "region": rec["region"],
                "mapX": rec["mapX"],
                "mapZ": rec["mapZ"],
                "zones": len(rec["zones"]),
                "tasks": len(rec["tasks"]),
            }
            log(f"  {lv}: {len(rec['zones'])} zones, {len(rec['tasks'])} tasks")

    # Contracts are region-wide; fetch once per region.
    region_ids = sorted({v["region"] for v in index.values() if v["region"]} | {"ru_02"})
    contract_records = []
    for region in region_ids:
        p = CACHE / f"contracts_{region}.json"
        if not fetch(f"{BASE}/contractFiles/contracts_{region}.json?v={VER}", p):
            log(f"contracts {region}: not found")
            continue
        try:
            raw = json.loads(p.read_text())
        except Exception as e:  # noqa: BLE001
            log(f"contracts {region}: parse failed: {e}")
            continue
        out = []
        for c in raw:
            cid = c.get("contractId") or c.get("uiDesc") or ""
            if cid:
                q = quest_summary(cid, c, "contract")
                out.append(q)
                contract_records.append(q)
        (DATA / "contracts" / f"{region}.json").write_text(
            json.dumps(out, separators=(",", ":"), ensure_ascii=False)
        )
        log(f"contracts {region}: {len(out)}")

    tbl = load_strings_table(Path(args.strings))
    strings_out = build_strings_json(tbl, level_records, contract_records)
    (DATA / "strings.json").write_text(
        json.dumps(strings_out, separators=(",", ":"), ensure_ascii=False)
    )
    log(
        f"strings: {len(strings_out['cargos'])} cargos, "
        f"{len(strings_out['quests'])} quests, {len(strings_out['zones'])} zones"
    )

    (DATA / "index.json").write_text(
        json.dumps(
            {"generated": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), "levels": index},
            indent=1,
            sort_keys=True,
        )
    )
    log(f"done: {len(index)} levels, {len(failed)} failed")
    if failed:
        log("failed: " + " ".join(failed))
    return 0 if not failed else 1


if __name__ == "__main__":
    raise SystemExit(main())
