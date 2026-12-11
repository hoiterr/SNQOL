import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { ZoomIn, ZoomOut, Maximize2, Layers, Truck, AlertTriangle, Navigation } from 'lucide-react';
import type {
  LevelDetailResponse,
  RoadBlockerInfo,
  RoutePoint,
  RouteResult,
  WorldVehicle,
  ZoneEntry,
} from '../../server/types';
import {
  classifyZone,
  type RoadMaskPayload,
  ZONE_COLORS,
  ZONE_LABELS,
} from '../lib/api';
import { createNormalizedQuestSet, isQuestIdInSet } from '../lib/missionLifecycle';

export interface RouteEndpoint {
  x: number;
  z: number;
  label: string;
}

export interface SelectedFeature {
  kind: 'zone' | 'vehicle' | 'blocker';
  zone?: ZoneEntry;
  vehicle?: WorldVehicle;
  blocker?: RoadBlockerInfo;
}

function featureToRouteEndpoint(feature: SelectedFeature): RouteEndpoint | null {
  if (feature.kind === 'zone' && feature.zone) {
    return { x: feature.zone.x, z: feature.zone.z, label: feature.zone.displayName };
  }
  if (feature.kind === 'vehicle' && feature.vehicle) {
    return { x: feature.vehicle.x, z: feature.vehicle.z, label: feature.vehicle.displayName };
  }
  if (feature.kind === 'blocker' && feature.blocker) {
    return { x: feature.blocker.x, z: feature.blocker.z, label: feature.blocker.questName };
  }
  return null;
}

interface MapCanvasProps {
  level: LevelDetailResponse;
  roadMask: RoadMaskPayload | null;
  route: RouteResult | null;
  routeLoading: boolean;
  startPoint: RouteEndpoint | null;
  goalPoint: RouteEndpoint | null;
  finishedQuests: Set<string>;
  selectedFeature: SelectedFeature | null;
  highlightedZoneId: string | null;
  focusTarget: { x: number; z: number; nonce: number } | null;
  pickMode: 'auto' | 'start' | 'goal';
  onSetPickMode: (mode: 'auto' | 'start' | 'goal') => void;
  onSelectFeature: (feature: SelectedFeature | null) => void;
  onMapPickPoint: (pt: RouteEndpoint) => void;
}

interface HoverInfo {
  title: string;
  subtitle: string;
  wx: number;
  wz: number;
}

function drawEndpointPin(
  ctx: CanvasRenderingContext2D,
  p: { x: number; y: number },
  tag: string,
  fill: string,
) {
  ctx.save();
  ctx.beginPath();
  ctx.arc(p.x, p.y, 9.5, 0, Math.PI * 2);
  ctx.fillStyle = fill;
  ctx.fill();
  ctx.strokeStyle = '#080D1A';
  ctx.lineWidth = 2;
  ctx.stroke();
  ctx.font = '700 10px "JetBrains Mono", monospace';
  ctx.fillStyle = '#080D1A';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.fillText(tag, p.x, p.y + 0.5);
  ctx.restore();
}

function drawRouteOverlay(
  ctx: CanvasRenderingContext2D,
  width: number,
  height: number,
  dpr: number,
  pts: Array<{ x: number; y: number }>,
  crossedBuilt: boolean,
  timeSec: number,
  animated: boolean,
  startScreen: { x: number; y: number } | null,
  goalScreen: { x: number; y: number } | null,
) {
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, width, height);

  if (pts.length >= 2) {
    const breathe = animated ? 0.5 + 0.5 * Math.sin(timeSec * 3.1) : 0.45;
    const primaryColor = crossedBuilt ? '#2DD4BF' : '#38BDF8';
    const glowColor = crossedBuilt
      ? `rgba(16, 185, 129, ${(0.22 + 0.18 * breathe).toFixed(3)})`
      : `rgba(56, 189, 248, ${(0.20 + 0.17 * breathe).toFixed(3)})`;
    const pulseColor = crossedBuilt
      ? `rgba(204, 251, 241, ${(0.58 + 0.30 * breathe).toFixed(3)})`
      : `rgba(224, 242, 254, ${(0.56 + 0.30 * breathe).toFixed(3)})`;

    ctx.save();
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';

    const tracePath = () => {
      ctx.beginPath();
      ctx.moveTo(pts[0].x, pts[0].y);
      for (let i = 1; i < pts.length; i++) {
        ctx.lineTo(pts[i].x, pts[i].y);
      }
    };

    // Subtle pulsing outer aura
    ctx.strokeStyle = glowColor;
    ctx.lineWidth = 8.5 + 3.2 * breathe;
    tracePath();
    ctx.stroke();

    // Dark outer casing for crisp legibility on bright or dark terrain
    ctx.strokeStyle = 'rgba(8, 13, 26, 0.92)';
    ctx.lineWidth = 5.6;
    tracePath();
    ctx.stroke();

    // Primary route stroke
    ctx.strokeStyle = primaryColor;
    ctx.lineWidth = 2.9;
    tracePath();
    ctx.stroke();

    // Flowing luminous highlight dashes gliding forward along the route
    if (animated) {
      const pulsePeriod = 128;
      const pulseDash = 30;
      ctx.save();
      ctx.setLineDash([pulseDash, pulsePeriod - pulseDash]);
      ctx.lineDashOffset = -((timeSec * 64) % pulsePeriod);
      ctx.strokeStyle = pulseColor;
      ctx.lineWidth = 2.4;
      tracePath();
      ctx.stroke();
      ctx.restore();
    }

    // Gently flowing directional chevrons along path
    const step = 68;
    const phaseOffset = animated ? (timeSec * 24) % step : 18;
    let accum = 0;
    let nextChevAt = 16 + phaseOffset;
    ctx.strokeStyle = crossedBuilt ? '#CCFBF1' : '#E0F2FE';
    ctx.lineWidth = 1.65;
    for (let i = 1; i < pts.length; i++) {
      const a = pts[i - 1];
      const b = pts[i];
      const segLen = Math.hypot(b.x - a.x, b.y - a.y);
      if (segLen < 1) continue;
      const ux = (b.x - a.x) / segLen;
      const uy = (b.y - a.y) / segLen;
      const px = -uy;
      const py = ux;
      while (accum + segLen >= nextChevAt) {
        const local = nextChevAt - accum;
        const tx = a.x + ux * local;
        const ty = a.y + uy * local;
        ctx.beginPath();
        ctx.moveTo(tx - ux * 5.5 + px * 4, ty - uy * 5.5 + py * 4);
        ctx.lineTo(tx, ty);
        ctx.lineTo(tx - ux * 5.5 - px * 4, ty - uy * 5.5 - py * 4);
        ctx.stroke();
        nextChevAt += step;
      }
      accum += segLen;
    }

    ctx.restore();
  }

  // Always render A/B endpoint pins crisply ON TOP of the route stroke
  if (startScreen) drawEndpointPin(ctx, startScreen, 'A', '#10B981');
  if (goalScreen) drawEndpointPin(ctx, goalScreen, 'B', '#F59E0B');
}

