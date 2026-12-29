"use strict";

const assert = require("node:assert/strict");

// Hold the markup at each extreme so both viewports see the same transition,
// independent of which telemetry frame arrives while Chromium measures it.
async function checkGatewayLayout(browser, origin) {
  const page = await browser.newPage();
  await page.route("**/app.js", (route) => route.fulfill({ contentType: "text/javascript", body: "" }));
  try {
    await page.goto(origin);
    assert.deepEqual(await page.locator("#fpga-plots canvas").evaluateAll(nodes => nodes.map(node => node.id)), ["wave-32", "wave-48"]);
    assert.equal(await page.locator("#reading-distance").count(), 0);
    await page.evaluate(() => {
      dashboard.waveform({ source: "fpga", channel: 48, valid: true, points: [
        { harmonics: true, h1: 1, h2: 4 }, { harmonics: true, h1: 3, h2: 2 },
      ] });
    });
    for (const dark of [false, true]) {
      if (dark) await page.locator("#theme-toggle").click();
      const expected = dark ? ["#6a9bcc", "#d97757"] : ["#2a78d6", "#d97757"];
      await page.waitForFunction(colors => {
        const labels = document.querySelectorAll("#legend-48 span");
        const ctx = document.querySelector("#wave-48").getContext("2d");
        const pixels = ctx.getImageData(0, 0, ctx.canvas.width, ctx.canvas.height).data;
        return labels.length === 2 && colors.every((color, i) => {
          const rgb = color.slice(1).match(/../g).map(hex => parseInt(hex, 16));
          if (labels[i].style.color !== "rgb(" + rgb.join(", ") + ")") return false;
          for (let p = 0; p < pixels.length; p += 4) {
            if (pixels[p + 3] > 200 && rgb.every((v, c) => Math.abs(v - pixels[p + c]) <= 2)) return true;
          }
          return false;
        });
      }, expected);
    }
    await page.locator("#theme-toggle").click();
    for (const width of [1260, 390]) {
      await page.setViewportSize({ width, height: 900 });
      for (const view of ["home", "gateway"]) {
        await page.goto(new URL("#" + view, origin).href);
        await page.reload();
        const tops = await page.locator(".sensor-columns > .panel").evaluateAll(cards =>
          cards.map(card => Math.round(card.getBoundingClientRect().top)));
        assert.equal(tops.length, 3);
        assert.equal(new Set(tops).size, width >= 701 ? 1 : 3, "three cards share a desktop row and stack on phones");
        const shifts = await page.evaluate(async () => {
          await document.fonts.ready;
          document.querySelector("#measurement-details").open = true;
          document.querySelector("#transfer-details").open = true;
          const anchors = location.hash === "#home" ? [".sensor-columns", ".waves", "#wave-32", "#wave-48", "#device-title"] : [".workspace-grid", "#peak-trend", "#command-check", "#device-title", "#measurement-details", ".stream-table"];
          const positions = () => anchors.map((selector) => document.querySelector(selector).getBoundingClientRect().top);
          const before = positions();
          const beforeHeight = document.documentElement.scrollHeight;
          const fill = (id, text) => { document.getElementById(id).textContent = text; };
          fill("device-feedback", "等待地面端确认目标设备状态。".repeat(10));
          fill("out-endpoint", "receiver.example/".repeat(12));
          fill("out-job", "已完成 128/1024 个文件 · 当前文件 262144 B");
          fill("out-events", "POST gateway/v1/telemetry 200\n".repeat(32));
          fill("out-payload", "AQID".repeat(1000));
          fill("session-name", "session_2026-11-20_03-29-59_simulated_ground");
          fill("device-id", "ground-unit-".repeat(9));
          fill("command-id", "0a".repeat(32));
          fill("command-result", "SkyCore 已拒绝 · 请在地面端检查设备连接和定标文件。".repeat(6));
          fill("trend-window", "03:29:59–03:30:59 UTC · 60 秒");
          fill("trend-latest-value", "0.20514437364975271");
          fill("trend-latest-quality", "样本无效 · 质量位 4294967295 · 断开前样本");
          fill("latest-measurement", "通道 48 · 0.20514437364975271 native · 2026-11-20T03:29:59.123456Z · 质量位 4294967295");
          for (const reading of document.querySelectorAll(".reading-value")) reading.textContent = "−123.456789";
          for (const [id, count] of [["device-rows", 8], ["measurement-rows", 50]]) {
            const table = document.getElementById(id);
            const cols = table.closest("table").tHead.rows[0].cells.length;
            table.replaceChildren();
            for (let row = 0; row < count; row++) {
              const entry = table.insertRow();
              for (let col = 0; col < cols; col++) entry.insertCell().textContent = "123456789";
            }
          }
          const after = positions();
          return Object.fromEntries([...anchors.map((name, i) => [name, after[i] - before[i]]),
            ["document height", document.documentElement.scrollHeight - beforeHeight]]);
        });
        console.log(`Gateway layout ${view} ${width}px: ${JSON.stringify(shifts)}`);
        for (const [anchor, delta] of Object.entries(shifts)) assert(Math.abs(delta) <= 1, `${width}px: ${anchor} shifted by ${delta}px`);
      }
    }
  } finally {
    await page.close();
  }
}

module.exports = { checkGatewayLayout };
