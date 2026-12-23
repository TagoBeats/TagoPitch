// React port of the mockup Knob class (mockup/index.html): 270-degree sweep,
// bipolar knobs fill from the 12 o'clock detent, hardware look (variant B).
// Geometry is a 1:1 copy; interaction goes through the JUCE relay handle.

import { useEffect, useMemo, useRef, useState } from "react";
import type { ParamSpec } from "./params";
import type { ParamHandle } from "./bridge";
import ValueEntry from "./ValueEntry";
import knobCapUrl from "./assets/knob-fluted-rgba.png";

const SWEEP = 270; // degrees
const START = -135; // pointer angle at min

function polar(cx: number, cy: number, r: number, deg: number): [number, number] {
  const rad = ((deg - 90) * Math.PI) / 180;
  return [cx + r * Math.cos(rad), cy + r * Math.sin(rad)];
}

function arcPath(cx: number, cy: number, r: number, a0: number, a1: number): string {
  if (Math.abs(a1 - a0) < 0.01) return "";
  const [x0, y0] = polar(cx, cy, r, a0);
  const [x1, y1] = polar(cx, cy, r, a1);
  const large = Math.abs(a1 - a0) > 180 ? 1 : 0;
  const swp = a1 > a0 ? 1 : 0;
  return `M ${x0} ${y0} A ${r} ${r} 0 ${large} ${swp} ${x1} ${y1}`;
}

export default function Knob({ spec, param }: { spec: ParamSpec; param: ParamHandle }) {
  const [value, setValue] = useState(param.getScaled());
  const [dragging, setDragging] = useState(false);
  const [editing, setEditing] = useState(false);
  const drag = useRef({ startY: 0, startVal: 0, slack: 0 });

  // Re-read on mount: the host pushes the real value only after the page is up,
  // so the useState initialiser above can still be the plain default.
  useEffect(() => {
    setValue(param.getScaled());
    return param.subscribe(() => setValue(param.getScaled()));
  }, [param]);

  const set = (v: number, fine: boolean) => {
    v = Math.min(spec.max, Math.max(spec.min, v));
    // pitch_semitones stays int even with shift held; shift only refines
    // the drag translation (REQUIREMENTS.md 5.2)
    if (spec.step) v = Math.round(v / spec.step) * spec.step;
    else if (!fine) v = Math.round(v * 100) / 100;
    param.setScaled(v);
    setValue(v);
  };

  const range = spec.max - spec.min;

  const onPointerDown = (e: React.PointerEvent) => {
    // The number can be dragged like the knob but also double clicked, so there
    // the drag waits for 3 px and a shaky double click changes nothing.
    const onValue = (e.target as Element).closest(".knob-value") !== null;
    drag.current = { startY: e.clientY, startVal: value, slack: onValue ? 3 : 0 };
    setDragging(true);
    (e.target as Element).setPointerCapture(e.pointerId);
    param.dragStarted();
  };
  const onPointerMove = (e: React.PointerEvent) => {
    if (!(e.target as Element).hasPointerCapture?.(e.pointerId)) return;
    if (Math.abs(drag.current.startY - e.clientY) < drag.current.slack) return;
    drag.current.slack = 0;
    const fine = e.shiftKey;
    const px = fine ? 900 : 220; // pixels for full sweep
    set(drag.current.startVal + ((drag.current.startY - e.clientY) * range) / px, fine);
  };
  const onPointerUp = (e: React.PointerEvent) => {
    setDragging(false);
    (e.target as Element).releasePointerCapture?.(e.pointerId);
    param.dragEnded();
  };
  const onPointerCancel = (e: React.PointerEvent) => {
    setDragging(false);
    (e.target as Element).releasePointerCapture?.(e.pointerId);
    param.dragEnded();
  };
  const onDoubleClick = () => set(spec.def, false);
  const onValueDoubleClick = (e: React.MouseEvent) => {
    e.stopPropagation(); // the knob's own double click is the reset
    setEditing(true);
  };
  const commitTyped = (v: number) => {
    param.dragStarted();
    set(v, true);
    param.dragEnded();
  };

  const rootRef = useRef<HTMLDivElement>(null);
  useEffect(() => {
    // native listener: React's onWheel is passive, preventDefault needs this
    const el = rootRef.current;
    if (!el) return;
    const onWheel = (e: WheelEvent) => {
      e.preventDefault();
      const fine = e.shiftKey;
      const inc = spec.step || range / 48;
      set(param.getScaled() - Math.sign(e.deltaY) * (fine ? inc / 4 : inc), fine);
    };
    el.addEventListener("wheel", onWheel, { passive: false });
    return () => el.removeEventListener("wheel", onWheel);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [param, spec]);

  // ---- geometry, Hybrid V2 fluted knob cap ----
  const s = spec.size;
  const c = s / 2;
  const r = s / 2 - 7;
  const small = s < 80;
  const nTicks = small ? 12 : 24;
  const imgSize = (2 * r * 0.87) / 0.9802;
  const imgX = c - imgSize / 2;
  const imgY = c - imgSize / 2;

  const ticks = useMemo(() => {
    const out = [];
    for (let i = 0; i <= nTicks; i++) {
      const ang = START + (i / nTicks) * SWEEP;
      const major = i % (nTicks / 4) === 0;
      const [x1, y1] = polar(c, c, r + (major ? 1 : 2), ang);
      const [x2, y2] = polar(c, c, r + 5, ang);
      out.push(
        <line key={i} className="tick" x1={x1} y1={y1} x2={x2} y2={y2} strokeWidth={major ? 1.6 : 1} />
      );
    }
    return out;
  }, [c, r, nTicks]);

  const norm = (value - spec.min) / range;
  const ang = START + norm * SWEEP;
  const from = spec.bipolar ? 0 : START; // bipolar fills from 12 o'clock
  const [px0, py0] = polar(c, c, r * 0.36, ang);
  const [px1, py1] = polar(c, c, r * 0.64, ang);
  const [dx, dy] = polar(c, c, r, 0);

  return (
    <div
      className={"knob-unit" + (dragging ? " dragging" : "")}
      id={spec.label}
      ref={rootRef}
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={onPointerUp}
      onPointerCancel={onPointerCancel}
      onDoubleClick={onDoubleClick}
    >
      <svg width={s} height={s} viewBox={`0 0 ${s} ${s}`}>
        {ticks}
        <path className="track" d={arcPath(c, c, r, START, START + SWEEP)} strokeWidth={3} />
        <path
          className="fill"
          d={arcPath(c, c, r, Math.min(from, ang), Math.max(from, ang))}
          strokeWidth={3}
        />
        <image className="knob-cap" href={knobCapUrl} x={imgX} y={imgY} width={imgSize} height={imgSize} />
        {spec.bipolar && <circle className="detent" cx={dx} cy={dy - 4} r={1.6} />}
        <line className="pointer" x1={px0} y1={py0} x2={px1} y2={py1} strokeWidth={small ? 2.8 : 3.5} />
      </svg>
      <div className="knob-value" onDoubleClick={onValueDoubleClick}>
        {editing ? (
          <ValueEntry spec={spec} value={value} onCommit={commitTyped} onClose={() => setEditing(false)} />
        ) : (
          spec.fmt(value)
        )}
      </div>
      <div className="knob-label">{spec.label}</div>
    </div>
  );
}
