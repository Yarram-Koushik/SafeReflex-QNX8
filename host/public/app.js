const armCanvas = document.getElementById('armCanvas');
const armCtx = armCanvas.getContext('2d');
const histCanvas = document.getElementById('histCanvas');
const histCtx = histCanvas.getContext('2d');
const waveCanvas = document.getElementById('waveCanvas');
const waveCtx = waveCanvas.getContext('2d');
const histTooltip = document.getElementById('histTooltip');

const connPill = document.getElementById('connPill');
const connText = document.getElementById('connText');
const schedPill = document.getElementById('schedPill');
const schedText = document.getElementById('schedText');
const safetyPill = document.getElementById('safetyPill');
const uptimeVal = document.getElementById('uptimeVal');
const overrideBanner = document.getElementById('overrideBanner');
const overrideBannerText = document.getElementById('overrideBannerText');

const btnPatrol = document.getElementById('btnPatrol');
const btnObstacle = document.getElementById('btnObstacle');
const btnRtToggle = document.getElementById('btnRtToggle');
const btnStorm = document.getElementById('btnStorm');
const btnKillSensor = document.getElementById('btnKillSensor');
const btnKillAi = document.getElementById('btnKillAi');
const btnSpike = document.getElementById('btnSpike');
const btnReset = document.getElementById('btnReset');
const eventLog = document.getElementById('eventLog');

const stepResult1 = document.getElementById('stepResult1');
const stepResult2 = document.getElementById('stepResult2');
const stepResult3 = document.getElementById('stepResult3');

const ARM_L1 = 120;
const ARM_L2 = 100;
const ARM_R_MAX = ARM_L1 + ARM_L2; // 220 mm max reach
const FORCE_LIMIT_N = 4.5;
const MIN_CLEARANCE_MM = 10.0;
const BUDGET_US = 2500;

const SAFETY_MODES = [
  'NOMINAL',
  'SAFETY OVERRIDE ACTIVE',
  'FAULT ISOLATED · SAFE HOLD',
  'SAFETY OVERRIDE · RETRACT'
];

const HIST_LABELS = ['<25', '50', '100', '150', '250', '500', '1m', '2m', '5m', '10m', '20m', '20+'];
const HIST_RANGES = [
  '0–25 µs', '25–50 µs', '50–100 µs', '100–150 µs',
  '150–250 µs', '250–500 µs', '500–1,000 µs', '1,000–2,000 µs',
  '2,000–5,000 µs', '5–10 ms', '10–20 ms', '≥20 ms'
];

const nf = new Intl.NumberFormat('en-US');
const prefersReducedMotion = window.matchMedia('(prefers-reduced-motion: reduce)').matches;

let state = null;
let trail = [];
let jitterWave = [];
let aiWave = [];
let prevMode = -1;
let prevPids = {};
let prevRespawns = {};
let recoveryTimestamps = {};

let fifoJitterSample = null;
let otherJitterSample = null;
let preKillJitter = null;
let overridePulseStart = 0;
let overridePulseUntil = 0;

let armSize = { w: 680, h: 420, dpr: 1 };
let histSize = { w: 320, h: 158, dpr: 1 };
let waveSize = { w: 320, h: 158, dpr: 1 };
let histBarBoxes = [];

function setupHiDPICanvas(canvas, sizeObj, onResize) {
  const resize = () => {
    const rect = canvas.getBoundingClientRect();
    if (rect.width < 10 || rect.height < 10) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    sizeObj.w = Math.round(rect.width);
    sizeObj.h = Math.round(rect.height);
    sizeObj.dpr = dpr;
    canvas.width = Math.round(sizeObj.w * dpr);
    canvas.height = Math.round(sizeObj.h * dpr);
    onResize();
  };
  const ro = new ResizeObserver(resize);
  ro.observe(canvas);
  resize();
}

function addLog(msg, level = '') {
  const li = document.createElement('li');
  if (level) li.className = level;
  const now = new Date().toLocaleTimeString();
  li.textContent = `[${now}] ${msg}`;
  eventLog.prepend(li);
  while (eventLog.children.length > 40) {
    eventLog.removeChild(eventLog.lastChild);
  }
}

async function postCmd(payload) {
  try {
    const res = await fetch('/api/cmd', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(payload)
    });
    if (!res.ok) {
      addLog(`Command failed (${payload.action})`, 'warn');
    }
  } catch (err) {
    addLog(`Network error: ${err.message}`, 'crit');
  }
}

// Scale-to-fit engineering projection focused on the active surgical workspace
function getArmTransform(w, h) {
  const padL = 48;
  const padR = 24;
  const padT = 46; // Room for top override banner + X-axis mm ticks
  const padB = 72; // Room for bottom-left HUD + bottom-right 50 mm scale bar

  const availW = Math.max(180, w - padL - padR);
  const availH = Math.max(160, h - padT - padB);

  // Surgical workspace spans x: [-24, +224] (248 mm), y: [-124, +134] (258 mm)
  const scale = Math.min(availW / 248, availH / 258);
  const worldCenterX = 100;
  const worldCenterY = 5;
  const originX = Math.round(padL + availW / 2 - worldCenterX * scale);
  const originY = Math.round(padT + availH / 2 + worldCenterY * scale);
  return { originX, originY, scale, padL, padR, padT, padB };
}

function worldToCanvas(wx, wy, tf = getArmTransform(armSize.w, armSize.h)) {
  return [tf.originX + wx * tf.scale, tf.originY - wy * tf.scale];
}

function canvasToWorld(cx, cy, tf = getArmTransform(armSize.w, armSize.h)) {
  return [(cx - tf.originX) / tf.scale, (tf.originY - cy) / tf.scale];
}

// Original event listeners & IDs preserved
armCanvas.addEventListener('click', (e) => {
  const rect = armCanvas.getBoundingClientRect();
  const cx = e.clientX - rect.left;
  const cy = e.clientY - rect.top;
  const [wx, wy] = canvasToWorld(cx, cy);
  postCmd({ action: 'target', x: wx, y: wy });
  addLog(`Manual waypoint set -> (${wx.toFixed(1)}, ${wy.toFixed(1)}) mm`);
});

btnPatrol.addEventListener('click', () => {
  const next = !(state && state.auto_patrol);
  postCmd({ action: 'patrol', enabled: next });
});

btnObstacle.addEventListener('click', () => {
  const next = !(state && state.obstacle_active);
  postCmd({ action: 'obstacle', active: next, x: 140, y: 22, r: 22 });
});

