(() => {
  "use strict";

  const state = {
    features: null,
    status: null,
    images: [],
    readers: [],
    activeTab: "images",
    activeLog: "uefi",
    sysctlGroup: "all",
    es: null,
    uefiLines: [],
    jobLines: [],
    wifiLogText: "",
    linuxLogText: "",
    linuxRuns: [],
    prevLogText: "",
    auditEntries: [],
    touchData: null,
    touchTimer: null,
    kvmRunning: false,
    kvmTimer: null,
    kvmSeq: 0,
    kvmBusy: false,
    kvmDown: false,
    kvmLastMoveTs: 0,
    kvmTouchInFlight: false,
    kvmTouchQueue: [],
    kvmPendingMove: null,
    kvmImageData: null,
    confirmCb: null,
    promptCb: null,
    testResults: {},
  };

  const $ = (id) => document.getElementById(id);
  const HL_ERR = /panic|fatal|unmapped|error|fail|refus|abort|poisoned/i;
  const HL_WARN = /warn|timeout|stale|busy|retry|fastboot|reboot|reset/i;
  const HL_INFO = /scan type|kEvScanDone|NVT_REBUILD_HEAL|TouchLidRebuild|bss|assoc|connect|PASS|OK:/i;

  function esc(s) {
    return String(s ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&#39;");
  }

  function toast(msg, isErr = false) {
    const el = $("toast");
    el.textContent = msg;
    el.classList.toggle("err", !!isErr);
    el.classList.remove("hidden");
    clearTimeout(toast._t);
    toast._t = setTimeout(() => el.classList.add("hidden"), isErr ? 5000 : 2800);
  }

  function showConfirm(title, body, detail, onConfirm) {
    $("confirm-title").textContent = title;
    $("confirm-body").textContent = body;
    const pre = $("confirm-detail");
    if (detail) {
      pre.textContent = detail;
      pre.classList.remove("hidden");
    } else {
      pre.classList.add("hidden");
    }
    state.confirmCb = onConfirm;
    $("confirm-overlay").classList.remove("hidden");
  }

  function closeConfirm() {
    state.confirmCb = null;
    $("confirm-overlay").classList.add("hidden");
  }

  function showPrompt(title, body, defaultVal, onOk) {
    $("prompt-title").textContent = title;
    $("prompt-body").textContent = body || "";
    const inp = $("prompt-input");
    inp.value = defaultVal || "";
    state.promptCb = onOk;
    $("prompt-overlay").classList.remove("hidden");
    setTimeout(() => { inp.focus(); inp.select(); }, 30);
  }

  function closePrompt() {
    state.promptCb = null;
    $("prompt-overlay").classList.add("hidden");
  }

  function fmtDuration(sec) {
    const s = Math.max(0, Math.floor(Number(sec || 0)));
    const d = Math.floor(s / 86400);
    const h = Math.floor((s % 86400) / 3600);
    const m = Math.floor((s % 3600) / 60);
    const r = s % 60;
    if (d > 0) return `${d}d ${h}h ${m}m`;
    if (h > 0) return `${h}h ${m}m ${r}s`;
    if (m > 0) return `${m}m ${r}s`;
    return `${r}s`;
  }

  async function api(url, opts = {}) {
    const init = {
      credentials: "same-origin",
      headers: { ...(opts.headers || {}) },
      method: opts.method || "GET",
    };
    if (opts.body !== undefined) {
      init.headers["Content-Type"] = "application/json";
      init.body = JSON.stringify(opts.body);
    }
    const resp = await fetch(url, init);
    if (resp.status === 401 && url !== "/api/auth/login") {
      showLogin();
      throw new Error("未登录或 Token 已失效");
    }
    const ctype = resp.headers.get("content-type") || "";
    const data = ctype.includes("application/json") ? await resp.json() : await resp.text();
    if (!resp.ok) {
      throw new Error((data && data.error) || `HTTP ${resp.status}`);
    }
    return data;
  }

  function showLogin() {
    if (state.es) {
      state.es.close();
      state.es = null;
    }
    $("login-overlay").classList.remove("hidden");
    setTimeout(() => $("token-input").focus(), 50);
  }

  function hideLogin() {
    $("login-overlay").classList.add("hidden");
  }

  function switchTab(tab) {
    if (state.activeTab === "kvm" && tab !== "kvm") {
      stopKvmLoop(true);
    }
    state.activeTab = tab;
    document.querySelectorAll(".tab-panel").forEach((el) => el.classList.toggle("active", el.id === `tab-${tab}`));
    document.querySelectorAll("#sidebar-nav .nav-btn, #mobile-nav .bnav-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.tab === tab);
    });
    if (tab === "logs") refreshActiveLog();
    if (tab === "build") refreshJobs();
    if (tab === "docs") refreshDocs();
  }

  async function decompressDeflate(buf) {
    if (typeof DecompressionStream === "undefined") {
      return new Uint8Array(buf);
    }
    const ds = new DecompressionStream("deflate");
    const stream = new Blob([buf]).stream().pipeThrough(ds);
    return new Uint8Array(await new Response(stream).arrayBuffer());
  }

  function renderRgb565ToCanvas(rawBytes, srcW, srcH) {
    const canvas = $("kvm-canvas");
    const rot = Number($("kvm-rotation").value || 0);
    const swap = rot === 90 || rot === 270;
    const dstW = swap ? srcH : srcW;
    const dstH = swap ? srcW : srcH;
    if (canvas.width !== dstW || canvas.height !== dstH) {
      canvas.width = dstW;
      canvas.height = dstH;
      state.kvmImageData = null;
    }
    const ctx = canvas.getContext("2d");
    if (!state.kvmImageData || state.kvmImageData.width !== dstW || state.kvmImageData.height !== dstH) {
      state.kvmImageData = ctx.createImageData(dstW, dstH);
    }
    const img = state.kvmImageData.data;
    const view = new DataView(rawBytes.buffer, rawBytes.byteOffset, rawBytes.byteLength);
    const count = srcW * srcH;
    if (rawBytes.byteLength < count * 2) return;
    for (let y = 0; y < srcH; y++) {
      for (let x = 0; x < srcW; x++) {
        const px = view.getUint16((y * srcW + x) * 2, true);
        const r = ((px >> 11) & 0x1f) << 3;
        const g = ((px >> 5) & 0x3f) << 2;
        const b = (px & 0x1f) << 3;
        let dx = x;
        let dy = y;
        if (rot === 90) { dx = srcH - 1 - y; dy = x; }
        else if (rot === 180) { dx = srcW - 1 - x; dy = srcH - 1 - y; }
        else if (rot === 270) { dx = y; dy = srcW - 1 - x; }
        const off = (dy * dstW + dx) * 4;
        img[off] = r;
        img[off + 1] = g;
        img[off + 2] = b;
        img[off + 3] = 255;
      }
    }
    ctx.putImageData(state.kvmImageData, 0, 0);
  }

  async function fetchKvmFrame(force = false) {
    if (state.kvmBusy) return;
    state.kvmBusy = true;
    const useZ = typeof DecompressionStream !== "undefined" ? 1 : 0;
    const errEl = $("kvm-error");
    try {
      const url = `/api/kvm/frame?since=${force ? 0 : state.kvmSeq}&z=${useZ}${force ? "&force=1" : ""}`;
      const resp = await fetch(url, { credentials: "same-origin" });
      if (resp.status === 401) {
        stopKvmLoop(true);
        showLogin();
        return;
      }
      if (resp.status === 204) {
        $("kvm-status-chip").textContent = "静止 (无变化)";
        $("kvm-fps-chip").textContent = `${resp.headers.get("X-Kvm-Fps") || 0} fps · ${resp.headers.get("X-Kvm-Kbps") || 0} KB/s`;
        $("kvm-flip-chip").textContent = `flip: ${resp.headers.get("X-Kvm-Flip") || "-"}`;
        errEl.classList.add("hidden");
        return;
      }
      const ctype = resp.headers.get("content-type") || "";
      if (ctype.includes("application/json")) {
        const j = await resp.json();
        throw new Error(j.error || `HTTP ${resp.status}`);
      }
      if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
      const buf = await resp.arrayBuffer();
      const raw = resp.headers.get("X-Kvm-Compressed") === "zlib" ? await decompressDeflate(buf) : new Uint8Array(buf);
      const w = Number(resp.headers.get("X-Kvm-Width") || 762);
      const h = Number(resp.headers.get("X-Kvm-Height") || 508);
      state.kvmSeq = Number(resp.headers.get("X-Kvm-Seq") || state.kvmSeq);
      renderRgb565ToCanvas(raw, w, h);
      $("kvm-status-chip").textContent = `在线 ${w}×${h}`;
      $("kvm-fps-chip").textContent = `${resp.headers.get("X-Kvm-Fps") || 0} fps · ${resp.headers.get("X-Kvm-Kbps") || 0} KB/s`;
      $("kvm-flip-chip").textContent = `flip: ${resp.headers.get("X-Kvm-Flip") || "-"}`;
      errEl.classList.add("hidden");
    } catch (err) {
      $("kvm-status-chip").textContent = "异常";
      errEl.textContent = `KVM 拉帧失败: ${err.message}`;
      errEl.classList.remove("hidden");
    } finally {
      state.kvmBusy = false;
    }
  }

  function startKvmLoop() {
    state.kvmRunning = true;
    clearInterval(state.kvmTimer);
    const interval = Number($("kvm-interval").value || 250);
    $("kvm-status-chip").textContent = "连接中...";
    fetchKvmFrame(true);
    state.kvmTimer = setInterval(() => {
      if (state.kvmRunning && state.activeTab === "kvm") fetchKvmFrame(false);
    }, interval);
  }

  function stopKvmLoop(releaseTouch = false) {
    state.kvmRunning = false;
    clearInterval(state.kvmTimer);
    state.kvmTimer = null;
    if (releaseTouch && state.kvmDown) {
      state.kvmDown = false;
      api("/api/kvm/touch", { method: "POST", body: { action: "rel" } }).catch(() => {});
    }
    $("kvm-status-chip").textContent = "已停止";
  }

  function kvmPointerCoords(ev) {
    const canvas = $("kvm-canvas");
    const rect = canvas.getBoundingClientRect();
    const nx = Math.max(0, Math.min(1, (ev.clientX - rect.left) / Math.max(1, rect.width)));
    const ny = Math.max(0, Math.min(1, (ev.clientY - rect.top) / Math.max(1, rect.height)));
    return { nx, ny, rotation: Number($("kvm-rotation").value || 0) };
  }

  function showKvmRipple(nx, ny, visible) {
    const r = $("kvm-ripple");
    if (!r) return;
    if (!visible) {
      r.classList.add("hidden");
      return;
    }
    r.style.left = `${(nx * 100).toFixed(2)}%`;
    r.style.top = `${(ny * 100).toFixed(2)}%`;
    r.classList.remove("hidden");
  }

  function enqueueKvmTouch(payload) {
    if (payload.action === "move") {
      state.kvmPendingMove = payload;
    } else {
      if (payload.action === "up" || payload.action === "rel") {
        state.kvmPendingMove = null;
      }
      state.kvmTouchQueue.push(payload);
    }
    drainKvmTouchQueue();
  }

  async function drainKvmTouchQueue() {
    if (state.kvmTouchInFlight) return;
    state.kvmTouchInFlight = true;
    try {
      while (state.kvmTouchQueue.length > 0 || state.kvmPendingMove !== null) {
        let next = null;
        if (state.kvmTouchQueue.length > 0) {
          // If an up/rel is queued, flush pending move right before up if it was down->move->up
          if (state.kvmTouchQueue[0].action === "up" && state.kvmPendingMove) {
            next = state.kvmPendingMove;
            state.kvmPendingMove = null;
          } else {
            next = state.kvmTouchQueue.shift();
          }
        } else {
          next = state.kvmPendingMove;
          state.kvmPendingMove = null;
        }
        try {
          await api("/api/kvm/touch", { method: "POST", body: next });
        } catch (err) {
          if (next.action === "down") toast(err.message, true);
        }
      }
    } finally {
      state.kvmTouchInFlight = false;
    }
  }

  async function captureKvmHd() {
    const btn = $("btn-kvm-hd");
    if (btn) btn.disabled = true;
    try {
      toast("正在采集 1524×1016 高清截图...");
      const resp = await fetch("/api/kvm/frame-hd?download=1", { credentials: "same-origin" });
      if (resp.status === 401) { showLogin(); return; }
      const ctype = resp.headers.get("content-type") || "";
      if (ctype.includes("application/json")) {
        const j = await resp.json();
        throw new Error(j.error || "HD 截屏失败");
      }
      if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
      const blob = await resp.blob();
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = `sheng-hd-${new Date().toISOString().replace(/[:.]/g, "-").slice(0, 19)}.png`;
      a.click();
      setTimeout(() => URL.revokeObjectURL(url), 4000);
      const w = resp.headers.get("X-Kvm-Width") || "1524";
      const h = resp.headers.get("X-Kvm-Height") || "1016";
      toast(`已保存高清截图 ${w}×${h} (${(blob.size / 1024).toFixed(1)} KiB)`);
    } catch (err) {
      toast(`高清截图失败: ${err.message}`, true);
    } finally {
      if (btn) btn.disabled = false;
    }
  }

  function renderStatus(snap) {
    if (!snap || !snap.device) return;
    state.status = snap;
    const d = snap.device;
    const badge = $("state-badge");
    badge.textContent = d.state;
    badge.className = `badge badge-${d.state.toLowerCase()}`;
    $("chip-serial").textContent = `serial: ${d.fastboot_serial || "-"}`;
    $("chip-slot").textContent = `slot: ${d.current_slot || "-"}`;
    $("chip-usbmux").textContent = `usbmux: ${d.usbmux.port_open ? "通" : "断"}:${d.usbmux.port}`;
    $("chip-uefilog").textContent = `UEFI日志: ${snap.uefi_log.running ? "抓包中" : "关"}`;
    $("status-ts").textContent = d.timestamp || "-";

    const jobChip = $("chip-job");
    if (snap.active_job) {
      jobChip.textContent = `运行中: ${snap.active_job.title}`;
      jobChip.classList.remove("hidden");
    } else {
      jobChip.classList.add("hidden");
    }

    const kv = [
      ["五态", d.state],
      ["产品", d.product || "-"],
      ["current-slot", d.current_slot || "-"],
      ["UEFI 串口", d.uefi_port || "-"],
      ["Linux 日志串口", d.linux_port || "-"],
      ["iPadOS USB", d.ipad_usb ? "1452:4779 已连接" : "未连接"],
      ["SSH 通道", `${d.ssh_user}@127.0.0.1:${d.usbmux.port} (${d.usbmux.port_open ? "开" : "关"})`],
      ["Known-Good", snap.known_good ? snap.known_good.split("/").pop() : "未标记"],
      ["控制台运行时长", fmtDuration(snap.uptime_sec)],
    ];
    $("device-detail").innerHTML = kv.map(([k, v]) => `<div class="kv-item"><div class="k">${esc(k)}</div><div class="v">${esc(v)}</div></div>`).join("");
    const usb = d.usb_interesting || [];
    $("usb-list").innerHTML = usb.length
      ? usb.map((u) => `<div class="chip">USB ${esc(u.vid)}:${esc(u.pid)} · ${esc(u.name || "-")} ${u.serial ? `(${esc(u.serial)})` : ""}</div>`).join("")
      : `<div class="muted small">未检测到目标 USB 设备（0x18d1 / 0x1209 / 0x05ac）</div>`;

    // State-aware visual dimming on top quick-bar buttons (still clickable if needed)
    const isFb = d.state === "FASTBOOT";
    const isUefi = d.state === "UEFI_USB_LOG";
    const isOnline = d.state === "IPADOS_ONLINE";
    $("btn-uefi-ping")?.classList.toggle("btn-dim", !isUefi);
    $("btn-uefi-fb")?.classList.toggle("btn-dim", !isUefi);
    $("btn-ipad-fb")?.classList.toggle("btn-dim", !isOnline);
    $("btn-clear-sdam")?.classList.toggle("btn-dim", !isOnline);
    $("btn-rollback-kg")?.classList.toggle("btn-dim", !isFb);
  }

  async function refreshQuickHealth() {
    const strip = $("health-strip");
    try {
      const data = await api("/api/device/quick-health");
      if (!data.ok) {
        strip.classList.remove("hidden");
        strip.innerHTML = `<span class="muted small">设备未在线或读取失败</span>`;
        return;
      }
      const ch = data.charger || {};
      const wf = data.wifi || {};
      const xs = data.xnusu || {};
      const chips = [];
      const pct = ch.pct || ch.soc || ch.cap;
      if (pct) chips.push(`电量 ${pct}%`);
      if (ch.mv) chips.push(`电压 ${ch.mv}mV`);
      const cur = ch.ma || ch.cur || ch.ibat;
      if (cur) chips.push(`电流 ${cur}mA`);
      if (ch.temp) chips.push(`温度 ${ch.temp}`);
      if (wf.st) chips.push(`Wi-Fi st=${wf.st} nw=${wf.nw_st || "-"} scans=${wf.scans || "-"}`);
      if (xs.en !== undefined) {
        chips.push(`XnuSU pre=${xs.pre || 0} safe=${xs.safe || 0}`);
        chips.push(`ports=${xs.ports || 0}(${xs.phit || 0}) hw=${xs.hw || 0}(${xs.hwhit || 0}) rh=${xs.rh || 0}(p${xs.rphit || 0}/m${xs.rmhit || 0}/ls${xs.rlshit || 0})`);
      }
      strip.innerHTML = chips.length
        ? chips.map((c) => `<span class="chip">${esc(c)}</span>`).join("")
        : `<span class="muted small">已连通，暂无可解析指标</span>`;
      strip.classList.remove("hidden");
      toast("健康巡检完成");
    } catch (err) {
      toast(`巡检失败: ${err.message}`, true);
    }
  }

  async function refreshXnusu() {
    try {
      const data = await api("/api/xnusu/overview");
      if (!data.ok) {
        $("xnusu-state-chip").textContent = "不可用";
        toast(`XnuSU 拉取失败: ${data.error}`, true);
        return;
      }
      const m = (data.diag && data.diag.metrics) || {};
      $("xnusu-state-chip").textContent = m.en === "1" ? (m.safe === "1" ? "Safe Mode" : "运行中") : "未启用";
      const keys = ["pre", "safe", "rules", "injects", "ports", "phit", "hprocs", "prhit", "hw", "hwhit", "clktrap", "rh", "rphit", "rmhit", "rlshit"];
      $("xnusu-metrics").innerHTML = keys
        .filter((k) => k in m)
        .map((k) => `<span class="chip">${esc(k)}=${esc(m[k])}</span>`)
        .join("");
      $("xnusu-hw-out").textContent = data.hw_raw || "(未读取)";
      $("xnusu-rh-out").textContent = data.rh_raw || "(未读取)";
      if (data.hw_metrics && data.hw_metrics.preset) {
        const sel = $("xnusu-hw-preset");
        if (sel && [...sel.options].some((o) => o.value === data.hw_metrics.preset)) {
          sel.value = data.hw_metrics.preset;
        }
      }
      const mods = data.modules || [];
      $("xnusu-modules").innerHTML = mods.length
        ? mods.map((mod) => {
            const on = mod.state === "enabled";
            return `<span class="chip">${esc(mod.id)} (${esc(mod.version)}) · ${on ? "启用" : "停用"} <button type="button" class="btn btn-sm" style="margin-left:4px;min-height:22px;padding:1px 6px" data-xnusu-mod="${esc(mod.id)}" data-xnusu-mod-act="${on ? "disable" : "enable"}">${on ? "停用" : "启用"}</button></span>`;
          }).join("")
        : `<span class="muted small">无已安装模块</span>`;
      document.querySelectorAll("[data-xnusu-mod]").forEach((btn) => {
        btn.onclick = () => runXnusuControl("module", btn.dataset.xnusuModAct, btn.dataset.xnusuMod);
      });
    } catch (err) {
      toast(`XnuSU 拉取失败: ${err.message}`, true);
    }
  }

  async function runXnusuControl(target, action, arg = "") {
    try {
      const res = await api("/api/xnusu/control", { method: "POST", body: { target, action, arg } });
      toast(res.ok ? `XnuSU ${target}/${action}: ${res.stdout || "OK"}` : `失败: ${res.stderr || res.stdout}`, !res.ok);
      refreshXnusu();
    } catch (err) {
      toast(err.message, true);
    }
  }

  function setSseBadge(ok) {
    const el = $("chip-sse");
    if (!el) return;
    el.className = `chip ${ok ? "chip-sse-ok" : "chip-sse-wait"}`;
    el.innerHTML = `<span class="dot"></span>${ok ? "实时通道" : "SSE 重连中"}`;
  }

  function appendLogLineIncremental(line) {
    const q = $("log-filter").value.trim();
    const onlyErr = $("log-only-err")?.checked;
    if (q && !line.toLowerCase().includes(q.toLowerCase())) return;
    if (onlyErr && !HL_ERR.test(line) && !HL_WARN.test(line)) return;
    const viewer = $("log-viewer");
    viewer.insertAdjacentHTML("beforeend", highlightLine(line, q));
    while (viewer.childElementCount > 1000) {
      viewer.firstElementChild?.remove();
    }
    const total = currentLogLines().length;
    $("log-meta-bar").textContent = `视图: ${state.activeLog} · 实时追加 (总计 ${total} 行)`;
    if (!$("log-pause").checked) {
      viewer.scrollTop = viewer.scrollHeight;
    }
  }

  function connectSSE() {
    if (state.es) state.es.close();
    setSseBadge(false);
    const es = new EventSource("/api/events");
    state.es = es;
    es.onopen = () => setSseBadge(true);
    es.onerror = () => setSseBadge(false);
    es.addEventListener("hello", (ev) => {
      setSseBadge(true);
      const data = JSON.parse(ev.data);
      renderStatus(data.status);
      state.uefiLines = (data.uefi_history || []).map((x) => `[${x.ts || ""}] ${x.line}`);
      state.jobLines = (data.job_history || []).map((x) => x.line);
      if (state.activeTab === "logs") renderLogs();
    });
    es.addEventListener("status", (ev) => renderStatus(JSON.parse(ev.data)));
    es.addEventListener("uefi_line", (ev) => {
      const x = JSON.parse(ev.data);
      const ln = `[${x.ts || ""}] ${x.line}`;
      state.uefiLines.push(ln);
      if (state.uefiLines.length > 2000) state.uefiLines.splice(0, state.uefiLines.length - 2000);
      if (state.activeTab === "logs" && state.activeLog === "uefi") appendLogLineIncremental(ln);
    });
    es.addEventListener("job_line", (ev) => {
      const x = JSON.parse(ev.data);
      state.jobLines.push(x.line);
      if (state.jobLines.length > 2000) state.jobLines.splice(0, state.jobLines.length - 2000);
      if (state.activeTab === "logs" && state.activeLog === "job") appendLogLineIncremental(x.line);
    });
    es.addEventListener("job_status", (ev) => {
      const m = JSON.parse(ev.data);
      toast(`${m.title}: ${m.status}${m.rc !== null ? ` (rc=${m.rc})` : ""}`, m.status === "failed");
      if (m.kind === "test" && m.status !== "running") {
        state.testResults[m.title] = m.status;
        renderTests();
      }
      refreshStatus(false);
      if (state.activeTab === "build") refreshJobs();
    });
    es.addEventListener("audit", (ev) => {
      state.auditEntries.unshift(JSON.parse(ev.data));
      if (state.auditEntries.length > 200) state.auditEntries.pop();
      if (state.activeTab === "logs" && state.activeLog === "audit") renderLogs();
    });
  }

  async function refreshStatus(force = false) {
    try {
      renderStatus(await api(`/api/status${force ? "?force=1" : ""}`));
    } catch (err) {
      toast(err.message, true);
    }
  }

  async function refreshImages() {
    try {
      const data = await api("/api/images");
      state.images = data.images || [];
      state.readers = data.readers || [];
      renderImages();
    } catch (err) {
      toast(err.message, true);
    }
  }

  function fmtBytes(n) {
    if (!n && n !== 0) return "-";
    return (n / (1024 * 1024)).toFixed(2) + " MiB";
  }

  function renderImages() {
    const q = ($("image-search")?.value || "").trim().toLowerCase();
    const indexed = state.images
      .map((img, i) => ({ img, i }))
      .filter(({ img }) => !q || img.name.toLowerCase().includes(q) || (img.note || "").toLowerCase().includes(q) || img.kind.toLowerCase().includes(q));
    $("images-list").innerHTML = indexed.length
      ? indexed.map(({ img, i }) => `
        <div class="image-card ${img.is_known_good ? "known-good" : ""}">
          <div class="card-head" style="margin-bottom:0">
            <div>
              <div class="bold">${esc(img.name)}</div>
              <div class="muted small">${esc(img.kind)} · ${esc(fmtBytes(img.size))} · ${esc(img.mtime_iso)}</div>
            </div>
            ${img.is_known_good ? `<span class="badge badge-ok">KNOWN-GOOD</span>` : ""}
          </div>
          <div class="hash-list">
            <div>hdr: v${esc(img.header_version ?? "?")} ${img.header_error ? `(${esc(img.header_error)})` : ""}</div>
            ${img.image_sha256 ? `<div>image: ${esc(img.image_sha256.slice(0, 24))}…</div>` : ""}
            ${img.kernel_sha256 ? `<div>kernel: ${esc(img.kernel_sha256.slice(0, 24))}…</div>` : ""}
            ${img.fd_sha256 ? `<div>fd: ${esc(img.fd_sha256.slice(0, 16))}… dtb: ${esc((img.dtb_sha256 || "").slice(0, 16))}…</div>` : ""}
            <div>path: ${esc(img.path)}</div>
          </div>
          ${img.note ? `<div class="chip">备注: ${esc(img.note)}</div>` : ""}
          <div class="row-gap">
            <button type="button" class="btn btn-sm btn-primary" data-img-flash="${i}">刷入 boot_b</button>
            <button type="button" class="btn btn-sm" data-img-kg="${i}">设为 KG</button>
            <button type="button" class="btn btn-sm" data-img-archive="${i}">归档</button>
            <button type="button" class="btn btn-sm" data-img-note="${i}">备注</button>
          </div>
        </div>`).join("")
      : `<div class="muted">未发现可刷入镜像</div>`;

    $("readers-list").innerHTML = state.readers.length
      ? state.readers.map((r, i) => `
        <div class="image-card">
          <div class="bold">${esc(r.name)}</div>
          <div class="muted small">${esc(fmtBytes(r.size))} · ${esc(r.mtime_iso)} · hdr v${esc(r.header_version ?? "?")}</div>
          <div class="hash-list"><div>${esc(r.path)}</div></div>
          <div class="row-gap">
            <button type="button" class="btn btn-sm" data-reader-boot="${i}">fastboot boot 采集日志</button>
          </div>
        </div>`).join("")
      : `<div class="muted">未发现 *linux-log*.img 读取器</div>`;

    document.querySelectorAll("[data-img-flash]").forEach((btn) => {
      btn.onclick = () => {
        const img = state.images[Number(btn.dataset.imgFlash)];
        showConfirm(
          "安全刷入 boot_b 并重启",
          "仅刷入 boot_b（强制校验 current-slot == b、ANDROID! v4、非 linux-log 镜像），并启动 UEFI USB 抓包。",
          `镜像: ${img.path}\n大小: ${fmtBytes(img.size)}\nSHA256: ${img.image_sha256 || "刷入前自动校验"}`,
          async () => {
            const res = await api("/api/action/flash-boot-b", {
              method: "POST",
              body: { image_path: img.path, mode: "flash-reboot", confirm: true },
            });
            toast(`已启动刷入任务: ${res.job.id}`);
            switchTab("logs");
            selectLog("uefi");
          }
        );
      };
    });
    document.querySelectorAll("[data-img-kg]").forEach((btn) => {
      btn.onclick = () => {
        const img = state.images[Number(btn.dataset.imgKg)];
        showPrompt("标记 Known-Good 稳定镜像", `目标：${img.name}`, img.note || "稳定版本", async (note) => {
          try {
            await api("/api/images/known-good", { method: "POST", body: { path: img.path, note } });
            toast("已标记 Known-Good");
            refreshImages();
            refreshStatus(false);
          } catch (err) { toast(err.message, true); }
        });
      };
    });
    document.querySelectorAll("[data-img-archive]").forEach((btn) => {
      btn.onclick = () => {
        const img = state.images[Number(btn.dataset.imgArchive)];
        showPrompt("归档镜像快照", `目标：${img.name}`, img.note || "", async (note) => {
          try {
            await api("/api/images/archive", { method: "POST", body: { path: img.path, note } });
            toast("已归档镜像快照");
            refreshImages();
          } catch (err) { toast(err.message, true); }
        });
      };
    });
    document.querySelectorAll("[data-img-note]").forEach((btn) => {
      btn.onclick = () => {
        const img = state.images[Number(btn.dataset.imgNote)];
        showPrompt("编辑镜像备注", `目标：${img.name}`, img.note || "", async (note) => {
          try {
            await api("/api/images/note", { method: "POST", body: { path: img.path, note } });
            refreshImages();
          } catch (err) { toast(err.message, true); }
        });
      };
    });
    document.querySelectorAll("[data-reader-boot]").forEach((btn) => {
      btn.onclick = () => {
        const r = state.readers[Number(btn.dataset.readerBoot)];
        showConfirm(
          "采集 Linux BootLog",
          "将执行 fastboot boot（严禁刷入 boot_b）并调用 read-sheng-log.py 解码。",
          r.path,
          async () => {
            const res = await api("/api/action/collect-linux-log", { method: "POST", body: { reader_path: r.path, confirm: true } });
            toast(`已开始采集: ${res.job.id}`);
            switchTab("logs");
            selectLog("job");
          }
        );
      };
    });
  }

  function highlightLine(text, q) {
    let html = esc(text);
    if (q) {
      const re = new RegExp(q.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"), "ig");
      html = html.replace(re, (m) => `<mark>${m}</mark>`);
    }
    let cls = "log-line";
    if (HL_ERR.test(text)) cls += " hl-err";
    else if (HL_WARN.test(text)) cls += " hl-warn";
    else if (HL_INFO.test(text)) cls += " hl-info";
    return `<div class="${cls}">${html || "&nbsp;"}</div>`;
  }

  function currentLogLines() {
    if (state.activeLog === "uefi") return state.uefiLines;
    if (state.activeLog === "job") return state.jobLines;
    if (state.activeLog === "wifi") return state.wifiLogText.split("\n");
    if (state.activeLog === "linux") return state.linuxLogText.split("\n");
    if (state.activeLog === "prev") return state.prevLogText.split("\n");
    if (state.activeLog === "audit") {
      return state.auditEntries.map((a) => `${a.ts} [${a.ok ? "OK" : "ERR"}] ${a.action} ip=${a.ip} ${JSON.stringify(a.params)} ${a.detail}`);
    }
    return [];
  }

  function renderLogs() {
    const q = $("log-filter").value.trim();
    const qLow = q.toLowerCase();
    const onlyErr = $("log-only-err")?.checked;
    const lines = currentLogLines();
    let filtered = qLow ? lines.filter((l) => l.toLowerCase().includes(qLow)) : lines;
    if (onlyErr) {
      filtered = filtered.filter((l) => HL_ERR.test(l) || HL_WARN.test(l));
    }
    $("log-meta-bar").textContent = `视图: ${state.activeLog} · 显示 ${filtered.length} / ${lines.length} 行`;
    const viewer = $("log-viewer");
    viewer.innerHTML = filtered.slice(-1000).map((l) => highlightLine(l, q)).join("");
    if (!$("log-pause").checked && (state.activeLog === "uefi" || state.activeLog === "job")) {
      viewer.scrollTop = viewer.scrollHeight;
    }
  }

  function selectLog(kind) {
    state.activeLog = kind;
    document.querySelectorAll("#log-subtabs .subtab").forEach((b) => b.classList.toggle("active", b.dataset.log === kind));
    $("linux-log-picker").classList.toggle("hidden", kind !== "linux");
    refreshActiveLog();
  }

  async function refreshActiveLog() {
    try {
      if (state.activeLog === "wifi") {
        const res = await api("/api/wifi-log");
        state.wifiLogText = res.ok ? res.text : `读取失败: ${res.error}`;
      } else if (state.activeLog === "prev") {
        const res = await api("/api/prev-log");
        state.prevLogText = res.ok ? res.text : `读取失败: ${res.error || res.stderr}`;
      } else if (state.activeLog === "audit") {
        const res = await api("/api/audit?limit=150");
        state.auditEntries = res.entries || [];
      } else if (state.activeLog === "linux") {
        const res = await api("/api/linux-logs");
        state.linuxRuns = res.runs || [];
        renderLinuxPicker();
      }
      renderLogs();
    } catch (err) {
      toast(err.message, true);
    }
  }

  function renderLinuxPicker() {
    const bar = $("linux-log-picker");
    if (!state.linuxRuns.length) {
      bar.innerHTML = `<span class="muted small">暂无已采集的 Linux BootLog 目录</span>`;
      return;
    }
    bar.innerHTML = state.linuxRuns.slice(0, 12).map((r, i) => `
      <button type="button" class="chip chip-btn" data-linux-run="${i}">
        ${esc(r.name)}${r.tag ? ` [${esc(r.tag)}]` : ""}
      </button>`).join("");
    bar.querySelectorAll("[data-linux-run]").forEach((btn) => {
      btn.onclick = async () => {
        const r = state.linuxRuns[Number(btn.dataset.linuxRun)];
        const prefer = ["header.txt", "startup-checkpoint.txt", "msgbuf.txt", "slots.txt"].filter((f) => r.files.includes(f));
        const parts = [];
        for (const f of prefer.slice(0, 3)) {
          try {
            const txt = await api(`/api/linux-logs/${encodeURIComponent(r.source)}/${encodeURIComponent(r.name)}/${encodeURIComponent(f)}`);
            parts.push(`===== ${f} =====\n${txt}`);
          } catch (e) {
            parts.push(`===== ${f} (error: ${e.message}) =====`);
          }
        }
        state.linuxLogText = parts.join("\n\n") || `目录包含文件: ${r.files.join(", ")}`;
        renderLogs();
      };
    });
  }

  function colorForDelta(v) {
    const clamped = Math.max(-600, Math.min(600, v));
    const t = Math.abs(clamped) / 600;
    if (clamped < 0) {
      const r = Math.round(12 + 20 * (1 - t));
      const g = Math.round(28 + 110 * t);
      const b = Math.round(52 + 203 * t);
      return `rgb(${r},${g},${b})`;
    }
    const r = Math.round(20 + 225 * t);
    const g = Math.round(24 + 55 * t);
    const b = Math.round(32 + 30 * (1 - t));
    return `rgb(${r},${g},${b})`;
  }

  function drawHeatmap(data) {
    const canvas = $("touch-canvas");
    const ctx = canvas.getContext("2d");
    const rows = (data && data.rows) || [];
    ctx.fillStyle = "#070b10";
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    if (!rows.length) return;
    const nRows = rows.length;
    const nCols = rows[0].length || 1;
    const cw = canvas.width / nCols;
    const ch = canvas.height / nRows;
    for (let r = 0; r < nRows; r++) {
      for (let c = 0; c < rows[r].length; c++) {
        ctx.fillStyle = colorForDelta(rows[r][c]);
        ctx.fillRect(c * cw, r * ch, Math.ceil(cw), Math.ceil(ch));
      }
    }
  }

  async function refreshTouch() {
    try {
      const data = await api("/api/touch-diag");
      if (!data.ok) {
        toast(`触控诊断读取失败: ${data.error}`, true);
        return;
      }
      state.touchData = data;
      $("touch-poison-banner").classList.toggle("hidden", !data.poisoned_hint);
      const m = data.metrics || {};
      const keys = ["min", "max", "under300", "over300", "lid", "heal", "abnormal", "down", "frames"];
      const entries = [...keys.filter((k) => k in m), ...Object.keys(m).filter((k) => !keys.includes(k)).slice(0, 8)];
      $("touch-metrics").innerHTML = entries.map((k) => `<span class="chip">${esc(k)}=${esc(m[k])}</span>`).join("")
        + `<span class="chip">${data.row_count}×${data.col_count}</span>`;
      drawHeatmap(data);
    } catch (err) {
      toast(err.message, true);
    }
  }

  async function refreshWifi() {
    try {
      const data = await api("/api/wifi-diag");
      if (!data.ok) {
        toast(`Wi-Fi 诊断读取失败: ${data.error}`, true);
        return;
      }
      const m = data.metrics || {};
      $("wifi-metrics").innerHTML = Object.entries(m).map(([k, v]) => `<span class="chip">${esc(k)}=${esc(v)}</span>`).join("");
      $("wifi-notes").textContent = (data.notes || []).join("\n") || data.raw || "(空)";
    } catch (err) {
      toast(err.message, true);
    }
  }

  function renderFeaturesUI() {
    const f = state.features;
    if (!f) return;

    // Shell presets
    $("shell-presets").innerHTML = (f.shell_presets || []).map((p, i) =>
      `<button type="button" class="chip chip-btn" data-preset="${i}">${esc(p.label)}</button>`
    ).join("");
    document.querySelectorAll("[data-preset]").forEach((btn) => {
      btn.onclick = () => {
        const p = f.shell_presets[Number(btn.dataset.preset)];
        $("shell-cmd").value = p.cmd;
        if (p.confirm) {
          showConfirm("确认执行命令", p.label, p.cmd, () => execShell(p.cmd, true));
        } else {
          execShell(p.cmd, false);
        }
      };
    });

    // Sysctl group bar
    const groups = [{ id: "all", label: `全部 (${f.sysctl.length})` }, ...(f.groups || [])];
    $("sysctl-group-bar").innerHTML = groups.map((g) =>
      `<button type="button" class="subtab ${state.sysctlGroup === g.id ? "active" : ""}" data-sgroup="${esc(g.id)}">${esc(g.label)}</button>`
    ).join("");
    document.querySelectorAll("[data-sgroup]").forEach((btn) => {
      btn.onclick = () => {
        state.sysctlGroup = btn.dataset.sgroup;
        renderFeaturesUI();
      };
    });

    // Sysctl cards
    const sq = ($("sysctl-search")?.value || "").trim().toLowerCase();
    const items = f.sysctl.filter((e) => {
      if (state.sysctlGroup !== "all" && e.group !== state.sysctlGroup) return false;
      if (!sq) return true;
      return e.name.toLowerCase().includes(sq) || (e.label || "").toLowerCase().includes(sq) || (e.description || "").toLowerCase().includes(sq);
    });
    $("sysctl-grid").innerHTML = items.map((e) => {
      const ro = e.access !== "rw";
      let writeCtrl = "";
      if (!ro) {
        if (e.allowed_values && e.options && e.options.length === e.allowed_values.length) {
          writeCtrl = `<select data-sw-input="${esc(e.name)}">${e.allowed_values.map((v, idx) => `<option value="${esc(v)}">${esc(e.options[idx])}</option>`).join("")}</select>`;
        } else {
          writeCtrl = `<input type="number" data-sw-input="${esc(e.name)}" min="${esc(e.min ?? "")}" max="${esc(e.max ?? "")}" placeholder="${esc(e.min ?? 0)}..${esc(e.max ?? "")}">`;
        }
        writeCtrl += `<button type="button" class="btn btn-sm ${e.confirm ? "btn-warn" : "btn-primary"}" data-sw-btn="${esc(e.name)}">写入</button>`;
      }
      return `
        <div class="sysctl-card">
          <div class="sysctl-head">
            <div>
              <div class="bold">${esc(e.label)}</div>
              <div class="sysctl-name">${esc(e.name)}</div>
            </div>
            <span class="badge ${ro ? "badge-offline" : "badge-info"}">${ro ? "RD" : "RW"}</span>
          </div>
          <div class="muted small">${esc(e.description || "")}</div>
          <div class="sysctl-controls">
            <button type="button" class="btn btn-sm" data-sr-btn="${esc(e.name)}">读取</button>
            ${writeCtrl}
          </div>
          <pre class="code-box small sysctl-val hidden" data-sval="${esc(e.name)}"></pre>
        </div>`;
    }).join("");

    document.querySelectorAll("[data-sr-btn]").forEach((btn) => {
      btn.onclick = async () => {
        const name = btn.dataset.srBtn;
        const outEl = document.querySelector(`[data-sval="${CSS.escape(name)}"]`);
        try {
          const res = await api(`/api/sysctl/${encodeURIComponent(name)}`);
          outEl.classList.remove("hidden");
          if (!res.ok) outEl.textContent = `ERR: ${res.error}`;
          else if (res.preview_hex !== undefined) outEl.textContent = `[opaque ${res.bytes} bytes]\n${res.preview_hex}`;
          else outEl.textContent = res.value;
        } catch (err) {
          outEl.classList.remove("hidden");
          outEl.textContent = `ERR: ${err.message}`;
        }
      };
    });

    document.querySelectorAll("[data-sw-btn]").forEach((btn) => {
      btn.onclick = () => {
        const name = btn.dataset.swBtn;
        const entry = f.sysctl.find((x) => x.name === name);
        const inp = document.querySelector(`[data-sw-input="${CSS.escape(name)}"]`);
        const raw = inp ? inp.value : "";
        if (raw === "") return toast("请输入要写入的值", true);
        const doWrite = async () => {
          const outEl = document.querySelector(`[data-sval="${CSS.escape(name)}"]`);
          const res = await api(`/api/sysctl/${encodeURIComponent(name)}`, {
            method: "POST",
            body: { value: raw, confirm: true },
          });
          outEl.classList.remove("hidden");
          outEl.textContent = res.ok ? `OK: ${res.name}=${res.value}\n${res.stdout}` : `ERR: ${res.stderr || res.stdout}`;
          toast(res.ok ? `已写入 ${name}=${res.value}` : `写入失败`, !res.ok);
        };
        if (entry && entry.confirm) {
          showConfirm("确认写入高影响 sysctl", entry.label, `${name} = ${raw}`, doWrite);
        } else {
          doWrite().catch((err) => toast(err.message, true));
        }
      };
    });

    // Builds
    $("builds-list").innerHTML = (f.builds || []).map((b) => `
      <div class="action-row">
        <div>
          <div class="bold">${esc(b.label)}</div>
          <div class="muted small">${esc(b.description || "")}</div>
        </div>
        <button type="button" class="btn btn-sm btn-warn" data-build-id="${esc(b.id)}">开始</button>
      </div>`).join("");
    document.querySelectorAll("[data-build-id]").forEach((btn) => {
      btn.onclick = () => {
        const b = f.builds.find((x) => x.id === btn.dataset.buildId);
        showConfirm("确认启动构建任务", b.label, b.description || b.id, async () => {
          const res = await api(`/api/builds/${encodeURIComponent(b.id)}`, { method: "POST", body: { confirm: true } });
          toast(`构建已启动: ${res.job.id}`);
          switchTab("logs");
          selectLog("job");
        });
      };
    });

    renderTests();
  }

  function renderTests() {
    const f = state.features;
    if (!f) return;
    $("tests-list").innerHTML = (f.tests || []).map((t) => {
      const st = state.testResults[`测试: ${t.label}`];
      const badge = st === "succeeded" ? `<span class="badge badge-ok">PASS</span>` : st === "failed" ? `<span class="badge badge-err">FAIL</span>` : "";
      return `
        <div class="test-card">
          <div>
            <div class="bold">${esc(t.label)}</div>
            <div class="muted small">${esc(t.id)}</div>
          </div>
          <div class="row-gap" style="justify-content:space-between">
            ${badge || `<span class="muted small">就绪</span>`}
            <button type="button" class="btn btn-sm" data-test-id="${esc(t.id)}">运行</button>
          </div>
        </div>`;
    }).join("");
    document.querySelectorAll("[data-test-id]").forEach((btn) => {
      btn.onclick = async () => {
        try {
          const res = await api(`/api/tests/${encodeURIComponent(btn.dataset.testId)}`, { method: "POST", body: {} });
          toast(`测试已启动: ${res.job.id}`);
          switchTab("logs");
          selectLog("job");
        } catch (err) { toast(err.message, true); }
      };
    });
  }

  async function execShell(cmd, confirmed) {
    try {
      const filter = $("shell-filter").value.trim();
      const res = await api("/api/shell", { method: "POST", body: { cmd, filter, confirm: confirmed } });
      $("shell-output").textContent = `$ ${res.cmd} (rc=${res.rc})\n${res.stdout}${res.stderr ? `\n[stderr] ${res.stderr}` : ""}`;
    } catch (err) {
      $("shell-output").textContent = `ERR: ${err.message}`;
      toast(err.message, true);
    }
  }

  async function refreshJobs() {
    try {
      const data = await api("/api/jobs");
      const jobs = data.jobs || [];
      $("jobs-table").innerHTML = jobs.length
        ? `<table><thead><tr><th>时间</th><th>类型</th><th>标题</th><th>状态</th><th>RC</th><th>操作</th></tr></thead><tbody>
          ${jobs.map((j) => `<tr>
            <td class="mono">${esc(j.started_at)}</td>
            <td>${esc(j.kind)}</td>
            <td>${esc(j.title)}</td>
            <td><span class="badge ${j.status === "succeeded" ? "badge-ok" : j.status === "failed" ? "badge-err" : "badge-info"}">${esc(j.status)}</span></td>
            <td class="mono">${esc(j.rc ?? "-")}</td>
            <td><button type="button" class="btn btn-sm" data-job-log="${esc(j.id)}">查看日志</button></td>
          </tr>`).join("")}
        </tbody></table>`
        : `<div class="muted">暂无任务记录</div>`;
      document.querySelectorAll("[data-job-log]").forEach((btn) => {
        btn.onclick = async () => {
          const res = await api(`/api/jobs/${encodeURIComponent(btn.dataset.jobLog)}/log`);
          const pre = $("job-log-preview");
          pre.textContent = res.log || "(空)";
          pre.classList.remove("hidden");
        };
      });
    } catch (err) {
      toast(err.message, true);
    }
  }

  function renderSimpleMarkdown(md) {
    const lines = String(md || "").split("\n");
    const out = [];
    let inTable = false;
    const inline = (s) => esc(s)
      .replace(/`([^`]+)`/g, "<code>$1</code>")
      .replace(/\*\*([^*]+)\*\*/g, "<strong>$1</strong>");
    for (const line of lines) {
      if (line.trim().startsWith("|")) {
        if (!inTable) { out.push("<table>"); inTable = true; }
        if (/^\|\s*---/.test(line.trim())) continue;
        const cells = line.trim().slice(1, -1).split("|").map((c) => `<td>${inline(c.trim())}</td>`).join("");
        out.push(`<tr>${cells}</tr>`);
        continue;
      } else if (inTable) {
        out.push("</table>");
        inTable = false;
      }
      if (line.startsWith("### ")) out.push(`<h3>${inline(line.slice(4))}</h3>`);
      else if (line.startsWith("## ")) out.push(`<h2>${inline(line.slice(3))}</h2>`);
      else if (line.startsWith("# ")) out.push(`<h1>${inline(line.slice(2))}</h1>`);
      else if (line.trim().startsWith("- ")) out.push(`<div>• ${inline(line.trim().slice(2))}</div>`);
      else if (line.trim() === "---") out.push(`<div class="divider"></div>`);
      else if (line.trim()) out.push(`<p>${inline(line)}</p>`);
    }
    if (inTable) out.push("</table>");
    return out.join("");
  }

  async function refreshDocs() {
    try {
      const [tr, pt, gs] = await Promise.all([
        api("/api/docs/tracking"),
        api("/api/docs/porting"),
        api("/api/docs/git-status"),
      ]);
      $("tracking-view").innerHTML = renderSimpleMarkdown(tr.markdown);
      $("porting-view").innerHTML = (pt.areas || []).map((a) => `
        <div class="porting-card">
          <div class="card-head" style="margin-bottom:4px">
            <span class="bold">${esc(a.name || a.id)}</span>
            <span class="badge badge-info">${esc(a.status || a.level || "-")}</span>
          </div>
          <div class="muted small">${esc((a.findings || []).slice(-2).join(" | "))}</div>
        </div>`).join("");
      $("git-status-grid").innerHTML = (gs.repos || []).map((r) => `
        <div class="repo-card">
          <div class="bold">${esc(r.repo)}</div>
          <div class="muted small mono">${esc(r.branch || r.error || "")}</div>
          <div class="small" style="margin-top:4px">${r.total_changes ? `${r.total_changes} 处改动` : "工作区干净"}</div>
        </div>`).join("");
    } catch (err) {
      toast(err.message, true);
    }
  }

  async function bootstrap() {
    try {
      await api("/api/auth/check");
      hideLogin();
      const [feats] = await Promise.all([api("/api/features"), refreshStatus(false), refreshImages()]);
      state.features = feats;
      renderFeaturesUI();
      connectSSE();
    } catch {
      showLogin();
    }
  }

  function bindUI() {
    $("login-form").onsubmit = async (ev) => {
      ev.preventDefault();
      $("login-error").classList.add("hidden");
      try {
        await api("/api/auth/login", { method: "POST", body: { token: $("token-input").value } });
        $("token-input").value = "";
        bootstrap();
      } catch (err) {
        $("login-error").textContent = err.message;
        $("login-error").classList.remove("hidden");
      }
    };
    $("btn-logout").onclick = async () => {
      await api("/api/auth/logout", { method: "POST", body: {} });
      showLogin();
    };
    $("confirm-cancel").onclick = closeConfirm;
    $("confirm-ok").onclick = async () => {
      const cb = state.confirmCb;
      closeConfirm();
      if (cb) {
        try { await cb(); } catch (err) { toast(err.message, true); }
      }
    };
    $("prompt-cancel").onclick = closePrompt;
    $("prompt-form").onsubmit = async (ev) => {
      ev.preventDefault();
      const cb = state.promptCb;
      const val = $("prompt-input").value;
      closePrompt();
      if (cb) {
        try { await cb(val); } catch (err) { toast(err.message, true); }
      }
    };
    window.addEventListener("keydown", (ev) => {
      if (ev.key === "Escape") {
        if (!$("confirm-overlay").classList.contains("hidden")) { closeConfirm(); return; }
        if (!$("prompt-overlay").classList.contains("hidden")) { closePrompt(); return; }
        if (state.activeTab === "kvm") { $("btn-kvm-release-all")?.click(); return; }
      }
      const tag = (ev.target && ev.target.tagName) ? ev.target.tagName.toLowerCase() : "";
      if (tag === "input" || tag === "textarea" || tag === "select") return;
      if (state.activeTab === "kvm") {
        if (ev.code === "Space") { ev.preventDefault(); fetchKvmFrame(true); }
        else if (ev.key === "h" || ev.key === "H") { api("/api/kvm/gesture", { method: "POST", body: { gesture: "home", rotation: Number($("kvm-rotation").value || 0) } }).catch(() => {}); }
        else if (ev.key === "f" || ev.key === "F") { $("btn-kvm-fullscreen")?.click(); }
      }
    });

    $("btn-quick-health").onclick = refreshQuickHealth;
    $("image-search").oninput = renderImages;
    $("btn-xnusu-refresh").onclick = refreshXnusu;
    $("btn-xnusu-hw-preset").onclick = () => runXnusuControl("hw-spoof", "preset", $("xnusu-hw-preset").value);
    document.querySelectorAll("[data-xnusu]").forEach((btn) => {
      btn.onclick = () => {
        const parts = btn.dataset.xnusu.split(":");
        runXnusuControl(parts[0], parts[1], parts[2] || "");
      };
    });
    $("sysctl-search").oninput = renderFeaturesUI;
    $("btn-sysctl-batch").onclick = async () => {
      const btn = $("btn-sysctl-batch");
      btn.disabled = true;
      try {
        const res = await api(`/api/sysctl-batch?group=${encodeURIComponent(state.sysctlGroup)}`);
        const items = res.items || {};
        let okCount = 0;
        for (const [name, item] of Object.entries(items)) {
          const outEl = document.querySelector(`[data-sval="${CSS.escape(name)}"]`);
          if (!outEl) continue;
          outEl.classList.remove("hidden");
          if (item.ok) { outEl.textContent = item.value; okCount++; }
          else { outEl.textContent = `ERR: ${item.error || "failed"}`; }
        }
        toast(`批量读取完成：${okCount} / ${Object.keys(items).length} 项成功`);
      } catch (err) { toast(err.message, true); }
      finally { btn.disabled = false; }
    };

    document.querySelectorAll("#sidebar-nav .nav-btn, #mobile-nav .bnav-btn").forEach((b) => {
      b.onclick = () => switchTab(b.dataset.tab);
    });
    document.querySelectorAll("#log-subtabs .subtab").forEach((b) => {
      b.onclick = () => selectLog(b.dataset.log);
    });

    $("btn-refresh-status").onclick = () => refreshStatus(true);
    $("btn-refresh-images").onclick = refreshImages;
    $("btn-uefi-ping").onclick = async () => {
      try {
        const res = await api("/api/action/uefi-cmd", { method: "POST", body: { command: "PING" } });
        toast(`UEFI PING: ${res.reply.trim() || "已发送"}`);
      } catch (err) { toast(err.message, true); }
    };
    $("btn-uefi-fb").onclick = () => showConfirm("UEFI 跳转 Fastboot", "向 SHENGUEFILOG 串口发送 FASTBOOT\\n。", "", async () => {
      await api("/api/action/uefi-cmd", { method: "POST", body: { command: "FASTBOOT", confirm: true } });
      toast("已发送 FASTBOOT 指令");
    });
    $("btn-ipad-fb").onclick = () => showConfirm("iPadOS 重启回 Fastboot", "以 root 执行 /usr/libexec/reboot-fastboot（优雅重启）。", "", async () => {
      const res = await api("/api/action/reboot-fastboot", { method: "POST", body: { mode: "orderly", confirm: true } });
      toast(res.ok ? "已触发重启回 Fastboot" : `失败: ${res.stderr}`, !res.ok);
    });
    $("btn-clear-sdam").onclick = async () => {
      try {
        const res = await api("/api/action/reboot-fastboot", { method: "POST", body: { mode: "clear" } });
        toast(res.ok ? "已清除 SDAM 标志" : `失败: ${res.stderr}`, !res.ok);
      } catch (err) { toast(err.message, true); }
    };
    $("btn-usbmux-toggle").onclick = async () => {
      try {
        const open = state.status && state.status.device.usbmux.port_open;
        const res = await api("/api/action/usbmux", { method: "POST", body: { action: open ? "restart" : "start" } });
        toast(`usbmux: open=${res.usbmux.port_open} pid=${res.usbmux.pid}`);
        refreshStatus(false);
      } catch (err) { toast(err.message, true); }
    };
    $("btn-rollback-kg").onclick = () => showConfirm("一键回滚 Known-Good", "把上次标记为 Known-Good 的稳定镜像刷入 boot_b 并重启。", state.status?.known_good || "(未标记)", async () => {
      const res = await api("/api/action/rollback-known-good", { method: "POST", body: { confirm: true } });
      toast(`已启动回滚任务: ${res.job.id}`);
      switchTab("logs");
      selectLog("uefi");
    });

    $("btn-flash-watch-latest").onclick = () => {
      const img = state.images.find((x) => x.name === "boot-12gb.img") || state.images[0];
      if (!img) return toast("无可用镜像", true);
      showConfirm("刷入 boot_b 并监控回退", "调用 run-sheng-unattended.sh (BOOT_MODE=flash-boot-b, UEFI_LOG=1, NO_REPACK=1, COLLECT_LOG=0)。", img.path, async () => {
        const res = await api("/api/action/flash-boot-b", { method: "POST", body: { image_path: img.path, mode: "watch", confirm: true, wait_seconds: 300 } });
        toast(`任务已启动: ${res.job.id}`);
        switchTab("logs");
        selectLog("job");
      });
    };
    $("btn-unattended-cycle").onclick = () => {
      const img = state.images.find((x) => x.name === "boot-12gb.img") || state.images[0];
      if (!img) return toast("无可用镜像", true);
      const autoreset = Number($("cycle-autoreset").value || 180);
      const wait = Number($("cycle-wait").value || 420);
      const extra = $("cycle-extra").value.trim();
      showConfirm("启动完整无人值守回归", "将刷入 boot_b、捕获 UEFI USB 日志、等待 autoreset 回退并用 fastboot boot linux-log.img 回读。", `image: ${img.path}\nautoreset: ${autoreset}s / wait: ${wait}s\nextra: ${extra || "(无)"}`, async () => {
        const res = await api("/api/action/unattended-cycle", {
          method: "POST",
          body: { image_path: img.path, autoreset_seconds: autoreset, wait_seconds: wait, extra_kernel_args: extra, confirm: true },
        });
        toast(`回归已启动: ${res.job.id}`);
        switchTab("logs");
        selectLog("job");
      });
    };
    $("btn-collect-linux-log").onclick = () => {
      const r = state.readers[0];
      if (!r) return toast("未找到 linux-log 读取器镜像", true);
      showConfirm("采集上一轮 Linux BootLog", "仅通过 fastboot boot 启动读取器（绝不刷入 boot_b）。", r.path, async () => {
        const res = await api("/api/action/collect-linux-log", { method: "POST", body: { reader_path: r.path, confirm: true } });
        toast(`采集任务已启动: ${res.job.id}`);
        switchTab("logs");
        selectLog("job");
      });
    };

    $("log-filter").oninput = renderLogs;
    $("log-only-err").onchange = renderLogs;
    $("btn-log-copy").onclick = async () => {
      try {
        await navigator.clipboard.writeText(currentLogLines().join("\n"));
        toast("已复制当前日志到剪贴板");
      } catch {
        toast("剪贴板复制失败（请使用下载功能）", true);
      }
    };
    $("btn-uefi-log-start").onclick = async () => {
      try { await api("/api/action/uefi-log", { method: "POST", body: { action: "start" } }); toast("已启动 UEFI USB 抓包"); refreshStatus(false); }
      catch (err) { toast(err.message, true); }
    };
    $("btn-uefi-log-stop").onclick = async () => {
      try { await api("/api/action/uefi-log", { method: "POST", body: { action: "stop" } }); toast("已停止 UEFI USB 抓包"); refreshStatus(false); }
      catch (err) { toast(err.message, true); }
    };
    $("btn-log-refresh").onclick = refreshActiveLog;
    $("btn-log-clear").onclick = () => {
      if (state.activeLog === "uefi") state.uefiLines = [];
      else if (state.activeLog === "job") state.jobLines = [];
      renderLogs();
    };
    $("btn-log-download").onclick = () => {
      const blob = new Blob([currentLogLines().join("\n")], { type: "text/plain;charset=utf-8" });
      const a = document.createElement("a");
      a.href = URL.createObjectURL(blob);
      a.download = `sheng-${state.activeLog}-${Date.now()}.log`;
      a.click();
      URL.revokeObjectURL(a.href);
    };

    $("btn-touch-refresh").onclick = refreshTouch;
    $("touch-auto").onchange = (ev) => {
      clearInterval(state.touchTimer);
      state.touchTimer = ev.target.checked ? setInterval(() => { if (state.activeTab === "diag") refreshTouch(); }, 5000) : null;
    };
    const canvas = $("touch-canvas");
    const inspectPoint = (ev) => {
      if (!state.touchData || !state.touchData.rows.length) return;
      const rect = canvas.getBoundingClientRect();
      const rows = state.touchData.rows;
      const c = Math.max(0, Math.min(rows[0].length - 1, Math.floor(((ev.clientX - rect.left) / rect.width) * rows[0].length)));
      const r = Math.max(0, Math.min(rows.length - 1, Math.floor(((ev.clientY - rect.top) / rect.height) * rows.length)));
      $("touch-hover").textContent = `(row=${r}, col=${c}) delta=${rows[r][c]}`;
    };
    canvas.onmousemove = inspectPoint;
    canvas.onclick = inspectPoint;

    $("btn-wifi-refresh").onclick = refreshWifi;
    $("btn-shell-run").onclick = () => {
      const cmd = $("shell-cmd").value.trim();
      if (!cmd) return;
      if (cmd.includes("reboot-fastboot") && !cmd.includes("--clear")) {
        showConfirm("确认执行命令", "检测到 reboot-fastboot 命令", cmd, () => execShell(cmd, true));
      } else {
        execShell(cmd, false);
      }
    };
    $("btn-reload-features").onclick = async () => {
      try {
        await api("/api/features/reload", { method: "POST", body: {} });
        state.features = await api("/api/features");
        renderFeaturesUI();
        toast("已重载 features.toml");
      } catch (err) { toast(err.message, true); }
    };

    $("btn-run-wifi-all").onclick = async () => {
      try {
        const res = await api("/api/tests/wifi-all", { method: "POST", body: {} });
        toast(`已启动全部 Wi-Fi 测试: ${res.job.id}`);
        switchTab("logs");
        selectLog("job");
      } catch (err) { toast(err.message, true); }
    };
    $("btn-cancel-job").onclick = () => showConfirm("中止当前任务", "将向当前运行任务进程组发送 SIGTERM。", "", async () => {
      const res = await api("/api/jobs/cancel", { method: "POST", body: {} });
      toast(res.ok ? "已发送中止信号" : res.error, !res.ok);
    });
    $("btn-refresh-jobs").onclick = refreshJobs;
    $("btn-refresh-docs").onclick = refreshDocs;

    $("btn-kvm-start").onclick = startKvmLoop;
    $("btn-kvm-stop").onclick = () => stopKvmLoop(true);
    $("btn-kvm-once").onclick = () => fetchKvmFrame(true);
    $("btn-kvm-hd").onclick = captureKvmHd;
    $("btn-kvm-fullscreen").onclick = () => {
      const st = $("kvm-stage");
      if (!document.fullscreenElement) st?.requestFullscreen?.().catch(() => {});
      else document.exitFullscreen?.().catch(() => {});
    };
    $("kvm-interval").onchange = () => { if (state.kvmRunning) startKvmLoop(); };
    $("kvm-rotation").onchange = () => { if (state.kvmRunning) fetchKvmFrame(true); };
    $("btn-kvm-release-all").onclick = async () => {
      state.kvmDown = false;
      state.kvmPendingMove = null;
      state.kvmTouchQueue = [];
      showKvmRipple(0, 0, false);
      try {
        const res = await api("/api/kvm/touch", { method: "POST", body: { action: "rel" } });
        toast(res.ok ? "已释放所有远程触点" : `释放失败: ${res.stderr}`, !res.ok);
      } catch (err) { toast(err.message, true); }
    };
    document.querySelectorAll("[data-kvm-btn]").forEach((btn) => {
      btn.onclick = async () => {
        try {
          const b = btn.dataset.kvmBtn;
          const ms = Number(btn.dataset.kvmMs || 150);
          const res = await api("/api/kvm/button", { method: "POST", body: { button: b, ms } });
          toast(res.ok ? `已发送按键 ${b} (${ms}ms)` : `失败: ${res.stderr}`, !res.ok);
        } catch (err) { toast(err.message, true); }
      };
    });
    document.querySelectorAll("[data-kvm-gesture]").forEach((btn) => {
      btn.onclick = async () => {
        try {
          const g = btn.dataset.kvmGesture;
          const rot = Number($("kvm-rotation").value || 0);
          const res = await api("/api/kvm/gesture", { method: "POST", body: { gesture: g, rotation: rot } });
          toast(res.ok ? `已执行手势 ${g}` : `失败: ${res.stderr}`, !res.ok);
        } catch (err) { toast(err.message, true); }
      };
    });
    const kvmCanvas = $("kvm-canvas");
    const sendUp = () => {
      if (!state.kvmDown) return;
      state.kvmDown = false;
      showKvmRipple(0, 0, false);
      enqueueKvmTouch({ action: "up", id: 1 });
    };
    kvmCanvas.onpointerdown = (ev) => {
      if (!$("kvm-input-enable").checked) return;
      ev.preventDefault();
      kvmCanvas.setPointerCapture?.(ev.pointerId);
      state.kvmDown = true;
      state.kvmLastMoveTs = performance.now();
      const c = kvmPointerCoords(ev);
      showKvmRipple(c.nx, c.ny, true);
      enqueueKvmTouch({ action: "down", id: 1, ...c });
    };
    kvmCanvas.onpointermove = (ev) => {
      if (!state.kvmDown || !$("kvm-input-enable").checked) return;
      const now = performance.now();
      if (now - state.kvmLastMoveTs < 24) return;
      state.kvmLastMoveTs = now;
      const c = kvmPointerCoords(ev);
      showKvmRipple(c.nx, c.ny, true);
      enqueueKvmTouch({ action: "move", id: 1, ...c });
    };
    kvmCanvas.onpointerup = sendUp;
    kvmCanvas.onpointercancel = sendUp;
    kvmCanvas.onpointerleave = sendUp;
    window.addEventListener("blur", sendUp);
  }

  bindUI();
  bootstrap();
})();