export function MapCanvas({
  level,
  roadMask,
  route,
  routeLoading,
  startPoint,
  goalPoint,
  finishedQuests,
  selectedFeature,
  highlightedZoneId,
  focusTarget,
  pickMode,
  onSetPickMode,
  onSelectFeature,
  onMapPickPoint,
}: MapCanvasProps) {
  const containerRef = useRef<HTMLDivElement | null>(null);
  const baseCanvasRef = useRef<HTMLCanvasElement | null>(null);
  const routeCanvasRef = useRef<HTMLCanvasElement | null>(null);

  const [size, setSize] = useState({ width: 800, height: 600 });
  const [zoom, setZoom] = useState(1);
  const [pan, setPan] = useState({ x: 0, y: 0 });
  const [imageEl, setImageEl] = useState<HTMLImageElement | null>(null);
  const [imageError, setImageError] = useState(false);

  const [showRoadOverlay, setShowRoadOverlay] = useState(false);
  const [showVehicles, setShowVehicles] = useState(true);
  const [showBlockers, setShowBlockers] = useState(true);
  const [showZones, setShowZones] = useState(true);

  const [hoverInfo, setHoverInfo] = useState<HoverInfo | null>(null);

  const hoverRafRef = useRef<number | null>(null);
  const pendingHoverPosRef = useRef<{ sx: number; sy: number } | null>(null);

  const dragRef = useRef<{
    active: boolean;
    moved: boolean;
    startClientX: number;
    startClientY: number;
    origPanX: number;
    origPanY: number;
  }>({ active: false, moved: false, startClientX: 0, startClientY: 0, origPanX: 0, origPanY: 0 });

  const avoidedBlockerSet = useMemo(
    () => createNormalizedQuestSet(route?.avoidedBlockers ?? []),
    [route?.avoidedBlockers],
  );
  const crossedBuiltBlockerSet = useMemo(
    () => createNormalizedQuestSet(route?.crossedBuiltBlockers ?? []),
    [route?.crossedBuiltBlockers],
  );

  // Reset pan/zoom when switching levels
  useEffect(() => {
    setZoom(1);
    setPan({ x: 0, y: 0 });
  }, [level.id]);

  // Focus on requested map coordinates (e.g., from Missions tab "Locate on Map")
  useEffect(() => {
    if (!focusTarget) return;
    const baseScale = Math.min((size.width - 32) / level.mapX, (size.height - 32) / level.mapZ);
    const targetZoom = 2.1;
    const scale = Math.max(0.05, baseScale * targetZoom);
    setZoom(targetZoom);
    setPan({
      x: -focusTarget.x * scale,
      y: -focusTarget.z * scale,
    });
  }, [focusTarget, level.mapX, level.mapZ, size.width, size.height]);

  // Load real overhead PNG map
  useEffect(() => {
    setImageError(false);
    const img = new Image();
    img.crossOrigin = 'anonymous';
    img.onload = () => setImageEl(img);
    img.onerror = () => {
      setImageEl(null);
      setImageError(true);
    };
    img.src = level.imageUrl;
  }, [level.imageUrl]);

  // Pre-render offscreen road mask canvas whenever roadMask updates
  const roadMaskCanvas = useMemo(() => {
    if (!roadMask) return null;
    const off = document.createElement('canvas');
    off.width = roadMask.width;
    off.height = roadMask.height;
    const ctx = off.getContext('2d');
    if (!ctx) return null;
    const imgData = ctx.createImageData(roadMask.width, roadMask.height);
    const px = imgData.data;
    for (let i = 0; i < roadMask.data.length; i++) {
      const tier = roadMask.data[i];
      const o = i * 4;
      if (tier === 3) {
        px[o] = 56;
        px[o + 1] = 189;
        px[o + 2] = 248;
        px[o + 3] = 185;
      } else if (tier === 2) {
        px[o] = 245;
        px[o + 1] = 158;
        px[o + 2] = 11;
        px[o + 3] = 115;
      } else if (tier === 0) {
        px[o] = 15;
        px[o + 1] = 23;
        px[o + 2] = 42;
        px[o + 3] = 90;
      } else {
        px[o + 3] = 0;
      }
    }
    ctx.putImageData(imgData, 0, 0);
    return off;
  }, [roadMask]);

  // ResizeObserver for crisp HiDPI canvases
  useEffect(() => {
    const el = containerRef.current;
    if (!el) return;
    const update = () => {
      const rect = el.getBoundingClientRect();
      setSize((prev) => {
        const w = Math.max(320, Math.floor(rect.width));
        const h = Math.max(320, Math.floor(rect.height));
        if (prev.width === w && prev.height === h) return prev;
        return { width: w, height: h };
      });
    };
    update();
    const ro = new ResizeObserver(update);
    ro.observe(el);
    return () => ro.disconnect();
  }, []);

  // Resize backing stores ONLY when viewport dimensions change (avoid reallocating per frame)
  useEffect(() => {
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const targetW = Math.floor(size.width * dpr);
    const targetH = Math.floor(size.height * dpr);
    if (baseCanvasRef.current) {
      if (baseCanvasRef.current.width !== targetW) baseCanvasRef.current.width = targetW;
      if (baseCanvasRef.current.height !== targetH) baseCanvasRef.current.height = targetH;
    }
    if (routeCanvasRef.current) {
      if (routeCanvasRef.current.width !== targetW) routeCanvasRef.current.width = targetW;
      if (routeCanvasRef.current.height !== targetH) routeCanvasRef.current.height = targetH;
    }
  }, [size]);

  // Visible curated zones (avoid cluttering with invisible trigger volumes)
  const visibleZones = useMemo(() => {
    return level.zones.filter((z) => {
      const cat = classifyZone(z);
      if (cat === 'garage' || cat === 'fuel' || cat === 'watchtower' || cat === 'gateway' || cat === 'upgrade') {
        return true;
      }
      if (z.loads.length > 0 || z.crafts.length > 0) return true;
      if (z.n === highlightedZoneId) return true;
      return z.show && cat !== 'other';
    });
  }, [level.zones, highlightedZoneId]);

  // Memoized World <-> Screen projection helpers
  const projection = useMemo(() => {
    const pad = 24;
    const baseScale = Math.min(
      (size.width - pad * 2) / Math.max(1, level.mapX),
      (size.height - pad * 2) / Math.max(1, level.mapZ),
    );
    const scale = Math.max(0.05, baseScale * zoom);
    const cx = size.width * 0.5 + pan.x;
    const cy = size.height * 0.5 + pan.y;

    const worldToScreen = (wx: number, wz: number) => ({
      x: cx + wx * scale,
      y: cy + wz * scale,
    });
    const screenToWorld = (sx: number, sy: number) => ({
      x: (sx - cx) / scale,
      z: (sy - cy) / scale,
    });
    const mapRect = {
      left: cx - level.mapX * 0.5 * scale,
      top: cy - level.mapZ * 0.5 * scale,
      width: level.mapX * scale,
      height: level.mapZ * scale,
    };
    return { scale, worldToScreen, screenToWorld, mapRect };
  }, [size.width, size.height, level.mapX, level.mapZ, zoom, pan.x, pan.y]);

  // Pre-project route points for zero-allocation rAF rendering
  const screenRoutePoints = useMemo(() => {
    if (!route || !route.valid || route.points.length < 2) return [];
    return route.points.map((pt: RoutePoint) => projection.worldToScreen(pt.x, pt.z));
  }, [route, projection]);

  // Draw static base map layer (map PNG, grid, RNAV overlay, blockers, vehicles, zones, A/B pins)
  useEffect(() => {
    const canvas = baseCanvasRef.current;
    if (!canvas) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const ctx = canvas.getContext('2d');
    if (!ctx) return;

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.fillStyle = '#080D1A';
    ctx.fillRect(0, 0, size.width, size.height);

    const { scale, worldToScreen, mapRect } = projection;

    ctx.strokeStyle = 'rgba(30, 41, 59, 0.45)';
    ctx.lineWidth = 1;
    const gridStepWorld = 200;
    const halfX = level.mapX * 0.5;
    const halfZ = level.mapZ * 0.5;

    ctx.fillStyle = '#0F172A';
    ctx.fillRect(mapRect.left, mapRect.top, mapRect.width, mapRect.height);

    if (imageEl) {
      ctx.drawImage(imageEl, mapRect.left, mapRect.top, mapRect.width, mapRect.height);
      ctx.fillStyle = 'rgba(8, 13, 26, 0.24)';
      ctx.fillRect(mapRect.left, mapRect.top, mapRect.width, mapRect.height);
    }

    ctx.save();
    ctx.beginPath();
    ctx.rect(mapRect.left, mapRect.top, mapRect.width, mapRect.height);
    ctx.clip();
    ctx.strokeStyle = 'rgba(148, 163, 184, 0.08)';
    for (let x = -Math.floor(halfX / gridStepWorld) * gridStepWorld; x <= halfX; x += gridStepWorld) {
      const p = worldToScreen(x, 0);
      ctx.beginPath();
      ctx.moveTo(p.x, mapRect.top);
      ctx.lineTo(p.x, mapRect.top + mapRect.height);
      ctx.stroke();
    }
    for (let z = -Math.floor(halfZ / gridStepWorld) * gridStepWorld; z <= halfZ; z += gridStepWorld) {
      const p = worldToScreen(0, z);
      ctx.beginPath();
      ctx.moveTo(mapRect.left, p.y);
      ctx.lineTo(mapRect.left + mapRect.width, p.y);
      ctx.stroke();
    }

    if (showRoadOverlay && roadMaskCanvas) {
      ctx.imageSmoothingEnabled = false;
      ctx.drawImage(roadMaskCanvas, mapRect.left, mapRect.top, mapRect.width, mapRect.height);
      ctx.imageSmoothingEnabled = true;
    }
    ctx.restore();

    ctx.strokeStyle = '#334155';
    ctx.lineWidth = 1;
    ctx.strokeRect(mapRect.left, mapRect.top, mapRect.width, mapRect.height);

    // Draw roadblocks / bridges
    if (showBlockers) {
      for (const rb of level.rnav.blockers) {
        const p = worldToScreen(rb.x, rb.z);
        const radPx = Math.max(8, rb.radius * scale);
        const isRepaired = isQuestIdInSet(rb.questId, finishedQuests);
        const isCrossedBuilt = isRepaired && isQuestIdInSet(rb.questId, crossedBuiltBlockerSet);
        const isAvoided = !isRepaired && isQuestIdInSet(rb.questId, avoidedBlockerSet);
        const isSelected =
          selectedFeature?.kind === 'blocker' && selectedFeature.blocker?.index === rb.index;

        ctx.save();
        ctx.beginPath();
        ctx.arc(p.x, p.y, radPx, 0, Math.PI * 2);
        ctx.fillStyle = isCrossedBuilt
          ? 'rgba(16, 185, 129, 0.24)'
          : isRepaired
            ? 'rgba(16, 185, 129, 0.13)'
            : isAvoided
              ? 'rgba(245, 158, 11, 0.24)'
              : 'rgba(239, 68, 68, 0.18)';
        ctx.fill();
        ctx.setLineDash(isCrossedBuilt ? [] : isRepaired ? [4, 3] : [3, 3]);
        ctx.strokeStyle = isCrossedBuilt
          ? '#34D399'
          : isRepaired
            ? '#10B981'
            : isAvoided
              ? '#F59E0B'
              : '#EF4444';
        ctx.lineWidth = isSelected || isCrossedBuilt || isAvoided ? 2.2 : 1.4;
        ctx.stroke();
        ctx.setLineDash([]);

        // Center diamond
        ctx.fillStyle = isRepaired ? '#10B981' : isAvoided ? '#F59E0B' : '#EF4444';
        ctx.strokeStyle = '#080D1A';
        ctx.lineWidth = 1.5;
        ctx.beginPath();
        ctx.moveTo(p.x, p.y - 5.5);
        ctx.lineTo(p.x + 5.5, p.y);
        ctx.lineTo(p.x, p.y + 5.5);
        ctx.lineTo(p.x - 5.5, p.y);
        ctx.closePath();
        ctx.fill();
        ctx.stroke();

        // Compact badge offset cleanly above bridge ring so route line never cuts through text
        if (isCrossedBuilt || isAvoided || isSelected) {
          ctx.font = '600 10px "Plus Jakarta Sans", sans-serif';
          const badge = isCrossedBuilt
            ? `BUILT: ${rb.questName}`
            : isAvoided
              ? `DETOUR: ${rb.questName}`
              : rb.questName;
          const shortBadge = badge.length > 26 ? `${badge.slice(0, 24)}…` : badge;
          const tw = ctx.measureText(shortBadge).width;
          const boxW = tw + 10;
          const boxH = 16;
          const lx = Math.max(8, Math.min(size.width - boxW - 8, p.x - boxW * 0.5));
          const ly = Math.max(22, p.y - radPx - 10);
          ctx.fillStyle = 'rgba(11, 17, 32, 0.94)';
          ctx.fillRect(lx, ly - 12, boxW, boxH);
          ctx.strokeStyle = isCrossedBuilt
            ? 'rgba(52, 211, 153, 0.65)'
            : isAvoided
              ? 'rgba(245, 158, 11, 0.7)'
              : 'rgba(148, 163, 184, 0.5)';
          ctx.lineWidth = 1;
          ctx.strokeRect(lx, ly - 12, boxW, boxH);
          ctx.fillStyle = isCrossedBuilt ? '#6EE7B7' : isAvoided ? '#FCD34D' : '#E2E8F0';
          ctx.fillText(shortBadge, lx + 5, ly);
        }
        ctx.restore();
      }
    }

    // Draw world vehicles
    if (showVehicles) {
      for (const v of level.vehicles) {
        const p = worldToScreen(v.x, v.z);
        const isSelected =
          selectedFeature?.kind === 'vehicle' &&
          selectedFeature.vehicle?.id === v.id &&
          selectedFeature.vehicle?.x === v.x;
        const fill =
          v.kind === 'truck'
            ? '#E2E8F0'
            : v.kind === 'fuel_trailer'
              ? '#F59E0B'
              : v.kind === 'service_trailer'
                ? '#38BDF8'
                : '#94A3B8';
        ctx.save();
        ctx.fillStyle = fill;
        ctx.strokeStyle = isSelected ? '#38BDF8' : '#080D1A';
        ctx.lineWidth = isSelected ? 2.5 : 1.25;
        ctx.beginPath();
        ctx.rect(p.x - 3.5, p.y - 3.5, 7, 7);
        ctx.fill();
        ctx.stroke();
        ctx.restore();
      }
    }

    // Draw zones
    if (showZones) {
      for (const z of visibleZones) {
        const p = worldToScreen(z.x, z.z);
        const cat = classifyZone(z);
        const col = ZONE_COLORS[cat];
        const isSelected = selectedFeature?.kind === 'zone' && selectedFeature.zone?.n === z.n;
        const isHighlighted = highlightedZoneId === z.n;
        const r =
          cat === 'garage' || cat === 'gateway'
            ? 6.5
            : cat === 'supply' || cat === 'fuel'
              ? 5.5
              : 4.5;

        if (isSelected || isHighlighted) {
          ctx.beginPath();
          ctx.arc(p.x, p.y, r + 5, 0, Math.PI * 2);
          ctx.strokeStyle = isHighlighted ? '#F59E0B' : '#F8FAFC';
          ctx.lineWidth = 2;
          ctx.stroke();
        }

        ctx.beginPath();
        ctx.arc(p.x, p.y, r, 0, Math.PI * 2);
        ctx.fillStyle = col;
        ctx.fill();
        ctx.strokeStyle = '#080D1A';
        ctx.lineWidth = 1.6;
        ctx.stroke();

        if (zoom >= 1.35 || cat === 'garage' || cat === 'gateway' || isSelected || isHighlighted) {
          ctx.font = '500 10.5px "Plus Jakarta Sans", sans-serif';
          const text = z.displayName.length > 22 ? `${z.displayName.slice(0, 20)}…` : z.displayName;
          const tw = ctx.measureText(text).width;
          const flipLeft = p.x + r + tw + 14 > size.width;
          const lx = flipLeft ? p.x - r - tw - 6 : p.x + r + 5;
          const ly = p.y + 3.5;
          ctx.fillStyle = 'rgba(11, 17, 32, 0.86)';
          ctx.fillRect(lx - 3, ly - 10.5, tw + 6, 14);
          ctx.fillStyle = isSelected || isHighlighted ? '#F8FAFC' : '#CBD5E1';
          ctx.fillText(text, lx, ly);
        }
      }
    }

    // Draw straight-line baseline when both endpoints exist
    if (startPoint && goalPoint) {
      const sp = worldToScreen(startPoint.x, startPoint.z);
      const gp = worldToScreen(goalPoint.x, goalPoint.z);
      ctx.save();
      ctx.setLineDash([5, 5]);
      ctx.strokeStyle = 'rgba(148, 163, 184, 0.45)';
      ctx.lineWidth = 1.3;
      ctx.beginPath();
      ctx.moveTo(sp.x, sp.y);
      ctx.lineTo(gp.x, gp.y);
      ctx.stroke();
      ctx.restore();
    }

    // Straight-line baseline sits on base canvas; A/B pins render on top of routeCanvasRef
  }, [
    size,
    zoom,
    projection,
    imageEl,
    level,
    visibleZones,
    showRoadOverlay,
    roadMaskCanvas,
    showVehicles,
    showBlockers,
    showZones,
    finishedQuests,
    avoidedBlockerSet,
    crossedBuiltBlockerSet,
    selectedFeature,
    highlightedZoneId,
    startPoint,
    goalPoint,
  ]);

  // Dedicated animated pulsing route + crisp top-layer A/B pins overlay canvas
  useEffect(() => {
    const canvas = routeCanvasRef.current;
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    if (!ctx) return;

    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const crossedBuilt = (route?.crossedBuiltBlockers?.length ?? 0) > 0;
    const startScreen = startPoint ? projection.worldToScreen(startPoint.x, startPoint.z) : null;
    const goalScreen = goalPoint ? projection.worldToScreen(goalPoint.x, goalPoint.z) : null;

    if (screenRoutePoints.length < 2) {
      drawRouteOverlay(
        ctx,
        size.width,
        size.height,
        dpr,
        [],
        crossedBuilt,
        0,
        false,
        startScreen,
        goalScreen,
      );
      return;
    }

    const prefersReducedMotion =
      typeof window !== 'undefined' &&
      window.matchMedia?.('(prefers-reduced-motion: reduce)').matches;

    if (prefersReducedMotion) {
      drawRouteOverlay(
        ctx,
        size.width,
        size.height,
        dpr,
        screenRoutePoints,
        crossedBuilt,
        0,
        false,
        startScreen,
        goalScreen,
      );
      return;
    }

    let rafId = 0;
    const renderFrame = (nowMs: number) => {
      drawRouteOverlay(
        ctx,
        size.width,
        size.height,
        dpr,
        screenRoutePoints,
        crossedBuilt,
        nowMs * 0.001,
        true,
        startScreen,
        goalScreen,
      );
      rafId = window.requestAnimationFrame(renderFrame);
    };
    rafId = window.requestAnimationFrame(renderFrame);
    return () => window.cancelAnimationFrame(rafId);
  }, [
    screenRoutePoints,
    route?.crossedBuiltBlockers,
    startPoint,
    goalPoint,
    projection,
    size.width,
    size.height,
  ]);

  const hitTest = useCallback(
    (sx: number, sy: number): SelectedFeature | null => {
      const { worldToScreen } = projection;
      let bestDist = 14;
      let best: SelectedFeature | null = null;

      if (showBlockers) {
        for (const rb of level.rnav.blockers) {
          const p = worldToScreen(rb.x, rb.z);
          const d = Math.hypot(p.x - sx, p.y - sy);
          if (d < bestDist) {
            bestDist = d;
            best = { kind: 'blocker', blocker: rb };
          }
        }
      }

      if (showZones) {
        for (const z of visibleZones) {
          const p = worldToScreen(z.x, z.z);
          const d = Math.hypot(p.x - sx, p.y - sy);
          if (d < bestDist) {
            bestDist = d;
            best = { kind: 'zone', zone: z };
          }
        }
      }

      if (showVehicles) {
        for (const v of level.vehicles) {
          const p = worldToScreen(v.x, v.z);
          const d = Math.hypot(p.x - sx, p.y - sy);
          if (d < bestDist) {
            bestDist = d;
            best = { kind: 'vehicle', vehicle: v };
          }
        }
      }

      return best;
    },
    [projection, showBlockers, showZones, showVehicles, level.rnav.blockers, visibleZones, level.vehicles],
  );

  // Clean up any pending hover RAF on unmount
  useEffect(() => {
    return () => {
      if (hoverRafRef.current !== null) {
        window.cancelAnimationFrame(hoverRafRef.current);
      }
    };
  }, []);

  const handlePointerDown = (e: React.PointerEvent<HTMLCanvasElement>) => {
    if (e.button !== 0) return;
    e.currentTarget.setPointerCapture(e.pointerId);
    dragRef.current = {
      active: true,
      moved: false,
      startClientX: e.clientX,
      startClientY: e.clientY,
      origPanX: pan.x,
      origPanY: pan.y,
    };
  };

  const handlePointerMove = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const rect = e.currentTarget.getBoundingClientRect();
    const sx = e.clientX - rect.left;
    const sy = e.clientY - rect.top;

    if (dragRef.current.active) {
      const dx = e.clientX - dragRef.current.startClientX;
      const dy = e.clientY - dragRef.current.startClientY;
      if (Math.hypot(dx, dy) > 4) {
        dragRef.current.moved = true;
      }
      if (dragRef.current.moved) {
        setPan({ x: dragRef.current.origPanX + dx, y: dragRef.current.origPanY + dy });
        return;
      }
    }

    pendingHoverPosRef.current = { sx, sy };
    if (hoverRafRef.current !== null) return;
    hoverRafRef.current = window.requestAnimationFrame(() => {
      hoverRafRef.current = null;
      const pos = pendingHoverPosRef.current;
      if (!pos) return;
      const { screenToWorld } = projection;
      const wp = screenToWorld(pos.sx, pos.sy);
      const hit = hitTest(pos.sx, pos.sy);

      let next: HoverInfo | null = null;
      if (hit?.kind === 'zone' && hit.zone) {
        const cat = classifyZone(hit.zone);
        next = {
          title: hit.zone.displayName,
          subtitle: ZONE_LABELS[cat],
          wx: hit.zone.x,
          wz: hit.zone.z,
        };
      } else if (hit?.kind === 'blocker' && hit.blocker) {
        const isRepaired = isQuestIdInSet(hit.blocker.questId, finishedQuests);
        next = {
          title: hit.blocker.questName,
          subtitle: isRepaired
            ? isQuestIdInSet(hit.blocker.questId, crossedBuiltBlockerSet)
              ? 'Built Bridge (Active Route Crosses)'
              : 'Bridge / Roadblock (Built)'
            : 'Roadblock (Blocked)',
          wx: hit.blocker.x,
          wz: hit.blocker.z,
        };
      } else if (hit?.kind === 'vehicle' && hit.vehicle) {
        next = {
          title: hit.vehicle.displayName,
          subtitle: `Fuel ${Math.round(hit.vehicle.fuel)}%`,
          wx: hit.vehicle.x,
          wz: hit.vehicle.z,
        };
      } else if (Math.abs(wp.x) <= level.mapX * 0.5 && Math.abs(wp.z) <= level.mapZ * 0.5) {
        next = {
          title: level.name,
          subtitle: 'Terrain',
          wx: Math.round(wp.x),
          wz: Math.round(wp.z),
        };
      }

      setHoverInfo((prev) => {
        if (prev === null && next === null) return prev;
        if (
          prev &&
          next &&
          prev.title === next.title &&
          prev.subtitle === next.subtitle &&
          Math.round(prev.wx) === Math.round(next.wx) &&
          Math.round(prev.wz) === Math.round(next.wz)
        ) {
          return prev;
        }
        return next;
      });
    });
  };

  const handlePointerUp = (e: React.PointerEvent<HTMLCanvasElement>) => {
    if (!dragRef.current.active) return;
    const wasDrag = dragRef.current.moved;
    dragRef.current.active = false;
    if (wasDrag) return;

    const rect = e.currentTarget.getBoundingClientRect();
    const sx = e.clientX - rect.left;
    const sy = e.clientY - rect.top;
    const hit = hitTest(sx, sy);

    if (hit && pickMode === 'auto') {
      onSelectFeature(hit);
      if (e.shiftKey) {
        const endpoint = featureToRouteEndpoint(hit);
        if (endpoint) onMapPickPoint(endpoint);
      }
      return;
    }

    if (hit && pickMode !== 'auto') {
      const endpoint = featureToRouteEndpoint(hit);
      if (endpoint) onMapPickPoint(endpoint);
      return;
    }

    const { screenToWorld } = projection;
    const wp = screenToWorld(sx, sy);
    if (Math.abs(wp.x) <= level.mapX * 0.5 && Math.abs(wp.z) <= level.mapZ * 0.5) {
      onMapPickPoint({
        x: Number(wp.x.toFixed(1)),
        z: Number(wp.z.toFixed(1)),
        label: `Point (${Math.round(wp.x)}, ${Math.round(wp.z)})`,
      });
    }
  };

  const handleWheel = (e: React.WheelEvent<HTMLCanvasElement>) => {
    e.preventDefault();
    const factor = e.deltaY < 0 ? 1.16 : 1 / 1.16;
    setZoom((z) => Math.max(0.75, Math.min(5.5, Number((z * factor).toFixed(3)))));
  };

  return (
    <div
      ref={containerRef}
      data-testid="tactical-map-viewport"
      data-level-id={level.id}
      data-route-valid={route?.valid ? 'true' : 'false'}
      data-crossed-built={(route?.crossedBuiltBlockers?.length ?? 0) > 0 ? 'true' : 'false'}
      className="relative flex-1 min-w-0 min-h-0 bg-[#080D1A] overflow-hidden select-none"
    >
      <canvas
        ref={baseCanvasRef}
        onPointerDown={handlePointerDown}
        onPointerMove={handlePointerMove}
        onPointerUp={handlePointerUp}
        onPointerLeave={() => setHoverInfo(null)}
        onWheel={handleWheel}
        className={`w-full h-full block ${
          pickMode !== 'auto' ? 'cursor-crosshair' : 'cursor-grab active:cursor-grabbing'
        }`}
      />
      <canvas
        ref={routeCanvasRef}
        aria-hidden="true"
        className="pointer-events-none absolute inset-0 w-full h-full block"
      />

      {/* Top-left compact map identity & pick mode toolbar */}
      <div className="absolute top-3 left-3 flex flex-wrap items-center gap-2 pointer-events-none">
        <div className="pointer-events-auto bg-[#0F172A]/95 border border-slate-800 rounded-md px-3 py-1.5 flex items-center gap-3">
          <div>
            <h1 className="text-sm font-semibold text-slate-50 leading-tight">{level.name}</h1>
            <p className="text-[11px] text-slate-400 leading-tight">
              {level.regionLabel} &middot;{' '}
              <span className="font-mono-num">
                {Math.round(level.mapX)}&times;{Math.round(level.mapZ)}m
              </span>
            </p>
          </div>
          {routeLoading && (
            <span className="text-[11px] font-mono-num text-sky-400">Routing...</span>
          )}
        </div>

        <div
          role="group"
          aria-label="Route endpoint selection mode"
          className="pointer-events-auto bg-[#0F172A]/95 border border-slate-800 rounded-md p-1 flex items-center gap-1"
        >
          <button
            type="button"
            onClick={() => onSetPickMode(pickMode === 'start' ? 'auto' : 'start')}
            className={`px-2 py-1 text-[11px] font-medium rounded transition-colors whitespace-nowrap cursor-pointer ${
              pickMode === 'start'
                ? 'bg-emerald-500 text-slate-950'
                : 'text-slate-300 hover:bg-slate-800'
            }`}
          >
            Set Start (A)
          </button>
          <button
            type="button"
            onClick={() => onSetPickMode(pickMode === 'goal' ? 'auto' : 'goal')}
            className={`px-2 py-1 text-[11px] font-medium rounded transition-colors whitespace-nowrap cursor-pointer ${
              pickMode === 'goal'
                ? 'bg-amber-500 text-slate-950'
                : 'text-slate-300 hover:bg-slate-800'
            }`}
          >
            Set Goal (B)
          </button>
        </div>
      </div>

      {/* Top-right layer toggles & zoom controls */}
      <div className="absolute top-3 right-3 flex items-center gap-2">
        <div
          role="group"
          aria-label="Map layer toggles"
          className="bg-[#0F172A]/95 border border-slate-800 rounded-md p-1 flex items-center gap-1"
        >
          <button
            type="button"
            onClick={() => setShowRoadOverlay((v) => !v)}
            aria-pressed={showRoadOverlay}
            className={`flex items-center gap-1 px-2 py-1 text-[11px] font-medium rounded transition-colors whitespace-nowrap cursor-pointer ${
              showRoadOverlay
                ? 'bg-sky-500/20 text-sky-300 border border-sky-500/40'
                : 'text-slate-400 hover:text-slate-200 hover:bg-slate-800 border border-transparent'
            }`}
          >
            <Navigation className="h-3 w-3" aria-hidden="true" />
            <span>RNAV Grid</span>
          </button>
          <button
            type="button"
            onClick={() => setShowZones((v) => !v)}
            aria-pressed={showZones}
            className={`flex items-center gap-1 px-2 py-1 text-[11px] font-medium rounded transition-colors whitespace-nowrap cursor-pointer ${
              showZones
                ? 'bg-slate-800 text-slate-100'
                : 'text-slate-500 hover:text-slate-300'
            }`}
          >
            <Layers className="h-3 w-3" aria-hidden="true" />
            <span>Zones</span>
          </button>
          <button
            type="button"
            onClick={() => setShowVehicles((v) => !v)}
            aria-pressed={showVehicles}
            className={`flex items-center gap-1 px-2 py-1 text-[11px] font-medium rounded transition-colors whitespace-nowrap cursor-pointer ${
              showVehicles
                ? 'bg-slate-800 text-slate-100'
                : 'text-slate-500 hover:text-slate-300'
            }`}
          >
            <Truck className="h-3 w-3" aria-hidden="true" />
            <span>Fleet</span>
          </button>
          <button
            type="button"
            onClick={() => setShowBlockers((v) => !v)}
            aria-pressed={showBlockers}
            className={`flex items-center gap-1 px-2 py-1 text-[11px] font-medium rounded transition-colors whitespace-nowrap cursor-pointer ${
              showBlockers
                ? 'bg-slate-800 text-slate-100'
                : 'text-slate-500 hover:text-slate-300'
            }`}
          >
            <AlertTriangle className="h-3 w-3" aria-hidden="true" />
            <span>Blockers</span>
          </button>
        </div>

        <div className="bg-[#0F172A]/95 border border-slate-800 rounded-md p-1 flex items-center gap-0.5">
          <button
            type="button"
            aria-label="Zoom in"
            onClick={() => setZoom((z) => Math.min(5.5, Number((z * 1.25).toFixed(2))))}
            className="p-1.5 text-slate-300 hover:text-white hover:bg-slate-800 rounded cursor-pointer"
          >
            <ZoomIn className="h-3.5 w-3.5" aria-hidden="true" />
          </button>
          <button
            type="button"
            aria-label="Zoom out"
            onClick={() => setZoom((z) => Math.max(0.75, Number((z / 1.25).toFixed(2))))}
            className="p-1.5 text-slate-300 hover:text-white hover:bg-slate-800 rounded cursor-pointer"
          >
            <ZoomOut className="h-3.5 w-3.5" aria-hidden="true" />
          </button>
          <button
            type="button"
            aria-label="Reset map view"
            onClick={() => {
              setZoom(1);
              setPan({ x: 0, y: 0 });
            }}
            className="p-1.5 text-slate-300 hover:text-white hover:bg-slate-800 rounded cursor-pointer"
          >
            <Maximize2 className="h-3.5 w-3.5" aria-hidden="true" />
          </button>
        </div>
      </div>

      {/* Bottom-left coordinate readout & legend */}
      <div className="absolute bottom-3 left-3 right-3 flex items-end justify-between gap-3 pointer-events-none">
        <div className="bg-[#0F172A]/95 border border-slate-800 rounded-md px-2.5 py-1.5 text-[11px] text-slate-300 flex items-center gap-3">
          {hoverInfo ? (
            <>
              <span className="font-medium text-slate-100">{hoverInfo.title}</span>
              <span className="text-slate-400">{hoverInfo.subtitle}</span>
              <span className="font-mono-num text-slate-400">
                X {hoverInfo.wx.toFixed(0)} &middot; Z {hoverInfo.wz.toFixed(0)}
              </span>
            </>
          ) : (
            <span className="text-slate-400 whitespace-nowrap">
              Click a zone to inspect &middot; Click terrain or use Set Start / Set Goal to route
            </span>
          )}
        </div>

        <div className="hidden lg:flex items-center gap-3 bg-[#0F172A]/95 border border-slate-800 rounded-md px-2.5 py-1.5 text-[11px] text-slate-400">
          <span className="flex items-center gap-1.5">
            <span className="h-2 w-2 rounded-full bg-[#38BDF8]" />
            Garage
          </span>
          <span className="flex items-center gap-1.5">
            <span className="h-2 w-2 rounded-full bg-[#10B981]" />
            Supply
          </span>
          <span className="flex items-center gap-1.5">
            <span className="h-2 w-2 rounded-full bg-[#F59E0B]" />
            Fuel
          </span>
          <span className="flex items-center gap-1.5">
            <span className="h-2 w-2 rotate-45 bg-[#10B981]" />
            Built
          </span>
          <span className="flex items-center gap-1.5">
            <span className="h-2 w-2 rotate-45 bg-[#EF4444]" />
            Blocked
          </span>
        </div>
      </div>

      {imageError && (
        <div className="absolute inset-0 flex items-center justify-center pointer-events-none">
          <div className="bg-slate-900/90 border border-slate-700 rounded-md px-4 py-2 text-xs text-slate-300">
            Map PNG unavailable for {level.id}; displaying vector coordinates and .rnav grid.
          </div>
        </div>
      )}
    </div>
  );
}
