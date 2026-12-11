export interface LevelIndexEntry {
  id: string;
  name: string;
  region: string;
  regionLabel: string;
  mapX: number;
  mapZ: number;
  tasks: number;
  zones: number;
  hasRnav: boolean;
  hasMapImage: boolean;
}

export interface CargoLoad {
  c: string;
  n: number;
  displayName?: string;
  slots?: number;
}

export interface ZoneEntry {
  n: string;
  displayName: string;
  x: number;
  z: number;
  sx: number;
  sz: number;
  icon: string;
  label: string;
  show: boolean;
  types: string[];
  props: string[];
  task: string;
  contract: string;
  gwTo: string;
  gwZone: string;
  loads: CargoLoad[];
  crafts: unknown[];
}

export interface QuestStage {
  zones?: string[];
  desc?: string;
  deliveries?: Array<{ m: string; z: string; c: string; n: number }>;
  spawns?: Array<{ m: string; z: string; c: string; n: number }>;
  trucks?: Array<{ m: string; z: string; t: string }>;
  repairs?: Array<{ m: string; z: string; t: string }>;
  visits?: Array<{ m: string; z: string }>;
  actions?: Array<{ m: string; z: string }>;
  cargo?: string;
  count?: number;
  cargoName?: string;
  slots?: number;
  zone?: string;
  zoneName?: string;
  kind?: string;
  text?: string;
  [key: string]: unknown;
}

export interface MissionEntry {
  id: string;
  name: string;
  kind: string;
  source: 'task' | 'contract';
  giver: string;
  giverName: string;
  stages: QuestStage[];
  blockers: string[];
  blockerNames?: string[];
  unlocks: string[];
  infra: boolean;
  infraTag?: string;
  canStartFromMenu?: boolean;
  money: number;
  exp: number;
  cargoSummary: Array<{
    cargoId: string;
    cargoName: string;
    count: number;
    slots: number;
    zone: string;
  }>;
}

export interface WorldVehicle {
  id: string;
  displayName: string;
  x: number;
  z: number;
  kind: 'truck' | 'trailer' | 'fuel_trailer' | 'service_trailer' | string;
  task: string;
  fuel: number;
}

export interface RoadBlockerInfo {
  index: number;
  x: number;
  z: number;
  radius: number;
  questId: string;
  questName: string;
}

export interface RnavMeta {
  loaded: boolean;
  version: number;
  gridW: number;
  gridH: number;
  cellMeters: number;
  mapX: number;
  mapZ: number;
  roadCells: number;
  offroadCells: number;
  impassableCells: number;
  roadCoveragePct: number;
  blockers: RoadBlockerInfo[];
}

export interface LevelDetailResponse {
  id: string;
  name: string;
  region: string;
  regionLabel: string;
  mapX: number;
  mapZ: number;
  mapHeight: number;
  imageUrl: string;
  zones: ZoneEntry[];
  missions: MissionEntry[];
  vehicles: WorldVehicle[];
  rnav: RnavMeta;
}

export interface RoutePoint {
  x: number;
  z: number;
}

export interface RouteResult {
  valid: boolean;
  levelId: string;
  roadMeters: number;
  straightMeters: number;
  detourRatio: number;
  computeMs: number;
  nodesExpanded: number;
  cacheHit: boolean;
  avoidedBlockers: string[];
  avoidedBlockerNames?: string[];
  crossedBlockers: string[];
  crossedBuiltBlockers: string[];
  crossedBuiltBlockerNames?: string[];
  detourSavedMeters?: number;
  points: RoutePoint[];
  error?: string;
}