btnRtToggle.addEventListener('click', () => {
  const next = !(state && state.rt_enabled);
  postCmd({ action: 'rt', enabled: next });
  addLog(next ? 'Switched reflex_core -> SCHED_FIFO (prio 55)' : 'Switched reflex_core -> SCHED_OTHER (prio 10)', next ? 'ok' : 'warn');
});

btnStorm.addEventListener('click', () => {
  const next = !(state && state.ai_storm_active);
  postCmd({ action: 'storm', enabled: next });
  addLog(next ? 'AI CPU Storm started (4 SCHED_OTHER threads)' : 'AI CPU Storm stopped', next ? 'warn' : 'ok');
});

let lastKillAt = 0;
btnKillSensor.addEventListener('click', () => {
  const now = Date.now();
  if (now - lastKillAt < 250) return;
  lastKillAt = now;
  preKillJitter = state ? state.last_jitter_us : 0;
  postCmd({ action: 'crash', target: 'sensor_rm' });
  addLog('Injected SIGKILL -> /dev/sr_force (sensor_rm)', 'crit');
});

btnKillAi.addEventListener('click', () => {
  const now = Date.now();
  if (now - lastKillAt < 250) return;
  lastKillAt = now;
  preKillJitter = state ? state.last_jitter_us : 0;
  postCmd({ action: 'crash', target: 'ai_planner' });
  addLog('Injected SIGKILL -> ai_planner', 'warn');
});

btnSpike.addEventListener('click', () => {
  const active = !!(state && state.extra_force_n > 0.1);
  const nextForce = active ? 0.0 : 6.0;
  postCmd({ action: 'spike', force: nextForce });
  addLog(!active ? 'Injected 6.0 N force spike' : 'Cleared force spike', !active ? 'warn' : 'ok');
});

btnReset.addEventListener('click', () => {
  postCmd({ action: 'reset' });
  jitterWave = [];
  aiWave = [];
  fifoJitterSample = null;
  otherJitterSample = null;
  stepResult1.textContent = 'RESULT: Toggle Storm + compare SCHED_FIFO vs SCHED_OTHER';
  stepResult3.textContent = 'RESULT: Spike force > 4.50 N to verify reflex retract';
  drawHistogram(new Array(12).fill(0));
  drawWaveform();
  addLog('Reset jitter & deadline counters');
});

function formatUptime(ms) {
  const s = Math.floor(ms / 1000);
  const m = Math.floor(s / 60);
  const rem = s % 60;
  return `${String(m).padStart(2, '0')}:${String(rem).padStart(2, '0')}`;
}

function distToSegment(px, py, ax, ay, bx, by) {
  const dx = bx - ax;
  const dy = by - ay;
  const l2 = dx * dx + dy * dy;
  if (l2 === 0) return Math.hypot(px - ax, py - ay);
  const t = Math.max(0, Math.min(1, ((px - ax) * dx + (py - ay) * dy) / l2));
  return Math.hypot(px - (ax + t * dx), py - (ay + t * dy));
}

function drawTaperedLink(ctx, x1, y1, x2, y2, w1, w2, fill, stroke) {
  const ang = Math.atan2(y2 - y1, x2 - x1);
  const nx = -Math.sin(ang);
  const ny = Math.cos(ang);

  ctx.save();
  ctx.beginPath();
  ctx.moveTo(x1 + nx * w1, y1 + ny * w1);
  ctx.lineTo(x2 + nx * w2, y2 + ny * w2);
  ctx.arc(x2, y2, w2, ang + Math.PI / 2, ang - Math.PI / 2, true);
  ctx.lineTo(x1 - nx * w1, y1 - ny * w1);
  ctx.arc(x1, y1, w1, ang - Math.PI / 2, ang + Math.PI / 2, true);
  ctx.closePath();

  ctx.fillStyle = fill;
  ctx.fill();
  ctx.strokeStyle = stroke;
  ctx.lineWidth = 1;
  ctx.stroke();
  ctx.restore();
}

