/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gamepad.js — Unified Physical Gamepad Support for WebAssembly Launcher & Engine
 *
 * Supports Xbox (360 / One / Series X|S), PlayStation (DualShock 3/4 / DualSense),
 * and Generic USB/Bluetooth HID controllers (standard & non-standard layouts).
 *
 * Open-source standards & libraries integrated/adapted:
 *  - W3C Gamepad API (W3C Web Applications Working Group)
 *  - SDL_GameControllerDB (Gabriel Jacobo / gabomdq & contributors, zlib license)
 *  - Gamecontroller.js / Joypad.js normalization patterns (Alvaro Montoro / Arshdeep Singh, MIT)
 *
 * See CREDITS_GAMEPAD_LIBS.md for full attribution and licenses.
 */
(function () {
  "use strict";

  const STORAGE_KEY = "hm2_gamepad_cfg_v1";

  const SLOT_LABELS = [
    "Botão A (Xbox) / ✕ Cruz (PS)",
    "Botão B (Xbox) / ○ Bola (PS)",
    "Botão X (Xbox) / □ Quadrado (PS)",
    "Botão Y (Xbox) / △ Triângulo (PS)",
    "Botão LB / L1 (Zoom-)",
    "Botão RB / R1 (Zoom+)",
    "Gatilho LT / L2",
    "Gatilho RT / R2",
    "Clique Analógico Esq. (L3)",
    "Clique Analógico Dir. (R3)",
    "Start / Options",
    "Select / Back / Share",
    "D-Pad Cima (▲)",
    "D-Pad Baixo (▼)",
    "D-Pad Esquerda (◀)",
    "D-Pad Direita (▶)"
  ];

  const ACTION_OPTIONS = [
    { label: "Usar / Interagir (E)",        type: "key",   code: "KeyE",         key: "e" },
    { label: "Atirar / Atacar (Mouse Esq)", type: "mouse", button: 0 },
    { label: "Mirar / Zoom (Mouse Dir)",    type: "mouse", button: 2 },
    { label: "Agachar / Furtivo (LCtrl)",   type: "key",   code: "ControlLeft",  key: "Control" },
    { label: "Recarregar Arma (R)",         type: "key",   code: "KeyR",         key: "r" },
    { label: "Inventário (I)",              type: "key",   code: "KeyI",         key: "i" },
    { label: "Correr / Sprint (LShift)",    type: "key",   code: "ShiftLeft",    key: "Shift" },
    { label: "Câmera 1ª/3ª Pessoa (F1)",    type: "key",   code: "F1",           key: "F1" },
    { label: "Arma Anterior / Zoom- ([)",   type: "key",   code: "BracketLeft",  key: "[" },
    { label: "Próxima Arma / Zoom+ (])",    type: "key",   code: "BracketRight", key: "]" },
    { label: "Menu / Pausa (ESC)",          type: "key",   code: "Escape",       key: "Escape" },
    { label: "Mapa (M)",                    type: "key",   code: "KeyM",         key: "m" },
    { label: "Binóculos (B)",               type: "key",   code: "KeyB",         key: "b" },
    { label: "Largar Item (G)",             type: "key",   code: "KeyG",         key: "g" },
    { label: "Inclinar Esquerda (Q)",       type: "key",   code: "KeyQ",         key: "q" },
    { label: "Inclinar Direita (Z)",        type: "key",   code: "KeyZ",         key: "z" },
    { label: "Confirmar (Enter)",           type: "key",   code: "Enter",        key: "Enter" },
    { label: "Ação / Espaço (Space)",       type: "key",   code: "Space",        key: " " },
    { label: "Botão Meio Mouse (MMB)",      type: "mouse", button: 1 },
    { label: "Desativado (Nenhum)",         type: "none" }
  ];

  /* Default binding indices into ACTION_OPTIONS for the 16 slots */
  const DEFAULT_BINDS = [
    0,  /* A -> Use (E) */
    3,  /* B -> Crouch (LCtrl) */
    4,  /* X -> Reload (R) */
    5,  /* Y -> Inventory (I) */
    8,  /* L1 -> Prev Weapon / Zoom- */
    9,  /* R1 -> Next Weapon / Zoom+ */
    2,  /* L2 -> Aim (RMB) */
    1,  /* R2 -> Fire (LMB) */
    6,  /* L3 -> Sprint (LShift) */
    7,  /* R3 -> Camera 1st/3rd (F1) */
    10, /* Start -> Menu (ESC) */
    11, /* Select -> Map (M) */
    12, /* D-Pad Up -> Binoculars (B) */
    13, /* D-Pad Down -> Drop (G) */
    14, /* D-Pad Left -> Lean Left (Q) */
    15  /* D-Pad Right -> Lean Right (Z) */
  ];

  function createDefaultConfig() {
    return {
      enabled: true,
      profile: "auto",
      sensitivity: 15.5,
      deadzone: 0.18,
      invertY: false,
      binds: DEFAULT_BINDS.slice()
    };
  }

  function loadConfig() {
    const def = createDefaultConfig();
    try {
      const raw = localStorage.getItem(STORAGE_KEY);
      if (!raw) return def;
      const o = JSON.parse(raw);
      def.enabled = o.enabled !== false;
      if (["auto", "xbox", "playstation", "generic"].includes(o.profile)) {
        def.profile = o.profile;
      }
      if (typeof o.sensitivity === "number") {
        def.sensitivity = Math.min(32, Math.max(4, o.sensitivity));
      }
      if (typeof o.deadzone === "number") {
        def.deadzone = Math.min(0.35, Math.max(0.05, o.deadzone));
      }
      def.invertY = !!o.invertY;
      if (Array.isArray(o.binds) && o.binds.length === 16) {
        def.binds = o.binds.map((v, idx) => {
          const n = Number(v);
          return Number.isInteger(n) && n >= 0 && n < ACTION_OPTIONS.length ? n : DEFAULT_BINDS[idx];
        });
      }
    } catch (_) {}
    return def;
  }

  function saveConfig(cfg) {
    try {
      localStorage.setItem(STORAGE_KEY, JSON.stringify(cfg));
    } catch (_) {}
  }

  function classifyGamepadId(id) {
    const low = String(id || "").toLowerCase();
    if (low.includes("045e") || low.includes("xbox") || low.includes("xinput") || low.includes("x-box")) {
      return { code: "xbox", label: "Xbox" };
    }
    if (
      low.includes("054c") || low.includes("sony") || low.includes("playstation") ||
      low.includes("dualshock") || low.includes("dualsense") || low.includes("wireless controller")
    ) {
      return { code: "playstation", label: "PlayStation" };
    }
    return { code: "generic", label: "Genérico HID" };
  }

  function getConnectedGamepads() {
    if (!navigator.getGamepads) return [];
    const raw = navigator.getGamepads();
    const list = [];
    for (let i = 0; i < raw.length; i++) {
      if (raw[i] && raw[i].connected) list.push(raw[i]);
    }
    return list;
  }

  /* Normalize both W3C "standard" and non-standard generic/PlayStation HID layouts */
  function readNormalizedState(gp, profileOverride) {
    const btns = gp.buttons || [];
    const axes = gp.axes || [];
    const pressed = (idx, thr = 0.35) => {
      const b = btns[idx];
      if (!b) return false;
      return !!(b.pressed || (typeof b.value === "number" && b.value > thr));
    };
    const axis = (idx) => (typeof axes[idx] === "number" && isFinite(axes[idx]) ? axes[idx] : 0);

    const isStandard = gp.mapping === "standard";
    const detected = classifyGamepadId(gp.id).code;
    const prof = profileOverride && profileOverride !== "auto" ? profileOverride : detected;

    const out = {
      lx: axis(0),
      ly: axis(1),
      rx: axis(2),
      ry: axis(3),
      slots: new Array(16).fill(false)
    };

    if (isStandard) {
      /* W3C Standard Gamepad layout (Chrome/Edge/Firefox/Safari for Xbox, DS4, DualSense, 8BitDo, etc.) */
      out.slots[0]  = pressed(0);  /* A / Cross */
      out.slots[1]  = pressed(1);  /* B / Circle */
      out.slots[2]  = pressed(2);  /* X / Square */
      out.slots[3]  = pressed(3);  /* Y / Triangle */
      out.slots[4]  = pressed(4);  /* LB / L1 */
      out.slots[5]  = pressed(5);  /* RB / R1 */
      out.slots[6]  = pressed(6);  /* LT / L2 */
      out.slots[7]  = pressed(7);  /* RT / R2 */
      out.slots[11] = pressed(8);  /* Select / Back / Share */
      out.slots[10] = pressed(9);  /* Start / Options */
      out.slots[8]  = pressed(10); /* L3 */
      out.slots[9]  = pressed(11); /* R3 */
      out.slots[12] = pressed(12); /* D-Pad Up */
      out.slots[13] = pressed(13); /* D-Pad Down */
      out.slots[14] = pressed(14); /* D-Pad Left */
      out.slots[15] = pressed(15); /* D-Pad Right */
      return out;
    }

    /* Non-standard HID fallback (SDL_GameControllerDB-inspired normalization for Linux/Windows raw browsers) */
    if (prof === "playstation") {
      out.rx = axes.length > 5 ? axis(2) : axis(2);
      out.ry = axes.length > 5 ? axis(5) : axis(3);
      out.slots[2]  = pressed(0);  /* Square */
      out.slots[0]  = pressed(1);  /* Cross */
      out.slots[1]  = pressed(2);  /* Circle */
      out.slots[3]  = pressed(3);  /* Triangle */
      out.slots[4]  = pressed(4);  /* L1 */
      out.slots[5]  = pressed(5);  /* R1 */
      out.slots[6]  = pressed(6) || (axes.length > 3 && axis(3) > 0.25);
      out.slots[7]  = pressed(7) || (axes.length > 4 && axis(4) > 0.25);
      out.slots[11] = pressed(8);  /* Share */
      out.slots[10] = pressed(9);  /* Options */
      out.slots[8]  = pressed(10); /* L3 */
      out.slots[9]  = pressed(11); /* R3 */
    } else {
      out.slots[0]  = pressed(0);
      out.slots[1]  = pressed(1);
      out.slots[2]  = pressed(2);
      out.slots[3]  = pressed(3);
      out.slots[4]  = pressed(4);
      out.slots[5]  = pressed(5);
      out.slots[6]  = pressed(6);
      out.slots[7]  = pressed(7);
      out.slots[11] = pressed(8);
      out.slots[10] = pressed(9);
      out.slots[8]  = pressed(10);
      out.slots[9]  = pressed(11);
    }

    /* Hat axis fallback for generic USB controllers (axis 9 or axes 6/7) */
    if (axes.length >= 8) {
      const hx = axis(6), hy = axis(7);
      if (hy < -0.5) out.slots[12] = true;
      if (hy >  0.5) out.slots[13] = true;
      if (hx < -0.5) out.slots[14] = true;
      if (hx >  0.5) out.slots[15] = true;
    }
    return out;
  }

  /* ==========================================================================
   * Event Dispatch into WebAssembly Engine
   * ========================================================================== */
  let config = loadConfig();
  let engineActive = false;
  let rafId = 0;
  let lastTs = 0;
  let accumX = 0;
  let accumY = 0;
  const prevSlots = new Array(16).fill(false);
  const prevLs = [false, false, false, false]; /* W, A, S, D */

  function dispatchKey(code, key, down) {
    const ev = new KeyboardEvent(down ? "keydown" : "keyup", {
      code: code,
      key: key || code,
      bubbles: true,
      cancelable: true
    });
    window.dispatchEvent(ev);
  }

  function dispatchMouseBtn(button, down) {
    const canvas = document.getElementById("canvas");
    if (!canvas) return;
    const ev = new MouseEvent(down ? "mousedown" : "mouseup", {
      button: button,
      buttons: down ? (button === 2 ? 2 : 1) : 0,
      bubbles: true,
      cancelable: true
    });
    canvas.dispatchEvent(ev);
  }

  function dispatchMouseDelta(dx, dy) {
    const ev = new MouseEvent("mousemove", {
      clientX: 0,
      clientY: 0,
      bubbles: true,
      cancelable: true
    });
    try { Object.defineProperty(ev, "movementX", { value: dx }); } catch (_) {}
    try { Object.defineProperty(ev, "movementY", { value: dy }); } catch (_) {}
    document.dispatchEvent(ev);
  }

  function emitSlot(slotIdx, down) {
    const actIdx = config.binds[slotIdx];
    const act = ACTION_OPTIONS[actIdx];
    if (!act || act.type === "none") return;
    if (act.type === "mouse") {
      dispatchMouseBtn(act.button, down);
    } else if (act.type === "key") {
      dispatchKey(act.code, act.key, down);
      if (slotIdx === 0 && act.code === "KeyE") {
        dispatchKey("Enter", "Enter", down);
      }
    }
  }

  function releaseAll() {
    for (let i = 0; i < 16; i++) {
      if (prevSlots[i]) {
        prevSlots[i] = false;
        emitSlot(i, false);
      }
    }
    const lsCodes = ["KeyW", "KeyA", "KeyS", "KeyD"];
    const lsKeys  = ["w", "a", "s", "d"];
    const arrCodes = ["ArrowUp", "ArrowLeft", "ArrowDown", "ArrowRight"];
    for (let i = 0; i < 4; i++) {
      if (prevLs[i]) {
        prevLs[i] = false;
        dispatchKey(lsCodes[i], lsKeys[i], false);
        dispatchKey(arrCodes[i], arrCodes[i], false);
      }
    }
    accumX = 0;
    accumY = 0;
  }

  function pollLoop(ts) {
    rafId = requestAnimationFrame(pollLoop);
    if (!engineActive || !config.enabled) {
      releaseAll();
      lastTs = ts;
      return;
    }

    const dt = lastTs ? Math.min(0.05, (ts - lastTs) / 1000) : (1 / 60);
    lastTs = ts;

    const pads = getConnectedGamepads();
    if (pads.length === 0) {
      releaseAll();
      return;
    }

    const st = readNormalizedState(pads[0], config.profile);

    /* 1. Digital & Trigger buttons */
    for (let i = 0; i < 16; i++) {
      if (st.slots[i] !== prevSlots[i]) {
        prevSlots[i] = st.slots[i];
        emitSlot(i, st.slots[i]);
      }
    }

    /* 2. Left stick -> WASD + Arrow keys */
    const dead = config.deadzone;
    const thr = Math.min(0.5, dead + 0.14);
    const wantLs = [st.ly < -thr, st.lx < -thr, st.ly > thr, st.lx > thr];
    const lsCodes = ["KeyW", "KeyA", "KeyS", "KeyD"];
    const lsKeys  = ["w", "a", "s", "d"];
    const arrCodes = ["ArrowUp", "ArrowLeft", "ArrowDown", "ArrowRight"];
    for (let i = 0; i < 4; i++) {
      if (wantLs[i] !== prevLs[i]) {
        prevLs[i] = wantLs[i];
        dispatchKey(lsCodes[i], lsKeys[i], wantLs[i]);
        dispatchKey(arrCodes[i], arrCodes[i], wantLs[i]);
      }
    }

    /* 3. Right stick -> smooth quadratic camera look */
    const mag = Math.hypot(st.rx, st.ry);
    if (mag > dead) {
      const norm = Math.min(1, (mag - dead) / Math.max(0.05, 1 - dead));
      const curved = norm * norm;
      const ySign = config.invertY ? -1 : 1;
      const dtScale = dt * 60;
      accumX += (st.rx / mag) * curved * config.sensitivity * dtScale;
      accumY += (st.ry / mag) * curved * config.sensitivity * ySign * dtScale;
      const dx = Math.trunc(accumX);
      const dy = Math.trunc(accumY);
      if (dx !== 0 || dy !== 0) {
        accumX -= dx;
        accumY -= dy;
        dispatchMouseDelta(dx, dy);
      }
    } else {
      accumX = 0;
      accumY = 0;
    }
  }

  /* ==========================================================================
   * Launcher & In-Game Modal UI Binding
   * ========================================================================== */
  function updateStatusBadges() {
    const pads = getConnectedGamepads();
    const modalStatus = document.getElementById("gp-detect-status");
    const launcherBadge = document.getElementById("gp-launcher-badge");
    let text = "Nenhum controle conectado (pressione qualquer botão no controle)";
    let shortBadge = "Controle";
    let connected = false;
    if (pads.length > 0) {
      connected = true;
      const info = classifyGamepadId(pads[0].id);
      const cleanName = pads[0].id.length > 48 ? pads[0].id.slice(0, 48) + "…" : pads[0].id;
      text = `Conectado: ${cleanName} [${info.label}]`;
      shortBadge = `Controle (${info.label})`;
    }
    if (modalStatus) {
      modalStatus.textContent = text;
      modalStatus.classList.toggle("gp-ok", connected);
    }
    if (launcherBadge) {
      launcherBadge.textContent = shortBadge;
    }
  }

  function populateModal() {
    const chkEn   = document.getElementById("gp-enabled");
    const selProf = document.getElementById("gp-profile");
    const rngSens = document.getElementById("gp-sens");
    const lblSens = document.getElementById("gp-sens-val");
    const rngDead = document.getElementById("gp-dead");
    const lblDead = document.getElementById("gp-dead-val");
    const chkInvY = document.getElementById("gp-invy");
    const grid    = document.getElementById("gp-binds-grid");
    if (!chkEn || !grid) return;

    chkEn.checked = config.enabled;
    selProf.value = config.profile;
    rngSens.value = String(config.sensitivity);
    lblSens.textContent = config.sensitivity.toFixed(1);
    rngDead.value = String(Math.round(config.deadzone * 100));
    lblDead.textContent = Math.round(config.deadzone * 100) + "%";
    chkInvY.checked = config.invertY;

    grid.innerHTML = "";
    for (let i = 0; i < 16; i++) {
      const row = document.createElement("label");
      row.className = "gp-bind-row";
      const sp = document.createElement("span");
      sp.textContent = SLOT_LABELS[i];
      const sel = document.createElement("select");
      sel.dataset.slot = String(i);
      ACTION_OPTIONS.forEach((opt, idx) => {
        const o = document.createElement("option");
        o.value = String(idx);
        o.textContent = opt.label;
        if (config.binds[i] === idx) o.selected = true;
        sel.appendChild(o);
      });
      row.appendChild(sp);
      row.appendChild(sel);
      grid.appendChild(row);
    }
    updateStatusBadges();
  }

  function pullModalAndSave() {
    const chkEn   = document.getElementById("gp-enabled");
    const selProf = document.getElementById("gp-profile");
    const rngSens = document.getElementById("gp-sens");
    const rngDead = document.getElementById("gp-dead");
    const chkInvY = document.getElementById("gp-invy");
    const grid    = document.getElementById("gp-binds-grid");
    if (!chkEn || !grid) return;

    config.enabled = chkEn.checked;
    config.profile = selProf.value;
    config.sensitivity = Number(rngSens.value);
    config.deadzone = Number(rngDead.value) / 100;
    config.invertY = chkInvY.checked;
    grid.querySelectorAll("select[data-slot]").forEach((sel) => {
      const slot = Number(sel.dataset.slot);
      config.binds[slot] = Number(sel.value);
    });
    saveConfig(config);
  }

  function initUI() {
    const modal    = document.getElementById("gamepad-modal");
    const btnOpen1 = document.getElementById("btn-gamepad-cfg");
    const btnOpen2 = document.getElementById("btn-stage-gamepad");
    const btnClose = document.getElementById("gp-btn-close");
    const btnSave  = document.getElementById("gp-btn-save");
    const btnReset = document.getElementById("gp-btn-reset");
    const btnDet   = document.getElementById("gp-btn-detect");
    const rngSens  = document.getElementById("gp-sens");
    const lblSens  = document.getElementById("gp-sens-val");
    const rngDead  = document.getElementById("gp-dead");
    const lblDead  = document.getElementById("gp-dead-val");

    const openModal = () => {
      if (!modal) return;
      populateModal();
      modal.classList.remove("hidden");
    };
    const closeModal = () => {
      if (modal) modal.classList.add("hidden");
    };

    if (btnOpen1) btnOpen1.addEventListener("click", openModal);
    if (btnOpen2) btnOpen2.addEventListener("click", openModal);
    if (btnClose) btnClose.addEventListener("click", closeModal);
    if (btnDet)   btnDet.addEventListener("click", updateStatusBadges);
    if (btnReset) {
      btnReset.addEventListener("click", () => {
        config = createDefaultConfig();
        populateModal();
      });
    }
    if (btnSave) {
      btnSave.addEventListener("click", () => {
        pullModalAndSave();
        closeModal();
      });
    }
    if (rngSens && lblSens) {
      rngSens.addEventListener("input", () => {
        lblSens.textContent = Number(rngSens.value).toFixed(1);
      });
    }
    if (rngDead && lblDead) {
      rngDead.addEventListener("input", () => {
        lblDead.textContent = rngDead.value + "%";
      });
    }

    window.addEventListener("gamepadconnected", updateStatusBadges);
    window.addEventListener("gamepaddisconnected", updateStatusBadges);
    updateStatusBadges();

    if (!rafId) rafId = requestAnimationFrame(pollLoop);
  }

  window.HM2Gamepad = {
    setEngineActive(active) {
      engineActive = !!active;
      if (!engineActive) releaseAll();
    },
    getConfig() {
      return config;
    },
    refreshStatus: updateStatusBadges
  };

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", initUI);
  } else {
    initUI();
  }
})();
