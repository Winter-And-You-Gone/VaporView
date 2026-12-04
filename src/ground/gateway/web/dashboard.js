"use strict";

// Dashboard frames use the existing SkyCore preview sample order and stride.
const dashboard = (() => {
  const byId = (id) => document.getElementById(id);
  const waves = new Map();
  const lastPaint = new WeakMap();
  const fpgaChannels = [32, 33, 49, 48];
  const source = byId("wave-source");
  const tcp = byId("tcp-channel");
  const internalTimers = new Map();
  const maxAge = 4000;
  let chosenSource = false;
  let animation = 0;

  function applyTheme(theme) {
    document.documentElement.dataset.theme = theme;
    const toggle = byId("theme-toggle");
    if (toggle) {
      toggle.setAttribute("aria-pressed", String(theme === "dark"));
      toggle.title = theme === "dark" ? "切换到浅色主题" : "切换到深色主题";
    }
    paintLater();
    window.dispatchEvent(new CustomEvent("vaporview-theme-change"));
  }

  try {
    const saved = localStorage.getItem("vaporview-gateway-theme");
    if (saved === "dark" || saved === "light") document.documentElement.dataset.theme = saved;
  } catch { /* ignore restricted storage */ }

  const themeToggle = byId("theme-toggle");
  if (themeToggle) {
    themeToggle.setAttribute("aria-pressed", String(document.documentElement.dataset.theme === "dark"));
    themeToggle.addEventListener("click", () => {
      const next = document.documentElement.dataset.theme === "dark" ? "light" : "dark";
      try { localStorage.setItem("vaporview-gateway-theme", next); } catch { /* ignore */ }
      applyTheme(next);
    });
  }

  function paintLater() {
    if (!animation) animation = requestAnimationFrame(paint);
  }
  function setSource() {
    byId("tcp-plots").hidden = source.value !== "tcp";
    byId("fpga-plots").hidden = source.value !== "fpga";
    paintLater();
  }
  source.addEventListener("change", () => { chosenSource = true; setSource(); });
  tcp.addEventListener("change", paintLater);
  function navigate() {
    for (const a of document.querySelectorAll("nav a")) {
      if (a.hash === (location.hash || "#home")) a.setAttribute("aria-current", "location");
      else a.removeAttribute("aria-current");
    }
    paintLater();
  }
  window.addEventListener("hashchange", navigate);
  navigate();

  function waveform(frame) {
    const key = frame.source + "/" + frame.channel;
    if (frame.source === "tcp") {
      if (!waves.has(key) && !Array.from(tcp.options).some(option => option.value === String(frame.channel))) {
        if (tcp.disabled) tcp.replaceChildren();
        if (tcp.options.length >= 32) return;
        tcp.add(new Option("通道 " + frame.channel, String(frame.channel)));
        tcp.disabled = false;
      }
    } else if (frame.source !== "fpga" || !fpgaChannels.includes(frame.channel)) return;
    if (!chosenSource && waves.size === 0) { source.value = frame.source; setSource(); }
    waves.set(key, { frame, received: performance.now() });
    paintLater();
  }

  function series(frame) {
    if (frame.source === "tcp" || frame.channel < 48) {
      const color = frame.source === "tcp" && frame.channel === 4 ? "--chart-h2" : "--chart-h1";
      return [["采样值", frame.points, color]];
    }
    const hasH = frame.points.some(p => p.harmonics);
    const keys = hasH ? ["h1", "h2"] : ["i1", "q1", "i2", "q2"];
    const colors = { h1: "--chart-h1", h2: "--chart-h2", i1: "--chart-h1", q1: "--chart-q1", i2: "--chart-h2", q2: "--chart-q2" };
    return keys.map(key => [key.toUpperCase(), frame.points.map(p => p[hasH ? "harmonics" : "iq"] ? p[key] : null), colors[key]]);
  }

  function plot(id, key) {
    const canvas = byId("wave-" + id);
    if (!canvas || !canvas.clientWidth) return;
    const w = canvas.clientWidth, h = canvas.clientHeight, scale = window.devicePixelRatio || 1;
    const entry = waves.get(key);
    const theme = document.documentElement.dataset.theme;
    const old = lastPaint.get(canvas);
    if (old && old.entry === entry && old.w === w && old.h === h && old.scale === scale && old.theme === theme) return;
    lastPaint.set(canvas, { entry, w, h, scale, theme });
    const ctx = canvas.getContext("2d");
    if (canvas.width !== Math.round(w * scale)) canvas.width = Math.round(w * scale);
    if (canvas.height !== Math.round(h * scale)) canvas.height = Math.round(h * scale);
    ctx.setTransform(scale, 0, 0, scale, 0, 0);
    ctx.clearRect(0, 0, w, h);

    const style = getComputedStyle(document.documentElement);
    const gridColor = style.getPropertyValue("--chart-grid").trim();
    const axisColor = style.getPropertyValue("--chart-axis").trim();
    const textColor = style.getPropertyValue("--chart-text").trim();

    const left = 54, right = w - 12, top = 12, bottom = h - 22;
    ctx.lineWidth = 1;
    ctx.strokeStyle = gridColor;
    ctx.beginPath();
    for (let i = 1; i < 4; ++i) {
      const y = Math.round(top + (bottom - top) * i / 4) + 0.5;
      const x = Math.round(left + (right - left) * i / 4) + 0.5;
      ctx.moveTo(left, y); ctx.lineTo(right, y);
      ctx.moveTo(x, top); ctx.lineTo(x, bottom);
    }
    ctx.stroke();

    ctx.strokeStyle = axisColor;
    ctx.strokeRect(Math.round(left) + 0.5, Math.round(top) + 0.5,
      Math.round(right - left), Math.round(bottom - top));

    const frame = entry?.frame;
    const curves = frame?.valid && frame.points.length ? series(frame) : [];
    const valid = curves.flatMap(([, values]) => values.filter(Number.isFinite));
    const legend = byId("legend-" + id);
    legend.replaceChildren();
    const info = byId("info-" + id);
    canvas.dataset.points = String(valid.length);
    if (!valid.length) {
      info.textContent = frame ? "当前预览帧无有效波形" : "等待预览帧";
      ctx.font = "11px 'Segoe UI', 'Microsoft YaHei UI', sans-serif";
      ctx.fillStyle = textColor;
      ctx.textAlign = "center";
      ctx.fillText(frame ? "无有效波形" : "等待预览帧", (left + right) / 2, (top + bottom) / 2 + 4);
      ctx.textAlign = "left";
      return;
    }
    let lo = Math.min(...valid), hi = Math.max(...valid);
    if (hi === lo) { lo -= 1; hi += 1; }
    ctx.font = "11px 'Cascadia Mono', Consolas, monospace";
    ctx.fillStyle = textColor;
    ctx.fillText(Number(hi.toPrecision(4)), 4, top + 6, left - 8);
    ctx.fillText(Number(lo.toPrecision(4)), 4, bottom, left - 8);
    if (Number.isFinite(frame.xStart) && Number.isFinite(frame.xStep)) {
      ctx.fillText(Number(frame.xStart.toPrecision(5)), left, h - 5);
      ctx.textAlign = "right";
      ctx.fillText(Number((frame.xStart + (frame.points.length - 1) * frame.xStep).toPrecision(6)), right, h - 5);
      ctx.textAlign = "left";
    }
    ctx.lineJoin = "round";
    ctx.lineCap = "round";
    curves.forEach(([name, values, token]) => {
      const color = style.getPropertyValue(token).trim();
      const label = document.createElement("span");
      label.textContent = name;
      label.style.color = color;
      legend.append(label);
      ctx.strokeStyle = color;
      ctx.lineWidth = 1.5;
      ctx.beginPath();
      let connected = false;
      values.forEach((v, i) => {
        if (!Number.isFinite(v)) { connected = false; return; }
        const x = left + i / Math.max(1, values.length - 1) * (right - left);
        const y = bottom - (v - lo) / (hi - lo) * (bottom - top);
        if (connected) ctx.lineTo(x, y);
        else { ctx.moveTo(x, y); ctx.lineTo(x + 0.6, y); }
        connected = true;
      });
      ctx.stroke();
    });
    const cycle = frame.source === "fpga" ? "周期 " + frame.cycleId + " · " : "";
    info.textContent = cycle + frame.points.length + " 个预览点";
  }
  function paint() {
    animation = 0;
    if (source.value === "fpga") fpgaChannels.forEach(id => plot(id, "fpga/" + id));
    else plot("tcp", "tcp/" + tcp.value);
  }
  const resize = new ResizeObserver(paintLater);
  document.querySelectorAll("figure canvas").forEach(canvas => resize.observe(canvas));
  setInterval(() => {
    for (const [key, entry] of waves) {
      const expiry = Math.max(maxAge, 2 * (entry.frame.intervalMs || 0));
      if (performance.now() - entry.received > expiry) { waves.delete(key); paintLater(); }
    }
  }, 500);

  function internal(frame) {
    const bmp = frame.device === "BMP390";
    const fields = bmp ? [["pressure", frame.pressureHpa, "hPa"]] :
      [["temperature", frame.temperatureC, "°C"], ["humidity", frame.humidityPercent, "% RH"]];
    for (const [id, value, unit] of fields) {
      byId("reading-internal-" + id).textContent = Number.isFinite(value) ? value.toFixed(2) + " " + unit : "—";
    }
    clearTimeout(internalTimers.get(frame.device));
    if (fields.some(([, value]) => Number.isFinite(value))) {
      internalTimers.set(frame.device, setTimeout(() => internal({ device: frame.device }), maxAge));
    }
  }
  function clear() {
    waves.clear();
    tcp.replaceChildren(new Option("等待通道"));
    tcp.disabled = true;
    internal({device:"BMP390"});
    internal({device:"SHT45"});
    paintLater();
  }
  function clearFpga() {
    fpgaChannels.forEach(id => waves.delete("fpga/" + id));
    paintLater();
  }
  return { waveform, internal, clear, clearFpga };
})();