// 3. Engineering Drawing Canvas
function drawArm(t) {
  const { w, h, dpr } = armSize;
  armCtx.save();
  armCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
  armCtx.clearRect(0, 0, w, h);

  const tf = getArmTransform(w, h);
  const [bx, by] = worldToCanvas(0, 0, tf);

  // 10 mm minor / 50 mm major grid anchored to world (0,0)
  const [minWx, maxWy] = canvasToWorld(tf.padL, tf.padT, tf);
  const [maxWx, minWy] = canvasToWorld(w - tf.padR, h - tf.padB + 12, tf);

  const xStart = Math.floor(minWx / 10) * 10;
  const xEnd = Math.ceil(maxWx / 10) * 10;
  const yStart = Math.floor(minWy / 10) * 10;
  const yEnd = Math.ceil(maxWy / 10) * 10;

  armCtx.lineWidth = 1;
  for (let gx = xStart; gx <= xEnd; gx += 10) {
    const [cx] = worldToCanvas(gx, 0, tf);
    const major = (gx % 50 === 0);
    armCtx.strokeStyle = major ? '#18202B' : '#10151D';
    armCtx.beginPath();
    armCtx.moveTo(Math.round(cx) + 0.5, tf.padT);
    armCtx.lineTo(Math.round(cx) + 0.5, h - 12);
    armCtx.stroke();
  }
  for (let gy = yStart; gy <= yEnd; gy += 10) {
    const [, cy] = worldToCanvas(0, gy, tf);
    const major = (gy % 50 === 0);
    armCtx.strokeStyle = major ? '#18202B' : '#10151D';
    armCtx.beginPath();
    armCtx.moveTo(tf.padL, Math.round(cy) + 0.5);
    armCtx.lineTo(w - tf.padR, Math.round(cy) + 0.5);
    armCtx.stroke();
  }

  // Axis borders & mm tick labels along left + top edges
  armCtx.strokeStyle = '#252E3A';
  armCtx.beginPath();
  armCtx.moveTo(tf.padL, tf.padT);
  armCtx.lineTo(w - tf.padR, tf.padT);
  armCtx.moveTo(tf.padL, tf.padT);
  armCtx.lineTo(tf.padL, h - tf.padB + 8);
  armCtx.stroke();

  armCtx.font = '400 12px "IBM Plex Mono", monospace';
  armCtx.fillStyle = '#7B8794';

  // Top X-axis mm ticks (0, 50, 100, 150, 200)
  armCtx.textAlign = 'center';
  armCtx.textBaseline = 'bottom';
  for (let gx = 0; gx <= 200; gx += 50) {
    const [cx] = worldToCanvas(gx, 0, tf);
    if (cx >= tf.padL + 12 && cx <= w - tf.padR - 12) {
      armCtx.fillText(`${gx}`, cx, tf.padT - 5);
    }
  }

  // Left Y-axis mm ticks (-150 .. +150, or 100 steps on compact height)
  const yStep = (h < 500) ? 100 : 50;
  armCtx.textAlign = 'right';
  armCtx.textBaseline = 'middle';
  for (let gy = -200; gy <= 200; gy += yStep) {
    const [, cy] = worldToCanvas(0, gy, tf);
    if (cy >= tf.padT + 10 && cy <= h - tf.padB) {
      armCtx.fillText(`${gy}`, tf.padL - 6, cy);
    }
  }

  // Bottom-right 50 mm scale bar
  const barPx = 50 * tf.scale;
  const sbRight = w - 18;
  const sbLeft = sbRight - barPx;
  const sbY = h - 18;
  armCtx.strokeStyle = '#9AA5B1';
  armCtx.lineWidth = 1.5;
  armCtx.beginPath();
  armCtx.moveTo(sbLeft, sbY - 4); armCtx.lineTo(sbLeft, sbY + 4);
  armCtx.moveTo(sbLeft, sbY); armCtx.lineTo(sbRight, sbY);
  armCtx.moveTo(sbRight, sbY - 4); armCtx.lineTo(sbRight, sbY + 4);
  armCtx.stroke();
  armCtx.fillStyle = '#9AA5B1';
  armCtx.textAlign = 'center';
  armCtx.textBaseline = 'bottom';
  armCtx.fillText('50 mm', (sbLeft + sbRight) / 2, sbY - 5);

  // Clip workspace geometry neatly inside the engineering plot area
  armCtx.save();
  armCtx.beginPath();
  armCtx.rect(tf.padL, tf.padT, w - tf.padL - tf.padR, h - tf.padT - 12);
  armCtx.clip();

  // Reachable workspace boundary arc (R_MAX = 220 mm)
  const reachPx = (ARM_R_MAX - 10) * tf.scale;
  armCtx.strokeStyle = '#2B3543';
  armCtx.lineWidth = 1.25;
  armCtx.setLineDash([6, 5]);
  armCtx.beginPath();
  armCtx.arc(bx, by, reachPx, -Math.PI * 0.58, Math.PI * 0.58);
  armCtx.stroke();
  armCtx.setLineDash([]);

  // Base pedestal at left-centre
  armCtx.fillStyle = '#151A22';
  armCtx.strokeStyle = '#313B49';
  armCtx.lineWidth = 1.5;
  armCtx.beginPath();
  armCtx.roundRect(bx - 24, by - 30, 30, 60, 5);
  armCtx.fill();
  armCtx.stroke();
  for (const dy of [-20, 20]) {
    armCtx.fillStyle = '#7B8794';
    armCtx.beginPath();
    armCtx.arc(bx - 15, by + dy, 2.5, 0, Math.PI * 2);
    armCtx.fill();
  }

  if (!t) {
    armCtx.restore();
    armCtx.restore();
    return;
  }

  const exW = ARM_L1 * Math.cos(t.theta1);
  const eyW = ARM_L1 * Math.sin(t.theta1);
  const [ex, ey] = worldToCanvas(exW, eyW, tf);
  const [tipX, tipY] = worldToCanvas(t.tip_x, t.tip_y, tf);
  const [tx, ty] = worldToCanvas(t.target_x, t.target_y, tf);

  // Tissue + dashed margin ring + leader line label (flips if arm overlaps)
  if (t.obstacle_active) {
    const [ox, oy] = worldToCanvas(t.obstacle_x, t.obstacle_y, tf);
    const rPx = t.obstacle_r * tf.scale;
    const safePx = (t.obstacle_r + MIN_CLEARANCE_MM) * tf.scale;

    armCtx.strokeStyle = 'rgba(154, 165, 177, 0.48)';
    armCtx.setLineDash([5, 4]);
    armCtx.lineWidth = 1.25;
    armCtx.beginPath();
    armCtx.arc(ox, oy, safePx, 0, Math.PI * 2);
    armCtx.stroke();
    armCtx.setLineDash([]);

    const grad = armCtx.createRadialGradient(ox, oy, 2, ox, oy, rPx);
    grad.addColorStop(0, 'rgba(229, 72, 77, 0.30)');
    grad.addColorStop(1, 'rgba(229, 72, 77, 0.08)');
    armCtx.fillStyle = grad;
    armCtx.beginPath();
    armCtx.arc(ox, oy, rPx, 0, Math.PI * 2);
    armCtx.fill();
    armCtx.strokeStyle = '#E5484D';
    armCtx.lineWidth = 1.5;
    armCtx.stroke();

    // Leader line to fixed spot outside ring; flip side if arm segments overlap
    const labelText = 'TISSUE BOUNDARY';
    armCtx.font = '500 12px "IBM Plex Sans", sans-serif';
    const textW = Math.ceil(armCtx.measureText(labelText).width);

    const rightAnchorX = ox + safePx + 24;
    const rightAnchorY = oy - safePx - 14;
    const leftAnchorX = ox - safePx - 24;
    const leftAnchorY = oy - safePx - 14;

    const rightClear = (rightAnchorX + textW + 12 < w - tf.padR)
      ? Math.min(
          distToSegment(rightAnchorX + textW / 2, rightAnchorY, bx, by, ex, ey),
          distToSegment(rightAnchorX + textW / 2, rightAnchorY, ex, ey, tipX, tipY)
        )
      : -1;
    const leftClear = (leftAnchorX - textW - 12 > tf.padL)
      ? Math.min(
          distToSegment(leftAnchorX - textW / 2, leftAnchorY, bx, by, ex, ey),
          distToSegment(leftAnchorX - textW / 2, leftAnchorY, ex, ey, tipX, tipY)
        )
      : -1;

    const useLeft = leftClear > rightClear;
    const dir = useLeft ? -1 : 1;
    const startX = ox + dir * (rPx * 0.72);
    const startY = oy - rPx * 0.72;
    const elbowX = ox + dir * (safePx + 14);
    const elbowY = oy - safePx - 14;
    const shelfX = elbowX + dir * (textW + 10);

    armCtx.strokeStyle = '#7B8794';
    armCtx.lineWidth = 1.25;
    armCtx.beginPath();
    armCtx.moveTo(startX, startY);
    armCtx.lineTo(elbowX, elbowY);
    armCtx.lineTo(shelfX, elbowY);
    armCtx.stroke();

    armCtx.fillStyle = '#E8ECF1';
    armCtx.textAlign = useLeft ? 'right' : 'left';
    armCtx.textBaseline = 'bottom';
    armCtx.fillText(labelText, elbowX + dir * 4, elbowY - 4);

    // Defer proximity dimension line & label until after arm links so text is never occluded
  }

  // Subtle motion trail
  if (trail.length > 1) {
    for (let i = 1; i < trail.length; i++) {
      const alpha = (i / trail.length) * 0.35;
      armCtx.strokeStyle = `rgba(76, 154, 255, ${alpha.toFixed(3)})`;
      armCtx.lineWidth = 1.25;
      armCtx.beginPath();
      armCtx.moveTo(trail[i - 1][0], trail[i - 1][1]);
      armCtx.lineTo(trail[i][0], trail[i][1]);
      armCtx.stroke();
    }
  }

  // Tapered steel links (#C9D1DB, dark outline) + Stitch clinical blue kinematic centerline
  drawTaperedLink(armCtx, bx, by, ex, ey, 11, 8, '#C9D1DB', '#5B6675');
  drawTaperedLink(armCtx, ex, ey, tipX, tipY, 8, 5.5, '#C9D1DB', '#5B6675');

  armCtx.save();
  armCtx.strokeStyle = 'rgba(76, 154, 255, 0.72)';
  armCtx.lineWidth = 1.5;
  armCtx.setLineDash([6, 4]);
  armCtx.beginPath();
  armCtx.moveTo(bx, by);
  armCtx.lineTo(ex, ey);
  armCtx.stroke();
  armCtx.setLineDash([]);
  armCtx.beginPath();
  armCtx.moveTo(ex, ey);
  armCtx.lineTo(tipX, tipY);
  armCtx.stroke();
  armCtx.restore();

  // Joints as ring + dot + live J1/J2 angle callouts
  for (const [jx, jy, r] of [[bx, by, 12], [ex, ey, 9.5]]) {
    armCtx.fillStyle = '#090C10';
    armCtx.strokeStyle = '#4C9AFF';
    armCtx.lineWidth = 2;
    armCtx.beginPath();
    armCtx.arc(jx, jy, r, 0, Math.PI * 2);
    armCtx.fill();
    armCtx.stroke();

    armCtx.fillStyle = '#A7C8FF';
    armCtx.beginPath();
    armCtx.arc(jx, jy, 3.8, 0, Math.PI * 2);
    armCtx.fill();
  }

  const j1Deg = ((t.theta1 || 0) * 180 / Math.PI).toFixed(1);
  const j2Deg = ((t.theta2 || 0) * 180 / Math.PI).toFixed(1);
  armCtx.font = '500 12px "IBM Plex Mono", monospace';
  armCtx.fillStyle = '#9AA5B4';
  armCtx.textAlign = 'center';
  armCtx.textBaseline = 'bottom';
  armCtx.fillText(`J1 ${j1Deg}°`, bx - 10, by - 34);
  armCtx.textBaseline = ey > by ? 'top' : 'bottom';
  armCtx.fillText(`J2 ${j2Deg}°`, ex, ey + (ey > by ? 15 : -15));

  // Target crosshair (24px) + thin dashed line to tip
  armCtx.strokeStyle = 'rgba(154, 165, 177, 0.45)';
  armCtx.lineWidth = 1;
  armCtx.setLineDash([3, 3]);
  armCtx.beginPath();
  armCtx.moveTo(tipX, tipY);
  armCtx.lineTo(tx, ty);
  armCtx.stroke();
  armCtx.setLineDash([]);

  armCtx.strokeStyle = '#3DB77A';
  armCtx.lineWidth = 1.75;
  armCtx.beginPath();
  armCtx.arc(tx, ty, 8, 0, Math.PI * 2);
  armCtx.moveTo(tx - 12, ty); armCtx.lineTo(tx + 12, ty);
  armCtx.moveTo(tx, ty - 12); armCtx.lineTo(tx, ty + 12);
  armCtx.stroke();

  // 1-second ring pulse on tool tip during safety override (no floating pill)
  const nowMs = performance.now();
  if (nowMs < overridePulseUntil) {
    const progress = prefersReducedMotion ? 0.5 : ((nowMs - overridePulseStart) % 1000) / 1000;
    const ringR = 11 + progress * 20;
    const alpha = Math.max(0.15, 1 - progress);
    armCtx.strokeStyle = `rgba(229, 72, 77, ${alpha.toFixed(2)})`;
    armCtx.lineWidth = 2;
    armCtx.beginPath();
    armCtx.arc(tipX, tipY, ringR, 0, Math.PI * 2);
    armCtx.stroke();
  }

  // Tool tip: brand blue, red when risk > 75% or disconnected
  const highRisk = (t.ai_risk_score || 0) > 0.75 || !t.sensor_connected;
  armCtx.fillStyle = highRisk ? '#E5484D' : '#4C9AFF';
  armCtx.beginPath();
  armCtx.arc(tipX, tipY, 7.5, 0, Math.PI * 2);
  armCtx.fill();
  armCtx.strokeStyle = '#E8ECF1';
  armCtx.lineWidth = 1.75;
  armCtx.stroke();

  // CAD Proximity dimension line + label drawn above links & avoids forearm side
  if (t.obstacle_active) {
    const [ox, oy] = worldToCanvas(t.obstacle_x, t.obstacle_y, tf);
    const rPx = t.obstacle_r * tf.scale;
    const dx = tipX - ox;
    const dy = tipY - oy;
    const distPx = Math.hypot(dx, dy);
    if (distPx > 4) {
      const ux = dx / distPx;
      const uy = dy / distPx;
      const edgeX = ox + ux * rPx;
      const edgeY = oy + uy * rPx;
      const nx = -uy;
      const ny = ux;

      armCtx.strokeStyle = '#9AA5B1';
      armCtx.lineWidth = 1;
      armCtx.beginPath();
      armCtx.moveTo(edgeX, edgeY);
      armCtx.lineTo(tipX, tipY);
      armCtx.moveTo(edgeX + nx * 4, edgeY + ny * 4);
      armCtx.lineTo(edgeX - nx * 4, edgeY - ny * 4);
      armCtx.moveTo(tipX + nx * 4, tipY + ny * 4);
      armCtx.lineTo(tipX - nx * 4, tipY - ny * 4);
      armCtx.stroke();

      const minPx = MIN_CLEARANCE_MM * tf.scale;
      const mx = ox + ux * (rPx + minPx);
      const my = oy + uy * (rPx + minPx);
      armCtx.strokeStyle = '#E8ECF1';
      armCtx.lineWidth = 1.5;
      armCtx.beginPath();
      armCtx.moveTo(mx + nx * 5, my + ny * 5);
      armCtx.lineTo(mx - nx * 5, my - ny * 5);
      armCtx.stroke();

      // Choose the normal side farther from the forearm segment so label stays clear
      const midBaseX = (edgeX + tipX) / 2;
      const midBaseY = (edgeY + tipY) / 2;
      const posClear = distToSegment(midBaseX + nx * 22, midBaseY + ny * 22, ex, ey, tipX, tipY);
      const negClear = distToSegment(midBaseX - nx * 22, midBaseY - ny * 22, ex, ey, tipX, tipY);
      const sgn = posClear >= negClear ? 1 : -1;

      const midX = midBaseX + sgn * nx * 22;
      const midY = midBaseY + sgn * ny * 22;
      const dimLabel = `${t.proximity_mm.toFixed(1)} mm`;
      armCtx.font = '500 12px "IBM Plex Mono", monospace';
      const dw = Math.ceil(armCtx.measureText(dimLabel).width) + 10;
      armCtx.fillStyle = 'rgba(11, 14, 19, 0.94)';
      armCtx.fillRect(midX - dw / 2, midY - 9, dw, 18);
      armCtx.fillStyle = t.proximity_mm <= MIN_CLEARANCE_MM ? '#E5484D' : '#E8ECF1';
      armCtx.textAlign = 'center';
      armCtx.textBaseline = 'middle';
      armCtx.fillText(dimLabel, midX, midY);

      if (distPx > rPx + minPx + 14) {
        const txM = mx - sgn * nx * 26;
        const tyM = my - sgn * ny * 26;
        armCtx.font = '400 12px "IBM Plex Mono", monospace';
        armCtx.fillStyle = '#9AA5B1';
        armCtx.fillText('min 10', txM, tyM);
      }
    }
  }

  armCtx.restore(); // End plot area clip

  armCtx.restore();
}

