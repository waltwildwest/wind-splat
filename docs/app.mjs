// SPDX-License-Identifier: MIT
import {renderer} from "./pond/render.mjs";
import {showaRenderer} from "./showa/render.mjs";
import {paint, signed} from "./showa/software.mjs";

const by = id => document.getElementById(id);
const play = by("play"), seek = by("seek"), stage = by("stage");
const status = by("status"), message = by("message"), load = by("load");
const reset = by("reset"), points = by("points"), splats = by("splats"), depth = by("depth");
const select = by("select"), packets = by("packets"), verify = by("verify");
const reduced = matchMedia("(prefers-reduced-motion: reduce)");
const num = n => n.toLocaleString("en-US");
const show = n => String(n + 1).padStart(2, "0");
const camera = {};
const template = {};
for (const id of ["intro-copy","storage-title","storage-copy","storage","storage-note",
                  "ratio","ply-ratio","key-note","labels","checked","verify","sample-note"])
  template[id] = by(id).innerHTML;
const pondCopy = {
  "intro-copy": "We built WindSplat to track what changes between drawings. The 3D pair goes from <strong>77.56 MB</strong> to <strong>9.70 MB</strong>. Orbit the fish as they swim and inspect the individual splats.",
  "storage-title": "77.56 MB in, 9.70 MB out",
  "storage-copy": "Compressing each drawing independently takes 11.94 MB. Letting nearby drawings share a keyframe saves another <strong>18.7%</strong> while keeping each one easy to reach.",
  "storage": [
    ["Raw splats",77561856],["Zstd per drawing",21589307],
    ["Independent WSP2 packets",11940948],["WindSplat · WSP2",9704009],
    ["Whole-clip deltas + byte shuffle + Zstd",7731252]
  ].map(([label,n]) => '<div title="'+num(n)+' bytes"><span>'+label+'</span><strong>' +
    (n/1e6).toFixed(2)+' MB</strong><i style="--width:'+100*n/77561856+'%"></i></div>').join(""),
  "storage-note": "3D pair · 96 ordered drawings at Zstd level 16. Packing the whole sequence as a single block wins on size here. WindSplat adds a drawing index and bounds each cold seek to two packets.",
  "ratio":"7.99<em>×</em>", "ply-ratio":"13.99<em>×</em>",
  "key-note":"Eight keys anchor 88 deltas.",
  "labels":"<span>01</span><span>24</span><span>48</span><span>72</span><span>96</span>",
  "sample-note":"4 s <i>·</i> 24 fps <i>·</i> Full orbit"
};

let canvas = by("pond"), worker, render, entries, data, command, dragging, raf;
let frame = 0, total = 48, tick = 0, then = 0, lastTick = -1, ticks = 144, fps = 24;
let active = false, visible = true, playing = !reduced.matches, busy = false, waiting = -1;
let showa = true, inspecting = false, pendingProbe = -1, probeVisible = false;

