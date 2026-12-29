// SPDX-License-Identifier: MIT
import {renderer} from "./pond/render.mjs";

const by = id => document.getElementById(id);
const canvas = by("pond"), play = by("play"), seek = by("seek");
const status = by("status"), message = by("message"), load = by("load");
const reset = by("reset"), points = by("points"), splats = by("splats");
const select = by("select"), packets = by("packets");
const reduced = matchMedia("(prefers-reduced-motion: reduce)");
const home = {yaw: -.22, pitch: .42, roll: -.19};
const camera = {...home, points: false, phase: 0};
const show = n => String(n + 1).padStart(2, "0");
let worker, render, entries, data, command, dragging, raf, busy = false;
let frame = 0, fps = 24, total = 96, visible = true, playing = !reduced.matches;
let tick = 0, then = 0, active = false, waiting = -1;

function display() {
  if (data) render(data, camera);
}
function request(i) {
  if (busy) {
    waiting = i;
    return;
  }
  if (!active || (data && frame === i)) return;
  busy = true;
  worker.postMessage(i);
}
function received({data: reply}) {
  try {
    if (reply.error) return failure(reply.error);
    if (reply.entries) {
      entries = reply.entries;
      total = entries.length;
      fps = reply.fps;
      render = renderer(canvas, reply.count);
      active = true;
      drawPackets();
      request(0);
      return;
    }
    busy = false;
    frame = reply.index;
    data = reply.drawing;
    camera.phase = 2 * Math.PI * frame / total;
    display();
    seek.value = frame;
    seek.setAttribute("aria-valuetext", "Drawing " + (frame + 1) + " of " + total);
    seek.style.setProperty("--pct", (frame * 100 / (total - 1)) + "%");
    by("counter").firstChild.data = show(frame);
    if (!status.hidden) {
      status.hidden = true;
      by("stage").querySelectorAll("input,button").forEach(el => el.disabled = false);
      setPlayback(playing);
    }
    const pending = waiting;
    waiting = -1;
    if (pending >= 0 && pending !== frame) request(pending);
  } catch (e) {
    failure(e.message);
  }
}
function syncLoop() {
  cancelAnimationFrame(raf);
  then = 0;
  if (playing && visible && active && data && !document.hidden)
    raf = requestAnimationFrame(animate);
}
function animate(now) {
  if (then) tick = (tick + Math.min(100, now - then) * fps / 1000) % total;
  then = now;
  request(Math.floor(tick));
  raf = requestAnimationFrame(animate);
}
function setPlayback(on) {
  playing = on;
  play.setAttribute("aria-label", playing ? "Pause" : "Play");
  play.querySelector("use").setAttribute("href", playing ? "#stop" : "#start");
  if (!on) {
    waiting = busy ? frame : -1;
    tick = frame;
  }
  syncLoop();
}
function jump(i) {
  if (!active) return;
  setPlayback(false);
  tick = (i + total) % total;
  request(tick);
}
function step(d) {
  jump((playing ? frame : Math.floor(tick)) + d);
}
function setMode(dots) {
  camera.points = dots;
  points.setAttribute("aria-pressed", String(dots));
  splats.setAttribute("aria-pressed", String(!dots));
  display();
}
function pose(yaw, pitch, moved = true) {
  camera.yaw = yaw;
  camera.pitch = Math.max(-1.35, Math.min(1.35, pitch));
  reset.querySelector("span").textContent = moved ? "Reset view" : "Drag to orbit";
  reset.querySelector("use").setAttribute("href", moved ? "#home" : "#orbit");
  display();
}
play.onclick = () => setPlayback(!playing);
by("previous").onclick = () => step(-1);
by("nextFrame").onclick = () => step(1);
points.onclick = () => setMode(true);
splats.onclick = () => setMode(false);
seek.oninput = () => jump(+seek.value);
reset.onclick = () => pose(home.yaw, home.pitch, false);
canvas.addEventListener("pointerdown", e => {
  if (!active || !e.isPrimary || e.button !== 0) return;
  canvas.setPointerCapture(e.pointerId);
  dragging = {yaw: camera.yaw, pitch: camera.pitch, x: e.clientX, y: e.clientY};
});
canvas.addEventListener("pointermove", e => {
  if (!dragging || !canvas.hasPointerCapture(e.pointerId)) return;
  const speed = Math.PI / canvas.clientWidth;
  pose(dragging.yaw + (e.clientX - dragging.x)*speed, dragging.pitch + (e.clientY - dragging.y)*speed);
});
canvas.addEventListener("lostpointercapture", () => { dragging = null; });
canvas.addEventListener("keydown", e => {
  if (!active || e.altKey || e.ctrlKey || e.metaKey) return;
  switch (e.key.toLowerCase()) {
    case " ": setPlayback(!playing); break;
    case "arrowleft": step(-1); break;
    case "arrowright": step(1); break;
    case "a": pose(camera.yaw - .15, camera.pitch); break;
    case "d": pose(camera.yaw + .15, camera.pitch); break;
    case "w": pose(camera.yaw, camera.pitch - .15); break;
    case "s": pose(camera.yaw, camera.pitch + .15); break;
    case "r": reset.click(); break;
    default: return;
  }
  e.preventDefault();
});
canvas.addEventListener("webglcontextlost", e => {
  e.preventDefault();
  failure("The graphics context closed");
});
canvas.addEventListener("webglcontextrestored", () => {
  if (entries && data) {
    render = renderer(canvas, data.byteLength/32);
    display();
  }
});
new ResizeObserver(display).observe(by("stage"));
new IntersectionObserver(([record]) => {
  visible = record.isIntersecting;
  syncLoop();
}).observe(by("stage"));
document.addEventListener("visibilitychange", syncLoop);
reduced.addEventListener("change", () => { if (reduced.matches) setPlayback(false); });