function niceLinearStep(rawStep) {
  if (rawStep <= 1) return 1;
  const pow = Math.pow(10, Math.floor(Math.log10(rawStep)));
  const frac = rawStep / pow;
  if (frac <= 1) return 1 * pow;
  if (frac <= 2) return 2 * pow;
  if (frac <= 5) return 5 * pow;
  return 10 * pow;
}

// 4. Histogram: linear y-axis with 4 ticks starting at 0, every bucket label, budget label ABOVE plot
function drawHistogram(hist) {
  const { w, h, dpr } = histSize;
  histCtx.save();
  histCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
  histCtx.clearRect(0, 0, w, h);
  histBarBoxes = [];

  if (!hist || hist.length === 0) {
    histCtx.restore();
    return;
  }

  const padL = 40;
  const padR = 8;
  const padT = 20; // Reserved above plot for 2,500 µs budget label
  const padB = 34; // Diagonal 12px labels for all 12 buckets
  const plotW = Math.max(48, w - padL - padR);
  const plotH = Math.max(40, h - padT - padB);

  const rawMax = Math.max(3, ...hist);
  const step = niceLinearStep(rawMax / 3);
  const yMax = step * 3;

  // 4 linear y-axis ticks starting at 0
  histCtx.font = '400 12px "IBM Plex Mono", monospace';
  histCtx.textAlign = 'right';
  histCtx.textBaseline = 'middle';
  for (let i = 0; i <= 3; i++) {
    const val = i * step;
    const y = padT + plotH - (val / yMax) * plotH;
    histCtx.strokeStyle = (i === 0) ? '#27303C' : '#192029';
    histCtx.lineWidth = 1;
    histCtx.beginPath();
    histCtx.moveTo(padL, Math.round(y) + 0.5);
    histCtx.lineTo(padL + plotW, Math.round(y) + 0.5);
    histCtx.stroke();

    const lbl = val >= 1000 ? `${(val / 1000).toFixed(val % 1000 === 0 ? 0 : 1)}k` : String(val);
    histCtx.fillStyle = '#7B8794';
    histCtx.fillText(lbl, padL - 6, y);
  }

  const barW = plotW / hist.length;
  hist.forEach((v, i) => {
    const bh = v > 0 ? Math.max(2, (v / yMax) * plotH) : 0;
    const x = padL + i * barW;
    const y = padT + plotH - bh;
    const bx = x + 2;
    const bw = Math.max(3, barW - 4);

    // Within 2,500 µs (<= 2ms buckets) = ok green; over budget = crit red
    histCtx.fillStyle = i <= 7 ? '#3DB77A' : '#E5484D';
    if (bh > 0) {
      histCtx.fillRect(bx, y, bw, bh);
    }
    histBarBoxes.push({ x: bx, y: padT, w: bw, h: plotH, count: v, range: HIST_RANGES[i] });

    // Show every bucket label (abbreviated, 12px, diagonal so none collide)
    histCtx.save();
    histCtx.translate(x + barW / 2, padT + plotH + 6);
    histCtx.rotate(-0.62);
    histCtx.fillStyle = '#7B8794';
    histCtx.font = '400 12px "IBM Plex Mono", monospace';
    histCtx.textAlign = 'right';
    histCtx.textBaseline = 'middle';
    histCtx.fillText(HIST_LABELS[i], 0, 0);
    histCtx.restore();
  });

  // Full-height budget line with label ABOVE plot, never over bars
  const budgetX = padL + 8.17 * barW;
  histCtx.strokeStyle = '#9AA5B1';
  histCtx.lineWidth = 1.25;
  histCtx.setLineDash([4, 3]);
  histCtx.beginPath();
  histCtx.moveTo(budgetX, padT);
  histCtx.lineTo(budgetX, padT + plotH);
  histCtx.stroke();
  histCtx.setLineDash([]);

  histCtx.fillStyle = '#E8ECF1';
  histCtx.font = '500 12px "IBM Plex Mono", monospace';
  histCtx.textAlign = 'center';
  histCtx.textBaseline = 'bottom';
  const lblX = Math.min(padL + plotW - 34, Math.max(padL + 34, budgetX));
  histCtx.fillText('2,500 µs', lblX, padT - 3);

  histCtx.restore();
}