function display() {
  if (data && render) render(data, camera);
}
function home() {
  camera.roll = showa ? 0 : -.19;
  pose(showa ? 0 : -.22, showa ? 0 : .42, false);
}
function pose(yaw, pitch, moved = true) {
  camera.yaw = showa ? Math.max(-.48, Math.min(.48,yaw)) : yaw;
  const limit = showa ? .43 : 1.35;
  camera.pitch = Math.max(-limit,Math.min(limit,pitch));
  reset.querySelector("span").textContent = moved ? "Reset view" : showa ? "Drag to tilt" : "Drag to orbit";
  reset.querySelector("use").setAttribute("href", moved ? "#home" : "#orbit");
  display();
}
function mode(which) {
  camera.points = which === points;
  camera.depth = which === depth;
  for (const button of [points,splats,depth]) button.setAttribute("aria-pressed", String(button===which));
  display();
}
function request(i) {
  if (!active) return;
  if (busy) {
    waiting = i;
    return;
  }
  if (data && frame === i) return;
  busy = true;
  worker.postMessage(i);
}
function received({data: reply, target}) {
  if (target !== worker) return;
  try {
    if (reply.error) return failure(reply.error);
    if (reply.entries) {
      entries = reply.entries;
      total = entries.length;
      ticks = reply.ticks || total;
      fps = reply.fps;
      render = (showa ? showaRenderer : renderer)(canvas, reply.count);
      active = true;
      drawPackets();
      request(0);
      return;
    }
    if ("probe" in reply) return showProbe(reply);
    if (reply.checked) {
      by("checked").textContent = "Matched "+reply.checked+" of 48 fingerprints · "+num(reply.bytes)+" bytes.";
      return;
    }
    if (reply.verified) {
      by("checked").textContent = "All 48 fingerprints match. Your browser reconstructed "+num(reply.verified)+" bytes in drawing order.";
      verify.textContent = "Verify again";
      verify.disabled = false;
      verify.classList.add("passed");
      return;
    }
    busy = false;
    frame = reply.index;
    data = reply.drawing;
    camera.phase = 2*Math.PI*(playing ? Math.floor(tick) : frame * ticks / total)/ticks;
    display();
    seek.value = frame;
    seek.setAttribute("aria-valuetext","Drawing "+(frame+1)+" of "+total);
    seek.style.setProperty("--pct",100*frame/(total-1)+"%");
    by("counter").firstChild.data = show(frame);
    if (!status.hidden) {
      status.hidden = true;
      stage.querySelectorAll("input,button").forEach(el => el.disabled = false);
      if (showa) {
        verify.disabled = false;
        if (probeVisible) requestProbe();
      }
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
  if (then) tick = (tick + Math.min(100,now-then)*fps/1000)%ticks;
  then = now;
  const slot = Math.floor(tick);
  if (lastTick !== slot) {
    lastTick = slot;
    // These two public samples each have a uniform hold. General clients
    // can binary-search entry.tick or use Decoder::find for variable holds.
    const i = Math.floor(slot*total/ticks);
    if (showa && frame === i) {
      camera.phase = 2*Math.PI*slot/ticks;
      display();
    }
    request(i);
  }
  raf = requestAnimationFrame(animate);
}
function setPlayback(on) {
  playing = on;
  play.setAttribute("aria-label",on ? "Pause" : "Play");
  play.querySelector("use").setAttribute("href",on ? "#stop" : "#start");
  if (!on) {
    waiting = busy ? frame : -1;
    tick = frame*ticks/total;
  }
  lastTick = -1;
  syncLoop();
}
function jump(i) {
  if (!active) return;
  setPlayback(false);
  const index = (i+total)%total;
  tick = index*ticks/total;
  request(index);
}
function step(d) {
  jump((playing ? frame : Math.floor(tick*total/ticks))+d);
}
play.onclick = () => setPlayback(!playing);
by("previous").onclick = () => step(-1);
by("nextFrame").onclick = () => step(1);
for (const button of [points,depth,splats]) button.onclick = () => mode(button);
seek.oninput = () => jump(Number(seek.value));
reset.onclick = home;
stage.addEventListener("pointerdown", e => {
  if (e.target !== canvas || !active || !e.isPrimary || e.button !== 0) return;
  canvas.setPointerCapture(e.pointerId);
  dragging = {yaw:camera.yaw,pitch:camera.pitch,x:e.clientX,y:e.clientY};
});
stage.addEventListener("pointermove", e => {
  if (!dragging || !canvas.hasPointerCapture(e.pointerId)) return;
  const scale = (showa ? 1.4 : Math.PI)/canvas.clientWidth;
  pose(dragging.yaw+(e.clientX-dragging.x)*scale,dragging.pitch+(e.clientY-dragging.y)*scale);
});
stage.addEventListener("lostpointercapture", () => { dragging = null; });
stage.addEventListener("keydown", e => {
  if (e.target !== canvas || !active || e.altKey || e.ctrlKey || e.metaKey) return;
  switch(e.key.toLowerCase()) {
    case " ": setPlayback(!playing); break;
    case "arrowleft": step(-1); break;
    case "arrowright": step(1); break;
    case "a": pose(camera.yaw-.13,camera.pitch); break;
    case "d": pose(camera.yaw+.13,camera.pitch); break;
    case "w": pose(camera.yaw,camera.pitch-.13); break;
    case "s": pose(camera.yaw,camera.pitch+.13); break;
    case "r": home(); break;
    default: return;
  }
  e.preventDefault();
});
new ResizeObserver(display).observe(stage);
new IntersectionObserver(([record]) => {
  visible = record.isIntersecting;
  syncLoop();
}).observe(stage);
document.addEventListener("visibilitychange",syncLoop);
reduced.addEventListener("change", () => { if (reduced.matches) setPlayback(false); });

function drawPackets() {
  const peak = Math.max(...entries.map(e => e.size));
  const bars = entries.map((e, i) => {
    const bar = document.createElement("i");
    bar.style.height = 100*e.size/peak+"%";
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
  const n = e.size + (same ? 0 : entries[e.key].size);
  const name = "Key "+show(e.key)+(same ? "" : " + delta "+show(i));
  for (const [j, bar] of Array.from(packets.children).entries()) {
    bar.classList.toggle("anchor",j === e.key && !same);
    bar.classList.toggle("active",j === i);
  }
  by("cost").textContent = name;
  by("bytes").textContent = num(n)+" bytes";
  by("jump").firstChild.data = "View drawing "+(i+1)+" ";
  select.setAttribute("aria-valuetext",name+", "+n+" packet bytes");
}
select.oninput = inspect;
by("jump").onclick = () => {
  jump(Number(select.value));
  canvas.focus({preventScroll:true});
  stage.scrollIntoView({behavior:reduced.matches?"instant":"smooth",block:"center"});
};
verify.onclick = () => {
  if (!active || !showa) return;
  verify.disabled = true;
  verify.classList.remove("passed");
  verify.textContent = "Checking…";
  worker.postMessage("verify");
};

function requestProbe() {
  if (!active || !showa) return;
  const i = Number(by("probe-frame").value);
  if (inspecting) {
    pendingProbe = i;
    return;
  }
  inspecting = true;
  worker.postMessage({probe:i});
}
function showProbe({probe, drawing, prediction}) {
  inspecting = false;
  const next = pendingProbe;
  pendingProbe = -1;
  if (next !== -1 && next !== probe) return requestProbe();
  traceData = {drawing, prediction, view:new DataView(drawing.buffer,drawing.byteOffset,drawing.length)};
  by("record").max = drawing.length/16;
  by("record").value = probe===18 ? 28672 : Math.round(.54*drawing.length/16);
  updateRecord();
  by("probe").hidden = false;
  by("picked").textContent = show(probe);
  by("probe-frame").setAttribute("aria-valuetext","Drawing "+(probe+1)+" of 48");
  by("probe-count").textContent = num(drawing.length/16)+" splats";
  for (const [i,id] of ["guess","error","exact"].entries())
    paint(by(id).getContext("2d"), drawing, {guide:prediction,mode:i+3});
  const counts = [0,0,0];
  for (let j=3; j<prediction.length; j+=4) counts[prediction[j]]++;
  const keys = ["Neighbors","Keyframe","Blend"];
  const labels = counts.map((n,j) => {
    const pct = 100*n/(prediction.length/4);
    by("origin-bar").children[j].style.width = pct+"%";
    const label = by("origin").children[j];
    label.querySelector("b").textContent = pct.toFixed(1)+"%";
    label.title = num(n)+" splats";
    return keys[j]+" "+num(n);
  });
  by("origin-bar").setAttribute("aria-label",labels.join(", "));
}
let traceData;
function updateRecord() {
  if (!traceData) return;
  const {drawing, prediction, view} = traceData;
  const index = Number(by("record").value)-1;
  const i = index*16, j = index*4;
  const x = view.getUint16(i,true)/16, y = view.getUint16(i+2,true)/16;
  const before = prediction.subarray(j,j+3), after = drawing.subarray(i+12,i+15);
  const transform = ([r,g,b]) => [(r-g)&255,g,(b-g)&255];
  const guess = transform(before), result = transform(after);
  const table = by("math");
  for (let c=0;c<3;c++) {
    const cells = table.rows[c].cells, diff = signed(result[c]-guess[c]);
    cells[1].textContent = guess[c];
    cells[2].textContent = diff>0 ? "+"+diff : String(diff);
    cells[3].textContent = result[c];
  }
  by("before").style.backgroundColor = "rgb("+before.join(",")+")";
  by("after").style.backgroundColor = "rgb("+after.join(",")+")";
  by("guess-rgb").textContent = before.join(", ");
  by("actual-rgb").textContent = after.join(", ");
  by("record-id").textContent = "#"+num(index+1);
  by("record-source").textContent = ["Neighbor prediction","Keyframe prediction","Blended prediction"][prediction[j+3]];
  by("record").setAttribute("aria-valuetext",num(index+1)+" of "+num(drawing.length/16));
  const box = by("exact"), px = Math.min(box.width/1190,box.height/792);
  by("pin").style.left = 50+(x-640)*100*px/box.width+"%";
  by("pin").style.top = 50+(y-384)*100*px/box.height+"%";
}
by("record").oninput = updateRecord;
by("trace").ontoggle = () => { by("pin").hidden = !by("trace").open; };
by("exact").onclick = e => {
  if (!traceData) return;
  const {view, drawing} = traceData;
  const box = e.currentTarget, rect = box.getBoundingClientRect();
  const px = Math.min(box.width/1190,box.height/792);
  const x = 640+((e.clientX-rect.left)/rect.width-.5)*box.width/px;
  const y = 384+((e.clientY-rect.top)/rect.height-.5)*box.height/px;
  // Pick the closest sample footprint in this one-layer fit.
  let at = 0, best = Infinity;
  for (let i=0;i<drawing.length;i+=16) {
    const dx = x-view.getUint16(i,true)/16, dy = y-view.getUint16(i+2,true)/16;
    const radius = drawing[i+8]/40;
    const hit = Math.max(0,Math.abs(dx)-radius)**2+Math.max(0,Math.abs(dy)-radius)**2;
    if (hit<best) { best = hit; at = i/16; }
  }
  by("record").value = at+1;
  updateRecord();
  by("trace").open = true;
};
by("locate").onclick = () => {
  by("trace").open = true;
  by("record").focus({preventScroll:true});
  by("trace").scrollIntoView({block:"nearest",behavior:reduced.matches?"instant":"smooth"});
};
by("exact").onkeydown = e => {
  if (e.key === "Enter" || e.key === " ") {
    e.preventDefault();
    by("locate").click();
  }
};
by("probe-frame").oninput = requestProbe;
new IntersectionObserver(([e]) => {
  probeVisible = e.isIntersecting;
  if (probeVisible && by("probe").hidden) requestProbe();
},{rootMargin:"360px"}).observe(by("inside"));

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
  worker = null;
  busy = false;
  verify.disabled = true;
  stage.querySelectorAll("input,button").forEach(el => el.disabled = true);
  by("inspect").hidden = by("probe").hidden = true;
  by("empty-chart").hidden = false;
  status.hidden = message.hidden = load.hidden = false;
  message.textContent = "Live preview unavailable. ";
  load.textContent = "Try again";
  load.disabled = false;
  load.onclick = () => choose(showa,true);
  console.warn("Preview error",reason);
}
function start() {
  message.hidden = false;
  load.hidden = true;
  try {
    const file = showa ? "./showa/worker.mjs" : "./pond/worker.mjs";
    worker = new Worker(new URL(file,import.meta.url), {type:"module"});
    worker.onmessage = received;
    worker.onerror = e => { if (e.target === worker) failure(e.message); };
    worker.postMessage("open");
  } catch (e) {
    failure(e.message);
  }
}
function choose(useShowa, requested = true) {
  if (worker && useShowa === showa) return;
  worker?.terminate();
  worker = null;
  cancelAnimationFrame(raf);
  showa = useShowa;
  data = render = entries = dragging = traceData = null;
  active = busy = inspecting = false;
  pendingProbe = waiting = lastTick = -1;
  tick = frame = 0;
  total = showa ? 48 : 96;
  ticks = showa ? 144 : 96;
  if (requested) {
    const url = new URL(location.href);
    if (showa) url.searchParams.delete("sample");
    else url.searchParams.set("sample","pond");
    history.replaceState(null,"",url);
  }
  const replacement = canvas.cloneNode(false);
  canvas.replaceWith(replacement);
  canvas = replacement;
  canvas.addEventListener("webglcontextlost", e => {
    e.preventDefault();
    if (e.target === canvas) failure("The graphics context closed");
  });
  by("choose-showa").setAttribute("aria-pressed",String(showa));
  by("choose-pond").setAttribute("aria-pressed",String(!showa));
  by("sample-note").title = showa ? "Each drawing holds for three ticks at 24 frames per second" : "One drawing per tick at 24 frames per second";
  by("poster").src = showa ? "showa/still.webp" : "pond/still.webp";
  by("poster").alt = showa ? "Showa butterfly koi on a jade pond" : "Two 3D koi swimming in a pond";
  canvas.setAttribute("aria-label",(showa?"Showa koi. Drag or use W A S D to tilt and relight.":"3D koi. Drag or use W A S D to orbit.")+" Left and right arrows step, space plays or pauses and R resets the view.");
  const file = showa ? "showa/showa.wsp" : "pond/koi.wsp", size = showa ? "7.81" : "9.70";
  const name = file.split("/")[1];
  Object.assign(by("download"),{href:file, download:name, title:"Download "+name+" · "+size+" MB"});
  for (const id of Object.keys(template)) by(id).innerHTML = showa ? template[id] : pondCopy[id] ?? template[id];
  depth.hidden = by("verify-line").hidden = !showa;
  verify.disabled = true;
  verify.classList.remove("passed");
  by("probe").hidden = by("inspect").hidden = true;
  by("probe-start").hidden = showa;
  by("empty-chart").hidden = false;
  by("counter").firstChild.data = "01";
  by("counter").lastElementChild.textContent = " / "+total;
  seek.style.setProperty("--pct","0%");
  select.max = seek.max = total-1;
  seek.value = 0;
  select.value = 18;
  camera.phase = 0;
  mode(splats);
  home();
  status.hidden = false;
  stage.querySelectorAll("input,button").forEach(el => el.disabled = true);
  message.textContent = "Opening "+name+" …";
  if (navigator.connection?.saveData && !requested) {
    message.hidden = true;
    load.hidden = false;
    load.disabled = false;
    load.textContent = "Load sample · "+size+" MB";
    load.onclick = start;
  } else start();
}
function revealFormats() {
  if (location.hash === "#formats") by("formats").open = true;
}
by("see-formats").addEventListener("click", () => { by("formats").open = true; });
window.addEventListener("hashchange", revealFormats);
revealFormats();
by("choose-showa").onclick = () => choose(true);
by("choose-pond").onclick = () => choose(false);
by("open-probe").onclick = () => choose(true);
choose(new URL(location.href).searchParams.get("sample") !== "pond",false);