function drawPackets() {
  const peak = Math.max(...entries.map(e => e.size));
  const bars = entries.map((e, i) => {
    const bar = document.createElement("i");
    bar.style.height = 100 * e.size / peak + "%";
    if (e.key === i) bar.className = "key";
    return bar;
  });
  packets.replaceChildren(...bars);
  by("inspect").hidden = false;
  by("empty-chart").hidden = true;
  inspect();
}
function inspect() {
  const i = Number(select.value), e = entries[i];
  const same = e.key === i;
  const bytes = e.size + (same ? 0 : entries[e.key].size);
  const name = "Key " + show(e.key) + (same ? "" : " + delta " + show(i));
  for (const [j, bar] of Array.from(packets.children).entries()) {
    bar.classList.toggle("anchor", j === e.key && !same);
    bar.classList.toggle("active", j === i);
  }
  by("cost").textContent = name;
  by("bytes").textContent = bytes.toLocaleString("en-US") + " bytes";
  by("jump").firstChild.data = "View drawing " + (i+1) + " ";
  select.setAttribute("aria-valuetext", name + ", " + bytes + " packet bytes");
}
select.oninput = inspect;
by("jump").onclick = () => {
  jump(Number(select.value));
  canvas.focus({preventScroll:true});
  by("stage").scrollIntoView({behavior:reduced.matches ? "instant" : "smooth",block:"center"});
};

const copy = by("copy");
if (navigator.clipboard) {
  copy.hidden = false;
  copy.onclick = async () => {
    clearTimeout(command);
    try {
      await navigator.clipboard.writeText(by("commands").textContent);
      copy.querySelector("span").textContent = "Copied";
    } catch {
      const selected = document.createRange();
      selected.selectNodeContents(by("commands"));
      const selection = getSelection();
      selection.removeAllRanges();
      selection.addRange(selected);
      copy.querySelector("span").textContent = "Selected";
    }
    command = setTimeout(() => {copy.querySelector("span").textContent = "Copy";},2200);
  };
}
function failure(reason) {
  active = false;
  setPlayback(false);
  worker?.terminate();
  busy = false;
  by("stage").querySelectorAll("input,button").forEach(el => el.disabled = true);
  by("inspect").hidden = true;
  by("empty-chart").hidden = false;
  status.hidden = message.hidden = load.hidden = false;
  message.textContent = "Live preview unavailable. ";
  load.textContent = "Try again";
  load.disabled = false;
  load.onclick = () => location.reload();
  console.warn("Pond preview", reason);
}
function open() {
  message.hidden = false;
  load.hidden = true;
  try {
    worker = new Worker(new URL("./pond/worker.mjs", import.meta.url), {type:"module"});
    worker.onmessage = received;
    worker.onerror = e => failure(e.message);
    worker.postMessage("open");
  } catch (e) {
    failure(e.message);
  }
}
if (navigator.connection?.saveData) {
  message.hidden = true;
  load.hidden = false;
  load.onclick = open;
} else open();
