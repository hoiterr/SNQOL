import { useEffect, useMemo, useRef, useState } from 'react';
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
  const canvasRef = useRef<HTMLCanvasElement | null>(null);

  const [size, setSize] = useState({ width: 800, height: 600 });
  const [zoom, setZoom] = useState(1);
  const [pan, setPan] = useState({ x: 0, y: 0 });
  const [imageEl, setImageEl] = useState<HTMLImageElement | null>(null);
  const [imageError, setImageError] = useState(false);

  const [showRoadOverlay, setShowRoadOverlay] = useState(false);
  const [showVehicles, setShowVehicles] = useState(true);
  const [showBlockers, setShowBlockers] = useState(true);
  const [showZones, setShowZones] = useState(true);

  const [hoverInfo, setHoverInfo] = useState<{
    title: string;
    subtitle: string;
    wx: number;
    wz: number;
  } | null>(null);

  const dragRef = useRef<{
    active: boolean;
    moved: boolean;
    startClientX: number;
    startClientY: number;
    origPanX: number;
    origPanY: number;
  }>({ active: false, moved: false, startClientX: 0, startClientY: 0, origPanX: 0, origPanY: 0 });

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
        // Paved / primary road
        px[o] = 56;
        px[o + 1] = 189;
        px[o + 2] = 248;
        px[o + 3] = 185;
      } else if (tier === 2) {
        // Dirt / trail
        px[o] = 245;
        px[o + 1] = 158;
        px[o + 2] = 11;
        px[o + 3] = 115;
      } else if (tier === 0) {
        // Water / impassable tint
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

  // ResizeObserver for crisp HiDPI canvas
  useEffect(() => {
    const el = containerRef.current;
    if (!el) return;
    const update = () => {
      const rect = el.getBoundingClientRect();
      setSize({
        width: Math.max(320, Math.floor(rect.width)),
        height: Math.max(320, Math.floor(rect.height)),
      });
    };
    update();
    const ro = new ResizeObserver(update);
    ro.observe(el);
    return () => ro.disconnect();
  }, []);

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

  // World <-> Screen projection helpers
  const getProjection = () => {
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
  };

  // Draw canvas frame
  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    canvas.width = Math.floor(size.width * dpr);
    canvas.height = Math.floor(size.height * dpr);
    const ctx = canvas.getContext('2d');
    if (!ctx) return;

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.fillStyle = '#080D1A';
    ctx.fillRect(0, 0, size.width, size.height);

    const { scale, worldToScreen, mapRect } = getProjection();

    // Draw subtle coordinate grid outside/behind map
    ctx.strokeStyle = 'rgba(30, 41, 59, 0.45)';
    ctx.lineWidth = 1;
    const gridStepWorld = 200;
    const halfX = level.mapX * 0.5;
    const halfZ = level.mapZ * 0.5;

    // Map border backdrop
    ctx.fillStyle = '#0F172A';
    ctx.fillRect(mapRect.left, mapRect.top, mapRect.width, mapRect.height);

    if (imageEl) {
      ctx.drawImage(imageEl, mapRect.left, mapRect.top, mapRect.width, mapRect.height);
      // Slight tactical darkening wash so markers & route line read cleanly
      ctx.fillStyle = 'rgba(8, 13, 26, 0.24)';
      ctx.fillRect(mapRect.left, mapRect.top, mapRect.width, mapRect.height);
    }

    // Subtle 200m tactical grid overlay inside map bounds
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

    // Optional .rnav road network overlay
    if (showRoadOverlay && roadMaskCanvas) {
      ctx.imageSmoothingEnabled = false;
      ctx.drawImage(roadMaskCanvas, mapRect.left, mapRect.top, mapRect.width, mapRect.height);
      ctx.imageSmoothingEnabled = true;
    }
    ctx.restore();

    // Crisp map perimeter frame
    ctx.strokeStyle = '#334155';
    ctx.lineWidth = 1;
    ctx.strokeRect(mapRect.left, mapRect.top, mapRect.width, mapRect.height);

    // Draw roadblocks / bridges
    if (showBlockers) {
      for (const rb of level.rnav.blockers) {
        const p = worldToScreen(rb.x, rb.z);
        const radPx = Math.max(8, rb.radius * scale);
        const isRepaired = finishedQuests.has(rb.questId);
        const isSelected =
          selectedFeature?.kind === 'blocker' && selectedFeature.blocker?.index === rb.index;

        ctx.save();
        ctx.beginPath();
        ctx.arc(p.x, p.y, radPx, 0, Math.PI * 2);
        ctx.fillStyle = isRepaired ? 'rgba(16, 185, 129, 0.14)' : 'rgba(239, 68, 68, 0.18)';
        ctx.fill();
        ctx.setLineDash(isRepaired ? [4, 3] : [3, 3]);
        ctx.strokeStyle = isRepaired ? '#10B981' : '#EF4444';
        ctx.lineWidth = isSelected ? 2.2 : 1.4;
        ctx.stroke();
        ctx.setLineDash([]);

        // Center diamond
        ctx.fillStyle = isRepaired ? '#10B981' : '#EF4444';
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

        // Compact labels for major POIs or when zoomed in (flip left near right canvas edge)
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
      ctx.strokeStyle = 'rgba(148, 163, 184, 0.5)';
      ctx.lineWidth = 1.4;
      ctx.beginPath();
      ctx.moveTo(sp.x, sp.y);
      ctx.lineTo(gp.x, gp.y);
      ctx.stroke();
      ctx.restore();
    }

    // Draw real .rnav road-following route polyline
    if (route && route.valid && route.points.length >= 2) {
      const pts = route.points.map((pt: RoutePoint) => worldToScreen(pt.x, pt.z));
      ctx.save();
      ctx.lineCap = 'round';
      ctx.lineJoin = 'round';

      // Dark outer casing for crisp legibility on any map terrain
      ctx.strokeStyle = 'rgba(8, 13, 26, 0.9)';
      ctx.lineWidth = 5.5;
      ctx.beginPath();
      ctx.moveTo(pts[0].x, pts[0].y);
      for (let i = 1; i < pts.length; i++) ctx.lineTo(pts[i].x, pts[i].y);
      ctx.stroke();

      // Primary route stroke
      ctx.strokeStyle = '#38BDF8';
      ctx.lineWidth = 2.8;
      ctx.beginPath();
      ctx.moveTo(pts[0].x, pts[0].y);
      for (let i = 1; i < pts.length; i++) ctx.lineTo(pts[i].x, pts[i].y);
      ctx.stroke();

      // Direction chevrons every ~65px along path
      let accum = 0;
      const step = 68;
      ctx.strokeStyle = '#E0F2FE';
      ctx.lineWidth = 1.6;
      for (let i = 1; i < pts.length; i++) {
        const a = pts[i - 1];
        const b = pts[i];
        const segLen = Math.hypot(b.x - a.x, b.y - a.y);
        if (segLen < 1) continue;
        const ux = (b.x - a.x) / segLen;
        const uy = (b.y - a.y) / segLen;
        const px = -uy;
        const py = ux;
        let d = step - accum;
        while (d < segLen) {
          const tx = a.x + ux * d;
          const ty = a.y + uy * d;
          ctx.beginPath();
          ctx.moveTo(tx - ux * 5.5 + px * 4, ty - uy * 5.5 + py * 4);
          ctx.lineTo(tx, ty);
          ctx.lineTo(tx - ux * 5.5 - px * 4, ty - uy * 5.5 - py * 4);
          ctx.stroke();
          d += step;
        }
        accum = (accum + segLen) % step;
      }
      ctx.restore();
    }

    // Draw Start (A) and Goal (B) pins
    const drawEndpoint = (pt: RouteEndpoint, tag: string, fill: string) => {
      const p = worldToScreen(pt.x, pt.z);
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
    };

    if (startPoint) drawEndpoint(startPoint, 'A', '#10B981');
    if (goalPoint) drawEndpoint(goalPoint, 'B', '#F59E0B');
  }, [
    size,
    zoom,
    pan,
    imageEl,
    level,
    visibleZones,
    showRoadOverlay,
    roadMaskCanvas,
    showVehicles,
    showBlockers,
    showZones,
    finishedQuests,
    selectedFeature,
    highlightedZoneId,
    startPoint,
    goalPoint,
    route,
  ]);

  const hitTest = (sx: number, sy: number): SelectedFeature | null => {
    const { worldToScreen } = getProjection();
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
  };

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

    const { screenToWorld } = getProjection();
    const wp = screenToWorld(sx, sy);
    const hit = hitTest(sx, sy);
    if (hit?.kind === 'zone' && hit.zone) {
      const cat = classifyZone(hit.zone);
      setHoverInfo({
        title: hit.zone.displayName,
        subtitle: ZONE_LABELS[cat],
        wx: hit.zone.x,
        wz: hit.zone.z,
      });
    } else if (hit?.kind === 'blocker' && hit.blocker) {
      setHoverInfo({
        title: hit.blocker.questName,
        subtitle: finishedQuests.has(hit.blocker.questId) ? 'Bridge / Roadblock (Repaired)' : 'Roadblock (Blocked)',
        wx: hit.blocker.x,
        wz: hit.blocker.z,
      });
    } else if (hit?.kind === 'vehicle' && hit.vehicle) {
      setHoverInfo({
        title: hit.vehicle.displayName,
        subtitle: `Fuel ${Math.round(hit.vehicle.fuel)}%`,
        wx: hit.vehicle.x,
        wz: hit.vehicle.z,
      });
    } else if (Math.abs(wp.x) <= level.mapX * 0.5 && Math.abs(wp.z) <= level.mapZ * 0.5) {
      setHoverInfo({
        title: level.name,
        subtitle: 'Terrain',
        wx: wp.x,
        wz: wp.z,
      });
    } else {
      setHoverInfo(null);
    }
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
      // Shift+click on a feature also sets it as route point immediately
      if (e.shiftKey) {
        if (hit.kind === 'zone' && hit.zone) {
          onMapPickPoint({ x: hit.zone.x, z: hit.zone.z, label: hit.zone.displayName });
        } else if (hit.kind === 'vehicle' && hit.vehicle) {
          onMapPickPoint({ x: hit.vehicle.x, z: hit.vehicle.z, label: hit.vehicle.displayName });
        } else if (hit.kind === 'blocker' && hit.blocker) {
          onMapPickPoint({ x: hit.blocker.x, z: hit.blocker.z, label: hit.blocker.questName });
        }
      }
      return;
    }

    if (hit && pickMode !== 'auto') {
      if (hit.kind === 'zone' && hit.zone) {
        onMapPickPoint({ x: hit.zone.x, z: hit.zone.z, label: hit.zone.displayName });
      } else if (hit.kind === 'vehicle' && hit.vehicle) {
        onMapPickPoint({ x: hit.vehicle.x, z: hit.vehicle.z, label: hit.vehicle.displayName });
      } else if (hit.kind === 'blocker' && hit.blocker) {
        onMapPickPoint({ x: hit.blocker.x, z: hit.blocker.z, label: hit.blocker.questName });
      }
      return;
    }

    const { screenToWorld } = getProjection();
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
      className="relative flex-1 min-w-0 min-h-0 bg-[#080D1A] overflow-hidden select-none"
    >
      <canvas
        ref={canvasRef}
        onPointerDown={handlePointerDown}
        onPointerMove={handlePointerMove}
        onPointerUp={handlePointerUp}
        onPointerLeave={() => setHoverInfo(null)}
        onWheel={handleWheel}
        className={`w-full h-full block ${
          pickMode !== 'auto' ? 'cursor-crosshair' : 'cursor-grab active:cursor-grabbing'
        }`}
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
            <span className="h-2 w-2 rounded-full bg-[#22D3EE]" />
            Gateway
          </span>
          <span className="flex items-center gap-1.5">
            <span className="h-2 w-2 rotate-45 bg-[#EF4444]" />
            Blocker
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