histCanvas.addEventListener('mousemove', (e) => {
  const rect = histCanvas.getBoundingClientRect();
  const mx = e.clientX - rect.left;
  const hit = histBarBoxes.find((b) => mx >= b.x && mx <= b.x + b.w);
  if (!hit) {
    histTooltip.hidden = true;
    return;
  }
  histTooltip.hidden = false;
  histTooltip.textContent = `${hit.range}: ${nf.format(hit.count)}`;
  histTooltip.style.left = `${Math.min(rect.width - 135, Math.max(8, mx - 40))}px`;
  histTooltip.style.top = '28px';
});

histCanvas.addEventListener('mouseleave', () => {
  histTooltip.hidden = true;
});

function percentile99(arr) {
  if (!arr.length) return 0;
  const sorted = [...arr].sort((a, b) => a - b);
  return sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * 0.99))];
}

// 5. Waveform: y-range = p99 * 1.2, ▲ clip markers, aligned left edges, shared "last 10 s" axis, 1.5px lines
function drawWaveform() {
  const { w, h, dpr } = waveSize;
  waveCtx.save();
  waveCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
  waveCtx.clearRect(0, 0, w, h);

  const padL = 52; // Aligned left edge for both panels
  const padR = 8;
  const padT = 12;
  const padB = 22;
  const gap = 14;
  const plotW = Math.max(48, w - padL - padR);
  const totalH = Math.max(60, h - padT - padB - gap);
  const topH = Math.floor(totalH * 0.54);
  const botH = totalH - topH;
  const topY0 = padT;
  const botY0 = padT + topH + gap;

  const p99Jitter = state ? Math.max(200, state.p99_jitter_us || 0) : 1000;
  const aiMsArr = aiWave.map((u) => u / 1000);
  const p99AiMs = Math.max(0.5, percentile99(aiMsArr));

  const drawPanel = (y0, pH, arr, color, yMax, unit, budgetVal) => {
    // Frame
    waveCtx.strokeStyle = '#1E252E';
    waveCtx.lineWidth = 1;
    waveCtx.strokeRect(padL + 0.5, y0 + 0.5, plotW - 1, pH - 1);

    // Y ticks (12px mono)
    waveCtx.font = '400 12px "IBM Plex Mono", monospace';
    waveCtx.fillStyle = '#7B8794';
    waveCtx.textAlign = 'right';
    waveCtx.textBaseline = 'middle';
    const topLbl = unit === 'µs'
      ? (yMax >= 1000 ? `${(yMax / 1000).toFixed(1)}k` : `${Math.round(yMax)}`)
      : `${yMax.toFixed(1)}`;
    waveCtx.fillText(topLbl, padL - 6, y0 + 7);
    waveCtx.fillText('0', padL - 6, y0 + pH - 5);

    // Unit tag vertically centered on far left
    waveCtx.textAlign = 'left';
    waveCtx.fillStyle = '#9AA5B1';
    waveCtx.fillText(unit, 2, y0 + pH / 2);

    // Budget line + left-pinned label on small #0F1318 background
    if (budgetVal !== null && budgetVal <= yMax) {
      const cy = y0 + pH - (budgetVal / yMax) * pH;
      waveCtx.strokeStyle = 'rgba(229, 72, 77, 0.55)';
      waveCtx.setLineDash([4, 3]);
      waveCtx.beginPath();
      waveCtx.moveTo(padL, cy);
      waveCtx.lineTo(padL + plotW, cy);
      waveCtx.stroke();
      waveCtx.setLineDash([]);

      const bText = '2,500 µs';
      waveCtx.font = '500 12px "IBM Plex Mono", monospace';
      const bw = Math.ceil(waveCtx.measureText(bText).width) + 8;
      const by = Math.max(y0 + 1, Math.min(y0 + pH - 17, cy - 8));
      waveCtx.fillStyle = '#0F1318';
      waveCtx.fillRect(padL + 4, by, bw, 16);
      waveCtx.fillStyle = '#E5484D';
      waveCtx.textAlign = 'left';
      waveCtx.textBaseline = 'middle';
      waveCtx.fillText(bText, padL + 8, by + 8);
    }

    if (arr.length > 1) {
      waveCtx.strokeStyle = color;
      waveCtx.lineWidth = 1.5;
      waveCtx.beginPath();
      let maxClip = null;
      let maxClipX = padL;
      arr.forEach((v, idx) => {
        const x = padL + (idx / Math.max(1, arr.length - 1)) * plotW;
        const clamped = Math.min(v, yMax);
        const y = y0 + pH - (clamped / yMax) * (pH - 4) - 2;
        if (v > yMax && (maxClip === null || v > maxClip)) {
          maxClip = v;
          maxClipX = x;
        }
        if (idx === 0) waveCtx.moveTo(x, y);
        else waveCtx.lineTo(x, y);
      });
      waveCtx.stroke();

      // ▲ clip marker + printed value at top edge for values > p99 * 1.2
      if (maxClip !== null) {
        const valStr = unit === 'µs' ? `▲ ${nf.format(Math.round(maxClip))} µs` : `▲ ${maxClip.toFixed(1)} ms`;
        waveCtx.font = '500 12px "IBM Plex Mono", monospace';
        const vw = Math.ceil(waveCtx.measureText(valStr).width) + 8;
        const px = Math.min(padL + plotW - vw - 2, Math.max(padL + 2, maxClipX - vw / 2));
        waveCtx.fillStyle = '#0F1318';
        waveCtx.fillRect(px, y0 + 2, vw, 16);
        waveCtx.fillStyle = color;
        waveCtx.textAlign = 'center';
        waveCtx.textBaseline = 'middle';
        waveCtx.fillText(valStr, px + vw / 2, y0 + 10);
      }
    }
  };

  drawPanel(topY0, topH, jitterWave, '#4C9AFF', p99Jitter * 1.2, 'µs', BUDGET_US);
  drawPanel(botY0, botH, aiMsArr, '#9AA5B1', p99AiMs * 1.2, 'ms', null);

  // Shared "last 10 s" x-axis
  waveCtx.fillStyle = '#7B8794';
  waveCtx.font = '400 12px "IBM Plex Mono", monospace';
  waveCtx.textBaseline = 'top';
  if (plotW > 175) {
    waveCtx.textAlign = 'left';
    waveCtx.fillText('-10 s', padL, botY0 + botH + 5);
    waveCtx.textAlign = 'center';
    waveCtx.fillText('last 10 s', padL + plotW / 2, botY0 + botH + 5);
    waveCtx.textAlign = 'right';
    waveCtx.fillText('now', padL + plotW, botY0 + botH + 5);
  } else {
    waveCtx.textAlign = 'center';
    waveCtx.fillText('last 10 s', padL + plotW / 2, botY0 + botH + 5);
  }

  waveCtx.restore();
}

function renderProcs(procs) {
  if (!procs) return;
  const now = Date.now();
  const rows = [
    ['sensor_rm', '/dev/sr_force', procs.sensor_rm, false],
    ['actuator_rm', '/dev/sr_servo', procs.actuator_rm, false],
    ['reflex_core', 'safereflex/reflex', procs.reflex_core, false],
    ['ai_planner', 'safereflex/ai', procs.ai_planner, true]
  ];

  for (const [name, , p] of rows) {
    if (!p) continue;
    const recUs = p.recovery_us ?? p.last_recovery_us ?? 0;
    if (prevRespawns[name] !== undefined && p.respawns > prevRespawns[name]) {
      recoveryTimestamps[name] = now;
      const deltaUs = preKillJitter !== null && state ? Math.max(0, state.last_jitter_us - preKillJitter) : null;
      if (name === 'ai_planner') {
        stepResult2.textContent = `RESULT: ai_planner killed → reflex_core unaffected${deltaUs !== null ? `, jitter Δ +${nf.format(deltaUs)} µs` : ''}`;
      } else {
        stepResult2.textContent = `RESULT: ${name} respawned in ${(recUs / 1000).toFixed(1)} ms · 0 OS crash`;
      }
    }
    prevRespawns[name] = p.respawns;

    if (prevPids[name] && prevPids[name] !== p.pid && p.pid > 0) {
      addLog(`ha_guardian respawned ${name} (PID ${prevPids[name]} -> ${p.pid}) in ${(recUs / 1000).toFixed(2)} ms`, 'ok');
    }
    prevPids[name] = p.pid;
  }

  const tbody = document.getElementById('procBody');
  tbody.innerHTML = rows.map(([name, role, p, isolated]) => {
    const alive = p && p.alive;
    const hasRespawned = p && p.respawns > 0;
    const recUs = p ? (p.recovery_us ?? p.last_recovery_us ?? 0) : 0;
    const statusCls = alive ? 'status-alive' : (hasRespawned ? 'status-respawn' : 'status-dead');
    const statusLabel = alive ? 'ALIVE' : (hasRespawned ? 'RESPAWNING' : 'DEAD');

    let recText = '—';
    if (recUs) {
      const ago = recoveryTimestamps[name]
        ? `${((now - recoveryTimestamps[name]) / 1000).toFixed(0)}s · `
        : '';
      recText = `${ago}${(recUs / 1000).toFixed(1)}ms`;
    }

    return `<tr>
      <td><code>${name}</code>${isolated ? '<span class="iso-badge">ISOLATED</span>' : ''}</td>
      <td>${role}</td>
      <td class="num mono">${p ? p.pid : '-'}</td>
      <td class="num mono">${p ? p.prio : '-'}</td>
      <td><span class="status-tag ${statusCls}"><span class="status-dot" aria-hidden="true"></span>${statusLabel}</span></td>
      <td class="num mono ${hasRespawned ? 'respawn-warn' : ''}">${p ? nf.format(p.respawns) : 0}</td>
      <td class="num mono">${recText}</td>
    </tr>`;
  }).join('');
}

function setSwitchState(btn, checked, warnActive = false) {
  btn.setAttribute('aria-checked', checked ? 'true' : 'false');
  btn.classList.toggle('warn-switch', warnActive);
}

function updateUI(t) {
  state = t;
  uptimeVal.textContent = formatUptime(t.uptime_ms || 0);

  const schedDot = schedPill.querySelector('.dot');
  schedDot.className = `dot ${t.rt_enabled ? 'dot-ok' : 'dot-warn'}`;
  schedText.textContent = t.rt_enabled ? `SCHED_FIFO ${t.reflex_prio}` : `SCHED_OTHER ${t.reflex_prio}`;

  const modeName = SAFETY_MODES[t.safety_mode] || 'UNKNOWN';
  safetyPill.querySelector('.state-label').textContent = modeName;
  safetyPill.className = `state-pill ${t.safety_mode === 0 ? 'state-nominal' : (t.safety_mode === 2 ? 'state-crit' : 'state-warn')}`;

  // Full-width top override banner + 1-second ring pulse on tip
  if (t.safety_mode !== 0) {
    overrideBanner.hidden = false;
    overrideBannerText.textContent = modeName;
    if (prevMode === 0 || performance.now() >= overridePulseUntil) {
      overridePulseStart = performance.now();
      overridePulseUntil = overridePulseStart + 1000;
    }
  } else {
    overrideBanner.hidden = true;
  }

  if (prevMode !== t.safety_mode && prevMode !== -1) {
    addLog(`Safety state -> ${modeName}`, t.safety_mode === 2 ? 'crit' : (t.safety_mode === 0 ? 'ok' : 'warn'));
  }
  prevMode = t.safety_mode;

  setSwitchState(btnPatrol, !!t.auto_patrol);
  setSwitchState(btnObstacle, !!t.obstacle_active);
  setSwitchState(btnRtToggle, !!t.rt_enabled);
  setSwitchState(btnStorm, !!t.ai_storm_active, !!t.ai_storm_active);

  const isSpikeOn = (t.extra_force_n || 0) > 0.1;
  btnSpike.textContent = isSpikeOn ? 'Clear Force Spike' : 'Force Spike (6.0 N)';
  btnSpike.classList.toggle('active', isSpikeOn);

  // HUD bars (bottom-left): exact values & threshold colors
  const forceN = t.force_n || 0;
  const forcePct = Math.min(100, (forceN / 6.0) * 100);
  const forceBar = document.getElementById('forceBar');
  document.getElementById('forceVal').textContent = `${forceN.toFixed(2)} N`;
  forceBar.style.width = `${forcePct}%`;
  forceBar.style.backgroundColor = forceN >= FORCE_LIMIT_N ? 'var(--crit)' : (forceN >= 3.2 ? 'var(--warn)' : 'var(--ok)');

  const proxEl = document.getElementById('proxVal');
  const proxBar = document.getElementById('proxBar');
  if (t.obstacle_active) {
    const prox = t.proximity_mm;
    proxEl.textContent = `${prox.toFixed(1)} mm`;
    const dangerPct = Math.max(0, Math.min(100, ((50 - prox) / 50) * 100));
    proxBar.style.width = `${dangerPct}%`;
    proxBar.style.backgroundColor = prox <= MIN_CLEARANCE_MM ? 'var(--crit)' : (prox <= 18 ? 'var(--warn)' : 'var(--ok)');
  } else {
    proxEl.textContent = 'CLEAR';
    proxBar.style.width = '0%';
    proxBar.style.backgroundColor = 'var(--ok)';
  }

  const riskPct = Math.max(0, Math.min(100, Math.round((t.ai_risk_score || 0) * 100)));
  const riskBar = document.getElementById('riskBar');
  document.getElementById('riskVal').textContent = `${riskPct}%`;
  riskBar.style.width = `${riskPct}%`;
  riskBar.style.backgroundColor = riskPct > 75 ? 'var(--crit)' : (riskPct >= 40 ? 'var(--warn)' : 'var(--ok)');

  // KPI cards: neutral numbers, state colour only on small dot marker
  const p50El = document.getElementById('kpiP50');
  p50El.textContent = `${nf.format(t.p50_jitter_us)} µs`;
  p50El.className = `kpi-val mono ${t.p50_jitter_us > BUDGET_US ? 'state-warn' : ''}`;

  const p99El = document.getElementById('kpiP99');
  p99El.textContent = `${nf.format(t.p99_jitter_us)} µs`;
  p99El.className = `kpi-val mono ${t.p99_jitter_us > 16000 ? 'state-crit' : (t.p99_jitter_us > BUDGET_US ? 'state-warn' : '')}`;

  const maxEl = document.getElementById('kpiMax');
  maxEl.textContent = `${nf.format(t.max_jitter_us)} µs`;
  maxEl.className = `kpi-val mono ${t.max_jitter_us > 16000 ? 'state-crit' : (t.max_jitter_us > BUDGET_US ? 'state-warn' : '')}`;

  const totalCycles = Math.max(1, t.total_cycles || 0);
  const missed = t.missed_deadlines || 0;
  const missedPct = ((missed / totalCycles) * 100).toFixed(1);
  const missedEl = document.getElementById('kpiMissed');
  missedEl.textContent = nf.format(missed);
  missedEl.className = `kpi-val mono ${missed > 0 ? 'state-crit' : 'state-ok'}`;
  document.getElementById('kpiMissedSub').textContent = `${nf.format(missed)} of ${nf.format(totalCycles)} cycles (${missedPct}%)`;

  const overrides = t.safe_overrides || 0;
  const ovPct = ((overrides / totalCycles) * 100).toFixed(1);
  const ovEl = document.getElementById('kpiOverrides');
  ovEl.textContent = nf.format(overrides);
  ovEl.className = `kpi-val mono ${t.safety_mode !== 0 ? 'state-warn' : ''}`;
  document.getElementById('kpiOverridesSub').textContent = `${ovPct}% of cycles`;

  const ipcTotal = t.ipc_msg_count || 0;
  const ipcPerCycle = (ipcTotal / totalCycles).toFixed(1);
  document.getElementById('kpiIpc').textContent = `${ipcPerCycle} / cyc`;
  document.getElementById('kpiIpcSub').textContent = `${nf.format(ipcTotal)} total messages`;

  if (t.ai_storm_active) {
    if (t.rt_enabled) {
      fifoJitterSample = t.p50_jitter_us;
      stepResult1.textContent = otherJitterSample !== null
        ? `RESULT: Storm p50 — SCHED_FIFO ${nf.format(fifoJitterSample)} µs vs SCHED_OTHER ${nf.format(otherJitterSample)} µs`
        : `RESULT: Storm under SCHED_FIFO 55 — p50 ${nf.format(fifoJitterSample)} µs (${nf.format(missed)} missed)`;
    } else {
      otherJitterSample = t.p50_jitter_us;
      stepResult1.textContent = fifoJitterSample !== null
        ? `RESULT: Storm p50 — SCHED_OTHER ${nf.format(otherJitterSample)} µs vs SCHED_FIFO ${nf.format(fifoJitterSample)} µs`
        : `RESULT: Storm under SCHED_OTHER 10 — p50 ${nf.format(otherJitterSample)} µs (${nf.format(missed)} missed)`;
    }
  }

  if (isSpikeOn || t.safety_mode === 3) {
    stepResult3.textContent = `RESULT: Force ${forceN.toFixed(2)} N > 4.50 N → ${modeName}`;
  } else if (t.safety_mode === 0 && stepResult3.textContent.includes('SAFETY OVERRIDE')) {
    stepResult3.textContent = `RESULT: Cleared → ${modeName} (${forceN.toFixed(2)} N)`;
  }

  const tf = getArmTransform(armSize.w, armSize.h);
  const [tipX, tipY] = worldToCanvas(t.tip_x, t.tip_y, tf);
  trail.push([tipX, tipY]);
  if (trail.length > 55) trail.shift();

  jitterWave.push(t.last_jitter_us);
  if (jitterWave.length > 100) jitterWave.shift();
  aiWave.push(t.ai_cycles_us || 0);
  if (aiWave.length > 100) aiWave.shift();

  drawArm(t);
  drawHistogram(t.jitter_hist);
  drawWaveform();
  renderProcs(t.procs);
}

setupHiDPICanvas(armCanvas, armSize, () => drawArm(state));
setupHiDPICanvas(histCanvas, histSize, () => drawHistogram(state ? state.jitter_hist : null));
setupHiDPICanvas(waveCanvas, waveSize, () => drawWaveform());

const es = new EventSource('/events');
es.addEventListener('status', (e) => {
  const data = JSON.parse(e.data);
  if (data.qnxConnected) {
    connPill.className = 'chip online';
    connText.textContent = 'QNX 8.0 · QEMU LIVE';
    addLog('Connected to QNX 8.0 telemetry stream', 'ok');
  } else {
    connPill.className = 'chip offline';
    connText.textContent = 'QNX 8.0 · WAITING';
  }
});
es.addEventListener('telemetry', (e) => {
  connPill.className = 'chip online';
  connText.textContent = 'QNX 8.0 · QEMU LIVE';
  updateUI(JSON.parse(e.data));
});
es.onerror = () => {
  connPill.className = 'chip offline';
  connText.textContent = 'BRIDGE · RECONNECTING';
};
