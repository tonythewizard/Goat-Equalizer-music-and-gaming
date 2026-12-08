/* GOAT Equalizer — Vanilla JS Frontend (SealFriend-v2 philosophy: zero frameworks/bundlers) */
(function () {
  "use strict";

  const invoke = window.__TAURI__?.core?.invoke;
  const listen = window.__TAURI__?.event?.listen;
  const i18n = window.GoatI18n;
  const t = (k, v) => i18n.t(k, v);

  const state = {
    settings: null,
    resolvedLang: "en",
    systemLang: "en",
    appVersion: "0.1.0",
    latestUpdate: null,
    presets: [],
    devices: [],
    eqCurve: [],
    eqBandCurves: [],
    compCurve: [],
    selectedBand: 0,
    hoveredBand: -1,
    draggingBand: -1,
    altSoloActive: false,
    telemetry: null,
    smoothBins: null,
    peakHoldBins: null,
    frozenBins: null,
    frozenPeaks: null,
    spectrumVisible: true,
    peakFinderOn: true,
    spectrumFrozen: false,
    eqRangeDb: 18,
    peakHitBoxes: [],
    previewRunning: false,
    platform: "windows",
    autoProcess: null,
    openDrawer: null,
    saveTimer: null,
    undoStack: [],
    redoStack: [],
    dirty: false,
    historyTimer: null,
    pendingSnapshot: null,
    telemetryInFlight: false,
    ctxBandIdx: -1,
    aiEnabled: false,
    aiAutoScene: false,
    aiSnapshot: null,
    aiInFlight: false,
    renameTargetId: null,
    importTargetId: null,
  };

  /* Signature FabFilter Pro-Q multi-band color palette */
  const BAND_COLORS = [
    "#f59e0b", "#38bdf8", "#34d399", "#f472b6", "#a78bfa", "#fb7185",
    "#22d3ee", "#a3e635", "#fb923c", "#60a5fa", "#2dd4bf", "#e879f9",
  ];
  function bandColor(idx) {
    return BAND_COLORS[idx % BAND_COLORS.length];
  }
  function bandHasSlope(type) {
    return ["low_shelf", "high_shelf", "high_pass", "low_pass", "tilt_shelf"].includes(type);
  }
  function bandHasGain(type) {
    return !["high_pass", "low_pass", "notch", "band_pass"].includes(type);
  }

  const $ = (id) => document.getElementById(id);

  function showToast(msg) {
    const el = $("toast");
    el.textContent = msg;
    el.classList.add("show");
    clearTimeout(el._t);
    el._t = setTimeout(() => el.classList.remove("show"), 2800);
  }

  /* ---- Log frequency mapping (20 Hz .. 20 kHz) ---- */
  const MIN_FREQ = 20;
  const MAX_FREQ = 20000;
  const LOG_MIN = Math.log(MIN_FREQ);
  const LOG_MAX = Math.log(MAX_FREQ);

  function freqToNorm(f) {
    const clamped = Math.max(MIN_FREQ, Math.min(MAX_FREQ, f));
    return (Math.log(clamped) - LOG_MIN) / (LOG_MAX - LOG_MIN);
  }
  function normToFreq(norm) {
    const c = Math.max(0, Math.min(1, norm));
    return Math.exp(LOG_MIN + c * (LOG_MAX - LOG_MIN));
  }
  function formatFreq(f) {
    return f >= 1000 ? `${(f / 1000).toFixed(f >= 10000 ? 1 : 2)} kHz` : `${Math.round(f)} Hz`;
  }

  function cloneConfig(cfg) {
    return JSON.parse(JSON.stringify(cfg));
  }

  function updateHistoryButtons() {
    $("btn-undo").disabled = state.undoStack.length === 0;
    $("btn-redo").disabled = state.redoStack.length === 0;
    $("btn-preset-save").classList.toggle("dirty", state.dirty);
    $("btn-preset-save").title = t("tip_save");
    $("btn-preset-save-as").title = t("tip_save_as");
    $("btn-preset-rename").title = t("tip_rename");
    $("btn-preset-import-txt").title = t("tip_import_txt");
    $("btn-preset-export-txt").title = t("tip_export_txt");
    $("btn-preset-reset").title = t("tip_reset_default");
    $("btn-undo").title = t("tip_undo");
    $("btn-redo").title = t("tip_redo");
  }

  function recordUndoPoint(beforeCfg) {
    if (!beforeCfg) return;
    state.undoStack.push(cloneConfig(beforeCfg));
    if (state.undoStack.length > 50) state.undoStack.shift();
    state.redoStack = [];
    state.dirty = true;
    updateHistoryButtons();
  }

  /* Group rapid slider/wheel changes into one clean undo step & persist final settings once idle */
  function beginContinuousEdit() {
    if (!state.pendingSnapshot && state.settings) {
      state.pendingSnapshot = cloneConfig(state.settings.config);
    }
    clearTimeout(state.historyTimer);
    state.historyTimer = setTimeout(() => {
      if (state.pendingSnapshot) {
        recordUndoPoint(state.pendingSnapshot);
        state.pendingSnapshot = null;
        pushConfig(true);
      }
    }, 350);
  }

  function commitContinuousEditNow() {
    clearTimeout(state.historyTimer);
    if (state.pendingSnapshot) {
      recordUndoPoint(state.pendingSnapshot);
      state.pendingSnapshot = null;
    }
  }

  function doUndo() {
    commitContinuousEditNow();
    if (!state.undoStack.length || !state.settings) return;
    state.redoStack.push(cloneConfig(state.settings.config));
    state.settings.config = state.undoStack.pop();
    state.dirty = true;
    syncAllConfigControls();
    pushConfig(true);
    updateHistoryButtons();
  }

  function doRedo() {
    commitContinuousEditNow();
    if (!state.redoStack.length || !state.settings) return;
    state.undoStack.push(cloneConfig(state.settings.config));
    state.settings.config = state.redoStack.pop();
    state.dirty = true;
    syncAllConfigControls();
    pushConfig(true);
    updateHistoryButtons();
  }

  function syncAllConfigControls() {
    syncHeaderAndStatus();
    syncEqControls();
    syncWarmthControls();
    syncCompControls();
    syncLimiterControls();
  }

  /* ---- Sync config changes to C11 DSP via Tauri -> Lock-Free SHM ---- */
  function pushConfig(immediate = false) {
    if (!invoke || !state.settings) return;
    const persist = Boolean(immediate);
    const run = async () => {
      try {
        const res = await invoke("update_config", {
          config: state.settings.config,
          persist,
        });
        state.eqCurve = res.eq_curve;
        state.eqBandCurves = res.eq_band_curves || [];
        state.compCurve = res.comp_curve;
        drawEqCanvas();
        drawCompCanvas();
      } catch (e) {
        console.error(e);
      }
    };
    if (immediate) {
      clearTimeout(state.saveTimer);
      run();
    } else {
      clearTimeout(state.saveTimer);
      state.saveTimer = setTimeout(run, 16);
    }
    syncHeaderAndStatus();
  }

  async function savePreferences() {
    if (!invoke || !state.settings) return;
    try {
      const res = await invoke("update_preferences", {
        prefs: {
          theme: state.settings.theme,
          language: state.settings.language,
          auto_switch_games: state.settings.auto_switch_games,
          minimize_to_tray: state.settings.minimize_to_tray,
          auto_check_updates: state.settings.auto_check_updates,
          update_repo: state.settings.update_repo,
        },
      });
      if (res.resolved_language && res.resolved_language !== state.resolvedLang) {
        state.resolvedLang = res.resolved_language;
        applyLanguageUI();
      }
    } catch (e) {
      showToast(String(e));
    }
  }

  function applyLanguageUI() {
    i18n.setLang(state.resolvedLang);
    const sysTag = state.systemLang.toUpperCase();
    $("opt-lang-auto").textContent = `${t("lang_auto")} (${sysTag})`;
    $("devices-subtitle").textContent =
      state.platform === "windows" ? t("devices_sub_win") : t("devices_sub_linux");
    if (state.settings) {
      syncHeaderAndStatus();
      syncEqControls();
      syncWarmthControls();
      syncCompControls();
      syncLimiterControls();
      syncAiAssistUI();
      renderTopbarPresets();
      renderPresets();
      renderAudioSources();
      updateHistoryButtons();
      drawEqCanvas();
      if (state.openDrawer === "comp") drawCompCanvas();
    }
    if (state.latestUpdate) {
      renderUpdateState(state.latestUpdate);
    }
  }

  /* ---- Navigation ---- */
  function switchView(target) {
    if (!$("eq-node-menu").hidden) closeNodeContextMenu();
    document.querySelectorAll(".nav-btn").forEach((b) => b.classList.toggle("active", b.dataset.view === target));
    document.querySelectorAll(".view").forEach((v) => v.classList.toggle("active", v.id === `view-${target}`));
    if (target === "eq") {
      setTimeout(() => {
        drawEqCanvas();
        if (state.openDrawer === "comp") drawCompCanvas();
      }, 20);
    }
    if (target === "settings") refreshDevices();
  }

  document.querySelectorAll(".nav-btn").forEach((btn) => {
    btn.addEventListener("click", () => switchView(btn.dataset.view));
  });

  /* ---- Bottom Dock Expand/Collapse for Neural Warmth, Compressor & Limiter ---- */
  function toggleDrawer(which) {
    state.openDrawer = state.openDrawer === which ? null : which;
    const warmthOpen = state.openDrawer === "warmth";
    const compOpen = state.openDrawer === "comp";
    const limOpen = state.openDrawer === "limiter";
    $("drawer-warmth").hidden = !warmthOpen;
    $("drawer-comp").hidden = !compOpen;
    $("drawer-limiter").hidden = !limOpen;
    $("dock-warmth").classList.toggle("expanded", warmthOpen);
    $("dock-comp").classList.toggle("expanded", compOpen);
    $("dock-limiter").classList.toggle("expanded", limOpen);

    if (warmthOpen) {
      setTimeout(() => {
        $("drawer-warmth").scrollIntoView({ behavior: "smooth", block: "nearest" });
      }, 25);
    } else if (compOpen) {
      setTimeout(() => {
        drawCompCanvas();
        $("drawer-comp").scrollIntoView({ behavior: "smooth", block: "nearest" });
      }, 25);
    } else if (limOpen) {
      setTimeout(() => {
        $("drawer-limiter").scrollIntoView({ behavior: "smooth", block: "nearest" });
      }, 25);
    }
  }

  $("dock-warmth-open").addEventListener("click", (e) => {
    if (e.target.closest("#btn-warmth-quick-toggle")) return;
    toggleDrawer("warmth");
  });
  $("btn-warmth-quick-toggle").addEventListener("click", (e) => {
    e.stopPropagation();
    recordUndoPoint(state.settings.config);
    state.settings.config.warmth.enabled = !state.settings.config.warmth.enabled;
    syncWarmthControls();
    pushConfig(true);
  });
  $("dock-comp-open").addEventListener("click", (e) => {
    if (e.target.closest("#btn-comp-quick-toggle")) return;
    toggleDrawer("comp");
  });
  $("dock-lim-open").addEventListener("click", (e) => {
    if (e.target.closest("#btn-lim-quick-toggle")) return;
    toggleDrawer("limiter");
  });
  $("btn-comp-quick-toggle").addEventListener("click", (e) => {
    e.stopPropagation();
    recordUndoPoint(state.settings.config);
    state.settings.config.comp.enabled = !state.settings.config.comp.enabled;
    syncCompControls();
    pushConfig(true);
  });
  $("btn-lim-quick-toggle").addEventListener("click", (e) => {
    e.stopPropagation();
    recordUndoPoint(state.settings.config);
    state.settings.config.limiter.enabled = !state.settings.config.limiter.enabled;
    syncLimiterControls();
    pushConfig(true);
  });

  /* ---- Topbar Preset Dropdown, Quick Save, Undo & Redo ---- */
  $("sel-topbar-preset").addEventListener("change", async (e) => {
    await applyPreset(e.target.value);
  });

  $("btn-preset-save").addEventListener("click", async () => {
    if (!invoke || !state.settings) return;
    commitContinuousEditNow();
    try {
      const data = await invoke("save_active_preset");
      state.dirty = false;
      applyBootstrap(data);
      const active = state.presets.find((p) => p.id === state.settings.active_preset_id);
      showToast(t("toast_changes_saved", { name: active ? active.name : "Preset" }));
    } catch (e) {
      showToast(String(e));
    }
  });

  /* Quick Reset Preset to Default */
  $("btn-preset-reset").addEventListener("click", async () => {
    if (!invoke || !state.settings) return;
    commitContinuousEditNow();
    recordUndoPoint(state.settings.config);
    try {
      const data = await invoke("reset_active_preset");
      state.dirty = false;
      applyBootstrap(data);
      showToast(t("toast_preset_reset"));
    } catch (e) {
      showToast(String(e));
    }
  });

  /* Quick "Save New Preset" Modal */
  function openSaveAsModal() {
    if (!state.settings) return;
    const isGaming = state.settings.config.profile_mode === "gaming";
    $("modal-preset-cat").value = isGaming ? "gaming" : "music";
    $("modal-preset-name").value = "";
    $("modal-preset-game").value = "";
    $("modal-preset-procs").value = "";
    $("modal-save-preset").hidden = false;
    setTimeout(() => $("modal-preset-name").focus(), 20);
  }
  function closeSaveAsModal() {
    $("modal-save-preset").hidden = true;
  }

  $("btn-preset-save-as").addEventListener("click", openSaveAsModal);
  $("btn-modal-cancel").addEventListener("click", closeSaveAsModal);
  $("modal-save-preset").addEventListener("click", (e) => {
    if (e.target === $("modal-save-preset")) closeSaveAsModal();
  });

  async function confirmModalSaveAs() {
    if (!invoke) return;
    const name = $("modal-preset-name").value.trim();
    if (!name) return $("modal-preset-name").focus();
    const category = $("modal-preset-cat").value;
    const game = $("modal-preset-game").value.trim() || null;
    const procs = $("modal-preset-procs")
      .value.split(",")
      .map((s) => s.trim())
      .filter(Boolean);
    commitContinuousEditNow();
    try {
      const data = await invoke("save_custom_preset", {
        name,
        category,
        game,
        description: game ? `Custom preset (${game})` : "Custom GOAT Equalizer preset",
        processMatch: procs,
      });
      state.dirty = false;
      state.undoStack = [];
      state.redoStack = [];
      closeSaveAsModal();
      applyBootstrap(data);
      showToast(t("toast_preset_saved", { name }));
    } catch (e) {
      showToast(String(e));
    }
  }

  $("btn-modal-confirm").addEventListener("click", confirmModalSaveAs);
  $("modal-preset-name").addEventListener("keydown", (e) => {
    if (e.key === "Enter") confirmModalSaveAs();
    if (e.key === "Escape") closeSaveAsModal();
  });

  /* ---- Rename Preset Modal + Import/Export .txt (works on ALL presets!) ---- */
  function openRenameModal(presetId) {
    const p = state.presets.find((x) => x.id === presetId);
    if (!p) return;
    state.renameTargetId = presetId;
    $("modal-rename-input").value = p.name;
    $("modal-rename-preset").hidden = false;
    setTimeout(() => {
      $("modal-rename-input").focus();
      $("modal-rename-input").select();
    }, 20);
  }
  function closeRenameModal() {
    state.renameTargetId = null;
    $("modal-rename-preset").hidden = true;
  }
  async function confirmRenamePreset() {
    if (!invoke || !state.renameTargetId) return;
    const newName = $("modal-rename-input").value.trim();
    if (!newName) return $("modal-rename-input").focus();
    const pid = state.renameTargetId;
    try {
      const data = await invoke("rename_preset", { presetId: pid, newName });
      closeRenameModal();
      applyBootstrap(data);
      showToast(t("toast_preset_renamed", { name: newName }));
    } catch (e) {
      showToast(String(e));
    }
  }

  $("btn-rename-cancel").addEventListener("click", closeRenameModal);
  $("btn-rename-confirm").addEventListener("click", confirmRenamePreset);
  $("modal-rename-preset").addEventListener("click", (e) => {
    if (e.target === $("modal-rename-preset")) closeRenameModal();
  });
  $("modal-rename-input").addEventListener("keydown", (e) => {
    if (e.key === "Enter") confirmRenamePreset();
    if (e.key === "Escape") closeRenameModal();
  });

  function triggerImportTxt(targetPresetId) {
    state.importTargetId = targetPresetId;
    const inp = $("inp-import-txt-file");
    inp.value = "";
    inp.click();
  }

  $("inp-import-txt-file").addEventListener("change", async (e) => {
    const file = e.target.files?.[0];
    const targetId = state.importTargetId;
    state.importTargetId = null;
    if (!file || !targetId) return;

    try {
      const text = await file.text();
      if (targetId === "__new__") {
        const baseName = file.name.replace(/\.txt$/i, "").trim();
        if (!$("inp-autoeq-name").value.trim() && baseName) {
          $("inp-autoeq-name").value = baseName;
        }
        $("txt-autoeq").value = text;
        $("txt-autoeq").focus();
        return;
      }
      if (!invoke) return;
      commitContinuousEditNow();
      if (state.settings) recordUndoPoint(state.settings.config);
      const data = await invoke("import_txt_into_preset", { presetId: targetId, text });
      state.dirty = false;
      applyBootstrap(data);
      const p = state.presets.find((x) => x.id === targetId);
      showToast(t("toast_txt_imported", { name: p ? p.name : targetId }));
    } catch (err) {
      showToast(String(err));
    }
  });

  async function triggerExportTxt(presetId) {
    if (!invoke || !presetId) return;
    commitContinuousEditNow();
    try {
      const savedPath = await invoke("export_preset_txt", { presetId });
      if (savedPath) {
        const shortName = savedPath.split(/[/\\]/).pop() || savedPath;
        showToast(t("toast_txt_exported", { path: shortName }));
      }
    } catch (err) {
      showToast(String(err));
    }
  }

  $("btn-preset-rename").addEventListener("click", () => {
    if (state.settings?.active_preset_id) openRenameModal(state.settings.active_preset_id);
  });
  $("btn-preset-import-txt").addEventListener("click", () => {
    if (state.settings?.active_preset_id) triggerImportTxt(state.settings.active_preset_id);
  });
  $("btn-preset-export-txt").addEventListener("click", () => {
    if (state.settings?.active_preset_id) triggerExportTxt(state.settings.active_preset_id);
  });
  $("btn-pick-autoeq-file").addEventListener("click", () => triggerImportTxt("__new__"));

  $("btn-undo").addEventListener("click", doUndo);
  $("btn-redo").addEventListener("click", doRedo);

  window.addEventListener("keydown", (e) => {
    if (e.key === "Escape") {
      if (!$("eq-node-menu").hidden) {
        e.preventDefault();
        closeNodeContextMenu();
        return;
      }
      if (!$("modal-save-preset").hidden) {
        e.preventDefault();
        closeSaveAsModal();
        return;
      }
      if (!$("modal-rename-preset").hidden) {
        e.preventDefault();
        closeRenameModal();
        return;
      }
    }
    const tag = document.activeElement?.tagName;
    if (tag === "INPUT" || tag === "TEXTAREA") return;
    if ((e.ctrlKey || e.metaKey) && !e.altKey) {
      if (e.key.toLowerCase() === "z" && !e.shiftKey) {
        e.preventDefault();
        doUndo();
      } else if (e.key.toLowerCase() === "y" || (e.key.toLowerCase() === "z" && e.shiftKey)) {
        e.preventDefault();
        doRedo();
      } else if (e.key.toLowerCase() === "s") {
        e.preventDefault();
        $("btn-preset-save").click();
      }
    } else if ((e.key === "Delete" || e.key === "Backspace") && $("view-eq").classList.contains("active")) {
      e.preventDefault();
      deleteBand(state.selectedBand);
    }
  });

  /* ---- Pro-Q Add / Delete / Solo Band Helpers ---- */
  function addBandAt(freqHz, gainDb, forcedType = null, forcedQ = null) {
    if (!state.settings) return -1;
    const bands = state.settings.config.eq_bands;
    const slot = bands.findIndex((b) => !b.enabled);
    if (slot < 0) {
      showToast(t("toast_max_bands"));
      return -1;
    }
    recordUndoPoint(state.settings.config);
    let ftype = forcedType || "bell";
    if (!forcedType) {
      if (freqHz < 55) ftype = "low_shelf";
      else if (freqHz > 11000) ftype = "high_shelf";
      else ftype = "bell";
    }
    const q = forcedQ ?? (ftype === "bell" ? 1.5 : 0.71);
    bands[slot] = {
      enabled: true,
      filter_type: ftype,
      freq_hz: Math.max(20, Math.min(20000, Math.round(freqHz))),
      gain_db: bandHasGain(ftype) ? Math.max(-30, Math.min(30, Math.round(gainDb * 10) / 10)) : 0,
      q,
      slope_db: 12,
    };
    state.selectedBand = slot;
    syncEqControls();
    pushConfig(true);
    return slot;
  }

  function deleteBand(idx) {
    if (!state.settings) return;
    const b = state.settings.config.eq_bands[idx];
    if (!b || !b.enabled) return;
    recordUndoPoint(state.settings.config);
    b.enabled = false;
    b.gain_db = 0;
    if (state.settings.config.solo_band === idx) {
      state.settings.config.solo_band = -1;
    }
    const next = state.settings.config.eq_bands.findIndex((x) => x.enabled);
    state.selectedBand = next >= 0 ? next : 0;
    syncEqControls();
    pushConfig(true);
    showToast(t("toast_band_deleted"));
  }

  $("btn-add-band").addEventListener("click", () => {
    const slot = addBandAt(1000, 0, "bell", 1.5);
    if (slot >= 0) showToast(t("toast_band_added", { freq: "1.00 kHz" }));
  });

  $("btn-spectrum-toggle").addEventListener("click", () => {
    state.spectrumVisible = !state.spectrumVisible;
    try { localStorage.setItem("goat_spectrum_visible", state.spectrumVisible ? "1" : "0"); } catch (_) {}
    syncSpectrumToolbar();
    drawEqCanvas();
  });

  function syncSpectrumToolbar() {
    $("btn-spectrum-toggle").classList.toggle("active-toggle", state.spectrumVisible);
    $("btn-spectrum-toggle").classList.toggle("btn-ghost", !state.spectrumVisible);
    $("btn-peaks-toggle").disabled = !state.spectrumVisible;
    $("btn-freeze-toggle").disabled = !state.spectrumVisible;
    $("btn-peaks-toggle").style.opacity = state.spectrumVisible ? "1" : "0.4";
    $("btn-freeze-toggle").style.opacity = state.spectrumVisible ? "1" : "0.4";
  }

  $("btn-peaks-toggle").addEventListener("click", () => {
    state.peakFinderOn = !state.peakFinderOn;
    $("btn-peaks-toggle").classList.toggle("active-toggle", state.peakFinderOn);
    drawEqCanvas();
  });

  $("btn-freeze-toggle").addEventListener("click", () => {
    state.spectrumFrozen = !state.spectrumFrozen;
    $("btn-freeze-toggle").classList.toggle("active-toggle", state.spectrumFrozen);
    if (state.spectrumFrozen) {
      state.frozenBins = state.peakHoldBins ? [...state.peakHoldBins] : null;
      state.frozenPeaks = state.telemetry?.spectral_peaks ? [...state.telemetry.spectral_peaks] : [];
    } else {
      state.frozenBins = null;
      state.frozenPeaks = null;
    }
    drawEqCanvas();
  });

  $("sel-eq-range").addEventListener("change", (e) => {
    state.eqRangeDb = parseInt(e.target.value, 10) || 18;
    drawEqCanvas();
  });

  $("btn-band-solo").addEventListener("click", () => {
    if (!state.settings) return;
    const cur = state.settings.config.solo_band;
    state.settings.config.solo_band = cur === state.selectedBand ? -1 : state.selectedBand;
    syncEqControls();
    pushConfig(true);
  });

  $("btn-band-delete").addEventListener("click", () => deleteBand(state.selectedBand));

  $("sel-band-slope").addEventListener("change", (e) => {
    const b = state.settings.config.eq_bands[state.selectedBand];
    if (!b) return;
    recordUndoPoint(state.settings.config);
    b.slope_db = parseInt(e.target.value, 10) || 12;
    syncEqControls();
    pushConfig(true);
  });

  /* ---- Always-Visible Audio Source Selector ---- */
  $("sel-audio-source").addEventListener("change", async (e) => {
    if (!invoke) return;
    const guid = e.target.value;
    try {
      state.devices = await invoke("select_audio_device", { deviceGuid: guid });
      state.settings.selected_device_guid = guid;
      renderAudioSources();
      const dev = state.devices.find((d) => d.guid === guid);
      if (dev) showToast(t("toast_source_changed", { name: dev.name }));
    } catch (err) {
      showToast(String(err));
    }
  });

  /* ---- Mode switcher (Musica / Gaming — preserves linked Power/EQ state!) ---- */
  $("mode-music-btn").addEventListener("click", async () => {
    const fallback = state.settings?.music_fallback_preset_id || "music_warm_hifi";
    await applyPreset(fallback);
  });
  $("mode-gaming-btn").addEventListener("click", async () => {
    const fallback = state.settings?.gaming_fallback_preset_id || "gaming_r6_footsteps";
    await applyPreset(fallback);
  });

  async function applyPreset(presetId) {
    if (!invoke) return;
    commitContinuousEditNow();
    try {
      const data = await invoke("apply_preset", { presetId });
      state.undoStack = [];
      state.redoStack = [];
      state.dirty = false;
      applyBootstrap(data);
      const p = state.presets.find((x) => x.id === presetId);
      showToast(t("toast_preset_applied", { name: p ? p.name : presetId }));
    } catch (e) {
      showToast(String(e));
    }
  }

  /* ---- Header Chips & Power ON/OFF ---- */
  $("chip-eq").addEventListener("click", () => {
    recordUndoPoint(state.settings.config);
    state.settings.config.eq_enabled = !state.settings.config.eq_enabled;
    pushConfig(true);
  });
  $("chip-warmth").addEventListener("click", () => {
    switchView("eq");
    toggleDrawer("warmth");
  });
  $("chip-comp").addEventListener("click", () => {
    switchView("eq");
    toggleDrawer("comp");
  });
  $("chip-limiter").addEventListener("click", () => {
    switchView("eq");
    toggleDrawer("limiter");
  });
  $("btn-power").addEventListener("click", () => {
    state.settings.config.bypass = !state.settings.config.bypass;
    if (state.settings.config.bypass) {
      state.settings.config.solo_band = -1;
      syncEqControls();
    }
    pushConfig(true);
  });

  /* ---- Preamp & EQ Band Controls ---- */
  $("rng-preamp").addEventListener("input", (e) => {
    beginContinuousEdit();
    const v = parseFloat(e.target.value);
    state.settings.config.preamp_db = v;
    $("lbl-preamp").textContent = `${v >= 0 ? "+" : ""}${v.toFixed(1)} dB`;
    pushConfig(false);
  });

  $("btn-auto-preamp").addEventListener("click", () => {
    recordUndoPoint(state.settings.config);
    const peak = state.eqCurve.reduce((m, pt) => Math.max(m, pt[1]), 0);
    const rec = Math.max(-18, Math.min(0, -Math.round(peak * 10) / 10));
    state.settings.config.preamp_db = rec;
    $("rng-preamp").value = rec;
    $("lbl-preamp").textContent = `${rec >= 0 ? "+" : ""}${rec.toFixed(1)} dB`;
    pushConfig(true);
    showToast(t("toast_auto_preamp", { val: rec.toFixed(1) }));
  });

  $("btn-eq-flat").addEventListener("click", () => {
    recordUndoPoint(state.settings.config);
    state.settings.config.preamp_db = 0;
    state.settings.config.eq_bands.forEach((b) => { b.gain_db = 0; });
    syncEqControls();
    pushConfig(true);
    showToast(t("toast_eq_flat"));
  });

  $("btn-band-toggle").addEventListener("click", () => {
    const b = state.settings.config.eq_bands[state.selectedBand];
    if (!b) return;
    recordUndoPoint(state.settings.config);
    b.enabled = !b.enabled;
    syncEqControls();
    pushConfig(true);
  });

  $("sel-band-type").addEventListener("change", (e) => {
    const b = state.settings.config.eq_bands[state.selectedBand];
    if (!b) return;
    recordUndoPoint(state.settings.config);
    b.filter_type = e.target.value;
    syncEqControls();
    pushConfig(true);
  });

  $("rng-band-freq").addEventListener("input", (e) => {
    const b = state.settings.config.eq_bands[state.selectedBand];
    if (!b) return;
    beginContinuousEdit();
    b.freq_hz = normToFreq(parseFloat(e.target.value) / 1000);
    $("lbl-band-freq").textContent = formatFreq(b.freq_hz);
    renderBandPills();
    pushConfig(false);
  });

  $("rng-band-gain").addEventListener("input", (e) => {
    const b = state.settings.config.eq_bands[state.selectedBand];
    if (!b) return;
    beginContinuousEdit();
    b.gain_db = parseFloat(e.target.value);
    $("lbl-band-gain").textContent = `${b.gain_db >= 0 ? "+" : ""}${b.gain_db.toFixed(1)} dB`;
    pushConfig(false);
  });

  $("rng-band-q").addEventListener("input", (e) => {
    const b = state.settings.config.eq_bands[state.selectedBand];
    if (!b) return;
    beginContinuousEdit();
    b.q = parseFloat(e.target.value);
    $("lbl-band-q").textContent = b.q.toFixed(2);
    pushConfig(false);
  });

  /* ---- Neural Warmth (C11 Micro-GRU) Controls ---- */
  $("btn-warmth-enable").addEventListener("click", () => {
    recordUndoPoint(state.settings.config);
    state.settings.config.warmth.enabled = !state.settings.config.warmth.enabled;
    syncWarmthControls();
    pushConfig(true);
  });
  ["btn-warmth-triode", "btn-warmth-tape", "btn-warmth-console"].forEach((id) => {
    $(id).addEventListener("click", () => {
      recordUndoPoint(state.settings.config);
      state.settings.config.warmth.model = $(id).dataset.wmodel;
      syncWarmthControls();
      pushConfig(true);
    });
  });
  $("rng-warmth-drive").addEventListener("input", (e) => {
    beginContinuousEdit();
    state.settings.config.warmth.drive = parseFloat(e.target.value) / 100;
    syncWarmthControls();
    pushConfig(false);
  });
  $("rng-warmth-mix").addEventListener("input", (e) => {
    beginContinuousEdit();
    state.settings.config.warmth.mix = parseFloat(e.target.value) / 100;
    syncWarmthControls();
    pushConfig(false);
  });

  /* ---- AI Audio Assistant (Zero-Latency Out-of-Band Neural Scene + Auto-EQ) ---- */
  const SCENE_ICONS = {
    listening: "🎧",
    electronic: "⚡",
    vocal: "🎙️",
    rock: "🎸",
    acoustic: "🎻",
    cinema: "🎬",
    gaming_fps: "🎮",
  };

  function syncAiAssistUI() {
    $("btn-ai-assist").classList.toggle("active-ai", state.aiEnabled);
    $("ai-assist-bar").hidden = !state.aiEnabled;
    $("btn-ai-autoscene").textContent = state.aiAutoScene
      ? t("btn_ai_autoscene_on")
      : t("btn_ai_autoscene");
    $("btn-ai-autoscene").classList.toggle("active-toggle", state.aiAutoScene);

    if (!state.aiEnabled) return;
    const snap = state.aiSnapshot;
    const sceneKey = snap?.scene || "listening";
    const icon = SCENE_ICONS[sceneKey] || "✨";
    const sceneLbl = t(`ai_scene_${sceneKey}`);
    const pct = snap?.ready ? ` · ${Math.round((snap.confidence || 0) * 100)}%` : "";
    $("ai-scene-pill").textContent = `${icon} ${sceneLbl}${pct}`;

    if (!snap || !snap.ready) {
      $("ai-insight-text").textContent = t("ai_insight_listening");
      $("btn-ai-apply").disabled = true;
    } else {
      const code = snap.insight_code || "ai_insight_balanced";
      const freqStr = snap.resonance_hz ? formatFreq(snap.resonance_hz) : "";
      $("ai-insight-text").textContent = t(code, { freq: freqStr });
      $("btn-ai-apply").disabled = !snap.suggested_bands || snap.suggested_bands.length === 0;
    }
  }

  async function toggleAiAssist(wantEnabled, wantAutoScene = null) {
    if (!invoke) return;
    try {
      const snap = await invoke("set_ai_assist", {
        enabled: wantEnabled,
        autoScene: wantAutoScene,
      });
      const wasEnabled = state.aiEnabled;
      state.aiEnabled = wantEnabled;
      if (wantAutoScene !== null) state.aiAutoScene = wantAutoScene;
      state.aiSnapshot = wantEnabled ? snap : null;
      syncAiAssistUI();
      drawEqCanvas();
      if (wasEnabled && !wantEnabled) {
        showToast(t("toast_ai_off_kept"));
      }
    } catch (e) {
      showToast(String(e));
    }
  }

  $("btn-ai-assist").addEventListener("click", () => toggleAiAssist(!state.aiEnabled));
  $("btn-ai-off").addEventListener("click", () => toggleAiAssist(false));
  $("btn-ai-autoscene").addEventListener("click", () =>
    toggleAiAssist(true, !state.aiAutoScene)
  );
  $("btn-ai-apply").addEventListener("click", async () => {
    if (!invoke || !state.settings) return;
    commitContinuousEditNow();
    recordUndoPoint(state.settings.config);
    try {
      const data = await invoke("apply_ai_eq");
      state.dirty = true;
      applyBootstrap(data);
      updateHistoryButtons();
      showToast(t("toast_ai_applied"));
    } catch (e) {
      showToast(String(e));
    }
  });

  async function pollAiAssist() {
    if (!invoke || !state.aiEnabled || document.hidden || state.aiInFlight) return;
    state.aiInFlight = true;
    try {
      state.aiSnapshot = await invoke("poll_ai_assist");
      syncAiAssistUI();
      if ($("view-eq").classList.contains("active")) {
        drawEqCanvas();
      }
    } catch (_) {
      // Ignore transient AI poll error
    } finally {
      state.aiInFlight = false;
    }
  }

  /* ---- Compressor Controls ---- */
  $("btn-comp-enable").addEventListener("click", () => {
    recordUndoPoint(state.settings.config);
    state.settings.config.comp.enabled = !state.settings.config.comp.enabled;
    syncCompControls();
    pushConfig(true);
  });

  const bindCompRange = (id, key, fmt, scale = 1) => {
    $(id).addEventListener("input", (e) => {
      beginContinuousEdit();
      const val = parseFloat(e.target.value) / scale;
      state.settings.config.comp[key] = val;
      fmt(val);
      syncCompControls();
      pushConfig(false);
    });
  };
  bindCompRange("rng-comp-thresh", "threshold_db", (v) => ($("lbl-comp-thresh").textContent = `${v.toFixed(1)} dB`));
  bindCompRange("rng-comp-ratio", "ratio", (v) => ($("lbl-comp-ratio").textContent = `${v.toFixed(1)} : 1`));
  bindCompRange("rng-comp-knee", "knee_db", (v) => ($("lbl-comp-knee").textContent = `${v.toFixed(1)} dB`));
  bindCompRange("rng-comp-attack", "attack_ms", (v) => ($("lbl-comp-attack").textContent = `${v.toFixed(1)} ms`));
  bindCompRange("rng-comp-release", "release_ms", (v) => ($("lbl-comp-release").textContent = `${Math.round(v)} ms`));
  bindCompRange("rng-comp-makeup", "makeup_db", (v) => ($("lbl-comp-makeup").textContent = `${v >= 0 ? "+" : ""}${v.toFixed(1)} dB`));
  bindCompRange("rng-comp-schpf", "sidechain_hpf_hz", (v) => ($("lbl-comp-schpf").textContent = v < 15 ? t("off_fullband") : `${Math.round(v)} Hz`));
  bindCompRange("rng-comp-mix", "mix", (v) => ($("lbl-comp-mix").textContent = `${Math.round(v * 100)}%`), 100);

  $("chk-comp-automakeup").addEventListener("change", (e) => {
    state.settings.config.comp.auto_makeup = e.target.checked;
    pushConfig(true);
  });

  /* ---- Limiter Controls ---- */
  $("btn-lim-enable").addEventListener("click", () => {
    recordUndoPoint(state.settings.config);
    state.settings.config.limiter.enabled = !state.settings.config.limiter.enabled;
    syncLimiterControls();
    pushConfig(true);
  });
  ["btn-lim-zero", "btn-lim-lookahead"].forEach((id) => {
    $(id).addEventListener("click", () => {
      recordUndoPoint(state.settings.config);
      state.settings.config.limiter.mode = $(id).dataset.lmode;
      syncLimiterControls();
      pushConfig(true);
    });
  });
  $("rng-lim-ceiling").addEventListener("input", (e) => {
    beginContinuousEdit();
    const v = parseFloat(e.target.value);
    state.settings.config.limiter.ceiling_db = v;
    syncLimiterControls();
    pushConfig(false);
  });
  $("rng-lim-release").addEventListener("input", (e) => {
    beginContinuousEdit();
    const v = parseFloat(e.target.value);
    state.settings.config.limiter.release_ms = v;
    syncLimiterControls();
    pushConfig(false);
  });
  $("rng-lim-lookahead").addEventListener("input", (e) => {
    beginContinuousEdit();
    const v = parseFloat(e.target.value);
    state.settings.config.limiter.lookahead_ms = v;
    syncLimiterControls();
    pushConfig(false);
  });

  /* ---- Preset Saving & AutoEQ Import ---- */
  $("btn-save-preset").addEventListener("click", async () => {
    const name = $("inp-preset-name").value.trim();
    if (!name) return showToast("Enter a preset name");
    const category = $("sel-preset-cat").value;
    const game = $("inp-preset-game").value.trim() || null;
    const procs = $("inp-preset-procs")
      .value.split(",")
      .map((s) => s.trim())
      .filter(Boolean);
    try {
      const data = await invoke("save_custom_preset", {
        name,
        category,
        game,
        description: game ? `Custom preset (${game})` : "Custom GOAT Equalizer preset",
        processMatch: procs,
      });
      $("inp-preset-name").value = "";
      $("inp-preset-game").value = "";
      $("inp-preset-procs").value = "";
      state.dirty = false;
      state.undoStack = [];
      state.redoStack = [];
      applyBootstrap(data);
      showToast(t("toast_preset_saved", { name }));
    } catch (e) {
      showToast(String(e));
    }
  });

  $("btn-import-autoeq").addEventListener("click", async () => {
    const name = $("inp-autoeq-name").value.trim() || "Imported EQ";
    const category = $("sel-autoeq-cat").value || "music";
    const text = $("txt-autoeq").value.trim();
    if (!text) return;
    try {
      const data = await invoke("import_autoeq", { name, text, category });
      state.dirty = false;
      state.undoStack = [];
      state.redoStack = [];
      applyBootstrap(data);
      $("inp-autoeq-name").value = "";
      $("txt-autoeq").value = "";
      showToast(t("toast_autoeq_ok", { name }));
    } catch (e) {
      showToast(String(e));
    }
  });

  /* ---- Preferences, Language, Autostart, Tray & Updates ---- */
  document.querySelectorAll(".theme-chip").forEach((btn) => {
    btn.addEventListener("click", async () => {
      const theme = btn.dataset.theme;
      document.documentElement.dataset.theme = theme;
      document.querySelectorAll(".theme-chip").forEach((b) => b.classList.toggle("active", b === btn));
      state.settings.theme = theme;
      await savePreferences();
      drawEqCanvas();
      drawCompCanvas();
    });
  });

  $("sel-language").addEventListener("change", async (e) => {
    state.settings.language = e.target.value;
    await savePreferences();
  });

  $("chk-tray-close").addEventListener("change", async (e) => {
    state.settings.minimize_to_tray = e.target.checked;
    await savePreferences();
  });

  $("chk-auto-switch").addEventListener("change", async (e) => {
    state.settings.auto_switch_games = e.target.checked;
    await savePreferences();
  });

  $("chk-auto-updates").addEventListener("change", async (e) => {
    state.settings.auto_check_updates = e.target.checked;
    await savePreferences();
  });

  $("chk-autostart").addEventListener("change", async (e) => {
    if (!invoke) return;
    const want = e.target.checked;
    try {
      const actual = await invoke("set_autostart", { enabled: want });
      state.settings.autostart = actual;
      $("chk-autostart").checked = actual;
      showToast(actual ? t("toast_autostart_on") : t("toast_autostart_off"));
    } catch (err) {
      $("chk-autostart").checked = !want;
      showToast(String(err));
    }
  });

  /* ---- Auto-Updater UI ---- */
  function renderUpdateState(info) {
    state.latestUpdate = info;
    if (!info) return;
    const statusEl = $("lbl-update-status");
    const settingsInstall = $("btn-settings-install");
    const banner = $("update-banner");

    if (info.update_available) {
      const msg = t("upd_available", { ver: info.latest_version });
      statusEl.textContent = msg;
      statusEl.style.color = "var(--emerald)";
      settingsInstall.hidden = !info.download_url;
      $("update-banner-title").textContent = msg;
      $("btn-banner-install").hidden = !info.download_url;
      banner.hidden = false;
    } else if (info.status_message === "no_release_or_private") {
      statusEl.textContent = t("upd_no_release");
      statusEl.style.color = "var(--ink-muted)";
      settingsInstall.hidden = true;
    } else {
      statusEl.textContent = t("upd_up_to_date", { ver: info.current_version });
      statusEl.style.color = "var(--emerald)";
      settingsInstall.hidden = true;
    }
  }

  $("btn-check-updates").addEventListener("click", async () => {
    if (!invoke) return;
    $("lbl-update-status").textContent = "...";
    try {
      const info = await invoke("check_updates");
      renderUpdateState(info);
    } catch (e) {
      $("lbl-update-status").textContent = String(e);
      $("lbl-update-status").style.color = "var(--rose)";
    }
  });

  async function triggerInstallUpdate() {
    if (!invoke) return;
    $("update-banner").hidden = false;
    $("update-progress-track").hidden = false;
    $("btn-banner-install").disabled = true;
    $("btn-settings-install").disabled = true;
    $("update-banner-progress").textContent = t("upd_downloading", { pct: 0 });
    try {
      await invoke("install_update");
    } catch (e) {
      showToast(String(e));
      $("btn-banner-install").disabled = false;
      $("btn-settings-install").disabled = false;
    }
  }

  $("btn-banner-install").addEventListener("click", triggerInstallUpdate);
  $("btn-settings-install").addEventListener("click", triggerInstallUpdate);
  $("btn-banner-dismiss").addEventListener("click", () => {
    $("update-banner").hidden = true;
  });

  /* ---- Preview Simulator ---- */
  async function setSimulator(enabled, mode) {
    if (!invoke) return;
    state.previewRunning = await invoke("set_preview_simulator", { enabled, mode });
    $("btn-sim-toggle").textContent = state.previewRunning ? t("sim_on") : t("sim_off");
    $("btn-sim-toggle").classList.toggle("btn-primary", state.previewRunning);
  }
  $("btn-sim-toggle").addEventListener("click", () => {
    const mode = state.settings?.config.profile_mode === "gaming" ? 1 : 0;
    setSimulator(!state.previewRunning, mode);
  });
  $("btn-sim-r6").addEventListener("click", () => setSimulator(true, 1));
  $("btn-sim-music").addEventListener("click", () => setSimulator(true, 0));
  $("btn-sim-stop").addEventListener("click", () => setSimulator(false, 0));

  /* ---- Devices (Always-Visible Audio Source + Automatic APO Provisioning) ---- */
  function renderAudioSources() {
    const sel = $("sel-audio-source");
    const listEl = $("devices-list");
    const devices = state.devices || [];

    sel.innerHTML = "";
    if (!devices.length) {
      const opt = document.createElement("option");
      opt.value = "";
      opt.textContent = "—";
      sel.appendChild(opt);
      $("source-status-led").classList.remove("ready");
      $("source-status-text").textContent = "";
      if (listEl) listEl.innerHTML = `<div class="muted">No devices found.</div>`;
      return;
    }

    const selectedGuid = state.settings?.selected_device_guid || "";
    const activeDev =
      devices.find((d) => d.is_active) ||
      devices.find((d) => d.guid.toLowerCase() === selectedGuid.toLowerCase()) ||
      devices.find((d) => d.is_default) ||
      devices[0];

    for (const dev of devices) {
      const opt = document.createElement("option");
      opt.value = dev.guid;
      opt.textContent = dev.is_default ? `${dev.name} ★` : dev.name;
      if (activeDev && dev.guid === activeDev.guid) opt.selected = true;
      sel.appendChild(opt);
    }

    if (activeDev) {
      const ready = Boolean(activeDev.apo_installed);
      $("source-status-led").classList.toggle("ready", ready);
      $("source-status-text").textContent = ready
        ? t("audio_source_active")
        : t("audio_source_configuring");
    }

    if (listEl) {
      listEl.innerHTML = "";
      for (const dev of devices) {
        const isSelected = activeDev && dev.guid === activeDev.guid;
        const row = document.createElement("div");
        row.className = "device-row";
        row.innerHTML = `
          <div>
            <div class="device-name">${dev.is_default ? '<span class="tag-accent">DEFAULT</span>' : ""}</div>
            <div class="device-sub">${dev.apo_installed ? t("audio_source_active") : t("audio_source_configuring")}</div>
          </div>
          <div>
            ${isSelected ? `<span class="tag-emerald">${t("audio_source_active")}</span>` : `<button class="btn btn-sm btn-ghost">${t("audio_source")}</button>`}
          </div>
        `;
        row.querySelector(".device-name").prepend(document.createTextNode(dev.name + " "));
        const btn = row.querySelector("button");
        if (btn) {
          btn.addEventListener("click", async () => {
            sel.value = dev.guid;
            sel.dispatchEvent(new Event("change"));
          });
        }
        listEl.appendChild(row);
      }
    }
  }

  async function refreshDevices(force = false) {
    if (!invoke) return;
    try {
      state.devices = await invoke("list_audio_devices", { force });
      renderAudioSources();
    } catch (e) {
      const listEl = $("devices-list");
      if (listEl) listEl.innerHTML = `<div class="muted">${e}</div>`;
    }
  }
  $("btn-refresh-devices").addEventListener("click", () => refreshDevices(true));

  /* ---- FabFilter Pro-Q 3/4 Interactive EQ + Live FFT + Peak Finder Canvas ---- */
  const eqCanvas = $("eq-canvas");
  const eqCtx = eqCanvas.getContext("2d");

  function eqPlotRect(w, h) {
    return { x: 46, y: 18, w: w - 64, h: h - 42 };
  }
  function gainToY(g, rect) {
    const rng = state.eqRangeDb || 18;
    const clamped = Math.max(-rng, Math.min(rng, g));
    return rect.y + (1 - (clamped + rng) / (rng * 2)) * rect.h;
  }
  function yToGain(y, rect) {
    const rng = state.eqRangeDb || 18;
    const n = 1 - (y - rect.y) / rect.h;
    return Math.max(-rng, Math.min(rng, n * (rng * 2) - rng));
  }

  function showCursorHud(px, py, text) {
    const hud = $("eq-cursor-hud");
    if (!text) {
      hud.hidden = true;
      return;
    }
    hud.textContent = text;
    hud.hidden = false;
    const maxX = eqCanvas.clientWidth - hud.offsetWidth - 10;
    const x = Math.max(8, Math.min(maxX, px + 14));
    const y = Math.max(8, py - 28);
    hud.style.left = `${x}px`;
    hud.style.top = `${y}px`;
  }

  function drawEqCanvas() {
    if (!eqCanvas || !state.settings) return;
    const dpr = window.devicePixelRatio || 1;
    const cw = eqCanvas.clientWidth;
    const ch = eqCanvas.clientHeight;
    if (cw === 0 || ch === 0) return;
    if (eqCanvas.width !== Math.round(cw * dpr) || eqCanvas.height !== Math.round(ch * dpr)) {
      eqCanvas.width = Math.round(cw * dpr);
      eqCanvas.height = Math.round(ch * dpr);
    }

    const ctx = eqCtx;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cw, ch);

    const rect = eqPlotRect(cw, ch);
    const rng = state.eqRangeDb || 18;
    const isGaming = state.settings.config.profile_mode === "gaming";
    const soloIdx = state.settings.config.solo_band;

    // Vertical log frequency grid
    const freqs = [20, 30, 50, 100, 200, 300, 500, 1000, 2000, 4000, 8000, 16000, 20000];
    ctx.lineWidth = 1;
    ctx.font = "10.5px Inter, sans-serif";
    ctx.textAlign = "center";

    for (const f of freqs) {
      const x = rect.x + freqToNorm(f) * rect.w;
      ctx.strokeStyle = f === 100 || f === 1000 || f === 10000
        ? "rgba(148, 163, 184, 0.22)"
        : "rgba(148, 163, 184, 0.10)";
      ctx.beginPath();
      ctx.moveTo(x, rect.y);
      ctx.lineTo(x, rect.y + rect.h);
      ctx.stroke();
      ctx.fillStyle = "rgba(148, 163, 184, 0.72)";
      ctx.fillText(f >= 1000 ? `${f / 1000}k` : `${f}`, x, rect.y + rect.h + 15);
    }

    // Gaming Footsteps Reference Band
    if (isGaming) {
      const fx1 = rect.x + freqToNorm(1500) * rect.w;
      const fx2 = rect.x + freqToNorm(4500) * rect.w;
      ctx.fillStyle = "rgba(245, 158, 11, 0.06)";
      ctx.fillRect(fx1, rect.y, fx2 - fx1, rect.h);
      ctx.fillStyle = "rgba(251, 191, 36, 0.58)";
      ctx.fillText(t("footstep_zone"), (fx1 + fx2) / 2, rect.y + 12);
    }

    // Horizontal dB grid scaled to ±12 / ±18 / ±30
    const step = rng === 12 ? 3 : rng === 18 ? 6 : 10;
    ctx.textAlign = "right";
    for (let db = -rng; db <= rng; db += step) {
      const y = gainToY(db, rect);
      ctx.strokeStyle = db === 0 ? "rgba(148, 163, 184, 0.42)" : "rgba(148, 163, 184, 0.11)";
      ctx.beginPath();
      ctx.moveTo(rect.x, y);
      ctx.lineTo(rect.x + rect.w, y);
      ctx.stroke();
      ctx.fillStyle = "rgba(148, 163, 184, 0.72)";
      ctx.fillText(`${db > 0 ? "+" : ""}${db}`, rect.x - 8, y + 3.5);
    }

    // Clip curves to plot area
    ctx.save();
    ctx.beginPath();
    ctx.rect(rect.x, rect.y, rect.w, rect.h);
    ctx.clip();

    // 1. Live FFT Spectrum (smooth quadratic Pro-Q spline) + Peak Hold Envelope
    if (state.spectrumVisible) {
      const liveBins = state.spectrumFrozen ? state.frozenBins : state.smoothBins;
      const holdBins = state.spectrumFrozen ? state.frozenBins : state.peakHoldBins;

      if (liveBins && liveBins.length > 2) {
        const pts = liveBins.map((db, i) => ({
          x: rect.x + (i / (liveBins.length - 1)) * rect.w,
          y: rect.y + rect.h - Math.max(0, Math.min(1, (db + 90) / 90)) * rect.h,
        }));

        ctx.beginPath();
        ctx.moveTo(pts[0].x, pts[0].y);
        for (let i = 1; i < pts.length - 1; i++) {
          const xc = (pts[i].x + pts[i + 1].x) * 0.5;
          const yc = (pts[i].y + pts[i + 1].y) * 0.5;
          ctx.quadraticCurveTo(pts[i].x, pts[i].y, xc, yc);
        }
        ctx.lineTo(pts[pts.length - 1].x, pts[pts.length - 1].y);

        // Crisp glowing spectrum outline
        ctx.strokeStyle = isGaming ? "rgba(251, 191, 36, 0.45)" : "rgba(56, 189, 248, 0.48)";
        ctx.lineWidth = 1.5;
        ctx.stroke();

        // Smooth shaded fill under live spectrum
        ctx.lineTo(rect.x + rect.w, rect.y + rect.h);
        ctx.lineTo(rect.x, rect.y + rect.h);
        ctx.closePath();
        const grad = ctx.createLinearGradient(0, rect.y, 0, rect.y + rect.h);
        grad.addColorStop(0, isGaming ? "rgba(245, 158, 11, 0.28)" : "rgba(56, 189, 248, 0.28)");
        grad.addColorStop(1, "rgba(14, 165, 233, 0.02)");
        ctx.fillStyle = grad;
        ctx.fill();
      }

      if (holdBins && holdBins.length > 2) {
        ctx.beginPath();
        for (let i = 0; i < holdBins.length; i++) {
          const x = rect.x + (i / (holdBins.length - 1)) * rect.w;
          const norm = Math.max(0, Math.min(1, (holdBins[i] + 90) / 90));
          const y = rect.y + rect.h - norm * rect.h;
          if (i === 0) ctx.moveTo(x, y);
          else ctx.lineTo(x, y);
        }
        ctx.strokeStyle = state.spectrumFrozen
          ? "rgba(56, 189, 248, 0.78)"
          : "rgba(226, 232, 240, 0.34)";
        ctx.lineWidth = 1.25;
        ctx.stroke();
      }
    }

    // 2. Pro-Q Signature Per-Band Shaded Individual Curves
    const zeroY = gainToY(0, rect);
    const eqActive = state.settings.config.eq_enabled && !state.settings.config.bypass;
    if (eqActive && state.eqBandCurves.length > 0) {
      for (const bc of state.eqBandCurves) {
        const idx = bc.band_index;
        const pts = bc.points;
        if (!pts || pts.length < 2) continue;
        const col = bandColor(idx);
        const isFocus = idx === state.selectedBand || idx === state.hoveredBand;

        ctx.beginPath();
        for (let i = 0; i < pts.length; i++) {
          const x = rect.x + freqToNorm(pts[i][0]) * rect.w;
          const y = gainToY(pts[i][1], rect);
          if (i === 0) ctx.moveTo(x, y);
          else ctx.lineTo(x, y);
        }
        ctx.strokeStyle = col;
        ctx.globalAlpha = isFocus ? 0.92 : 0.35;
        ctx.lineWidth = isFocus ? 1.8 : 1.1;
        ctx.stroke();

        ctx.lineTo(rect.x + rect.w, zeroY);
        ctx.lineTo(rect.x, zeroY);
        ctx.closePath();
        ctx.fillStyle = col;
        ctx.globalAlpha = isFocus ? 0.22 : 0.07;
        ctx.fill();
        ctx.globalAlpha = 1.0;
      }
    }

    // 3. Pro-Q Real-Time Solo Audition Spotlight Overlay (when Soloing a band!)
    if (soloIdx >= 0 && state.settings.config.eq_bands[soloIdx]) {
      const sb = state.settings.config.eq_bands[soloIdx];
      const cx = rect.x + freqToNorm(sb.freq_hz) * rect.w;
      const bwOct = Math.max(0.18, 1.4 / Math.max(0.5, sb.q));
      const xL = rect.x + freqToNorm(sb.freq_hz / Math.pow(2, bwOct * 0.5)) * rect.w;
      const xR = rect.x + freqToNorm(sb.freq_hz * Math.pow(2, bwOct * 0.5)) * rect.w;

      ctx.fillStyle = "rgba(2, 6, 23, 0.45)";
      ctx.fillRect(rect.x, rect.y, Math.max(0, xL - rect.x), rect.h);
      ctx.fillRect(xR, rect.y, Math.max(0, rect.x + rect.w - xR), rect.h);

      const spotGrad = ctx.createLinearGradient(xL, 0, xR, 0);
      spotGrad.addColorStop(0, "rgba(56, 189, 248, 0.04)");
      spotGrad.addColorStop(0.5, "rgba(56, 189, 248, 0.28)");
      spotGrad.addColorStop(1, "rgba(56, 189, 248, 0.04)");
      ctx.fillStyle = spotGrad;
      ctx.fillRect(xL, rect.y, Math.max(4, xR - xL), rect.h);

      ctx.strokeStyle = "#38bdf8";
      ctx.lineWidth = 1.5;
      ctx.setLineDash([4, 3]);
      ctx.beginPath();
      ctx.moveTo(cx, rect.y);
      ctx.lineTo(cx, rect.y + rect.h);
      ctx.stroke();
      ctx.setLineDash([]);
    }

    // 3b. AI Audio Assistant Suggested Ghost Curve (violet dashed overlay, non-destructive!)
    if (
      state.aiEnabled &&
      state.aiSnapshot?.ready &&
      state.aiSnapshot.suggested_curve &&
      state.aiSnapshot.suggested_curve.length > 1
    ) {
      const aiPts = state.aiSnapshot.suggested_curve;
      ctx.beginPath();
      for (let i = 0; i < aiPts.length; i++) {
        const x = rect.x + freqToNorm(aiPts[i][0]) * rect.w;
        const y = gainToY(aiPts[i][1], rect);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.strokeStyle = "rgba(192, 132, 252, 0.85)";
      ctx.lineWidth = 2.0;
      ctx.setLineDash([6, 4]);
      ctx.stroke();
      ctx.setLineDash([]);
    }

    // 4. Master Total EQ Curve (signature Pro-Q bright gold line!)
    if (state.eqCurve.length > 1) {
      ctx.beginPath();
      for (let i = 0; i < state.eqCurve.length; i++) {
        const [f, db] = state.eqCurve[i];
        const x = rect.x + freqToNorm(f) * rect.w;
        const y = gainToY(db, rect);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.strokeStyle = eqActive ? "#fbbf24" : "rgba(148, 163, 184, 0.45)";
      ctx.lineWidth = 2.8;
      ctx.shadowColor = eqActive ? "rgba(251, 191, 36, 0.5)" : "transparent";
      ctx.shadowBlur = eqActive ? 8 : 0;
      ctx.stroke();
      ctx.shadowBlur = 0;
    }

    ctx.restore();

    // 5. Pro-Q Clickable Peak Finder / Spectrum Grab Tags
    state.peakHitBoxes = [];
    const peaks = state.spectrumFrozen ? state.frozenPeaks : state.telemetry?.spectral_peaks;
    if (state.spectrumVisible && state.peakFinderOn && peaks && peaks.length > 0) {
      ctx.font = "bold 10px Inter, sans-serif";
      ctx.textAlign = "center";
      for (const pk of peaks) {
        const px = rect.x + freqToNorm(pk.freq_hz) * rect.w;
        const norm = Math.max(0, Math.min(1, (pk.db + 90) / 90));
        const py = Math.max(rect.y + 18, rect.y + rect.h - norm * rect.h);

        // Glowing peak dot
        ctx.beginPath();
        ctx.arc(px, py, 3.8, 0, Math.PI * 2);
        ctx.fillStyle = "#38bdf8";
        ctx.fill();

        // Clickable tag pill above peak
        const txt = formatFreq(pk.freq_hz);
        const tw = ctx.measureText(txt).width + 12;
        const th = 16;
        const bx = Math.max(rect.x + 2, Math.min(rect.x + rect.w - tw - 2, px - tw / 2));
        const by = Math.max(rect.y + 2, py - th - 6);

        ctx.fillStyle = "rgba(14, 165, 233, 0.22)";
        ctx.strokeStyle = "rgba(56, 189, 248, 0.72)";
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.roundRect(bx, by, tw, th, 5);
        ctx.fill();
        ctx.stroke();

        ctx.fillStyle = "#e0f2fe";
        ctx.fillText(txt, bx + tw / 2, by + 11.5);

        state.peakHitBoxes.push({ x: bx, y: by, w: tw, h: th, peak: pk });
      }
    }

    // 6. Draggable Band Nodes (color-coded Pro-Q dots)
    state.settings.config.eq_bands.forEach((b, idx) => {
      if (!b.enabled) return;
      const x = rect.x + freqToNorm(b.freq_hz) * rect.w;
      const y = gainToY(bandHasGain(b.filter_type) ? b.gain_db : 0, rect);
      const selected = idx === state.selectedBand;
      const hovered = idx === state.hoveredBand;
      const isSolo = idx === soloIdx;
      const col = bandColor(idx);

      if (selected || isSolo) {
        ctx.beginPath();
        ctx.arc(x, y, 13, 0, Math.PI * 2);
        ctx.strokeStyle = isSolo ? "#38bdf8" : col;
        ctx.globalAlpha = 0.45;
        ctx.lineWidth = 2;
        ctx.stroke();
        ctx.globalAlpha = 1;
      }

      ctx.beginPath();
      ctx.arc(x, y, selected || hovered ? 9 : 7, 0, Math.PI * 2);
      ctx.fillStyle = selected ? col : "#0f172a";
      ctx.fill();
      ctx.lineWidth = 2.2;
      ctx.strokeStyle = isSolo ? "#38bdf8" : selected ? "#ffffff" : col;
      ctx.stroke();

      ctx.fillStyle = selected ? "#0f172a" : "#f8fafc";
      ctx.font = "bold 9.5px Inter, sans-serif";
      ctx.textAlign = "center";
      ctx.fillText(`${idx + 1}`, x, y + 3.3);
    });
  }

  function hitTestBand(mx, my, plot) {
    let best = -1;
    let bestDist = 18;
    state.settings.config.eq_bands.forEach((b, idx) => {
      if (!b.enabled) return;
      const bx = plot.x + freqToNorm(b.freq_hz) * plot.w;
      const by = gainToY(bandHasGain(b.filter_type) ? b.gain_db : 0, plot);
      const d = Math.hypot(mx - bx, my - by);
      if (d < bestDist) {
        bestDist = d;
        best = idx;
      }
    });
    return best;
  }

  eqCanvas.addEventListener("mousedown", (e) => {
    if (!state.settings || e.button !== 0) return;
    const r = eqCanvas.getBoundingClientRect();
    const mx = e.clientX - r.left;
    const my = e.clientY - r.top;
    const plot = eqPlotRect(r.width, r.height);

    // 1. Check if clicking a Peak Finder / Spectrum Grab pill!
    for (const box of state.peakHitBoxes) {
      if (mx >= box.x && mx <= box.x + box.w && my >= box.y && my <= box.y + box.h) {
        const slot = addBandAt(box.peak.freq_hz, -3.0, "bell", 4.5);
        if (slot >= 0) {
          showToast(t("toast_peak_grabbed", {
            freq: formatFreq(box.peak.freq_hz),
            db: box.peak.db.toFixed(1),
          }));
        }
        return;
      }
    }

    // 2. Check if grabbing an existing EQ band node
    const best = hitTestBand(mx, my, plot);
    if (best >= 0) {
      state.selectedBand = best;
      state.draggingBand = best;
      state.pendingSnapshot = cloneConfig(state.settings.config);
      if (e.altKey) {
        state.altSoloActive = true;
        state.settings.config.solo_band = best;
        pushConfig(true);
      }
      syncEqControls();
      drawEqCanvas();
    }
  });

  /* ---- Pro-Q Right-Click EQ Node Context Menu ---- */
  const Q_LOG_MIN = Math.log(0.1);
  const Q_LOG_MAX = Math.log(24.0);
  function qToNormSlider(q) {
    const c = Math.max(0.1, Math.min(24.0, q));
    return Math.round(((Math.log(c) - Q_LOG_MIN) / (Q_LOG_MAX - Q_LOG_MIN)) * 1000);
  }
  function normSliderToQ(v) {
    const n = Math.max(0, Math.min(1, v / 1000));
    return Math.round(Math.exp(Q_LOG_MIN + n * (Q_LOG_MAX - Q_LOG_MIN)) * 100) / 100;
  }

  function syncNodeContextMenu() {
    const idx = state.ctxBandIdx;
    const menu = $("eq-node-menu");
    if (idx < 0 || !state.settings || menu.hidden) return;
    const b = state.settings.config.eq_bands[idx];
    if (!b || !b.enabled) {
      closeNodeContextMenu();
      return;
    }
    $("ctx-band-swatch").style.background = bandColor(idx);
    const gainTxt = bandHasGain(b.filter_type)
      ? ` · ${b.gain_db >= 0 ? "+" : ""}${b.gain_db.toFixed(1)} dB`
      : "";
    $("ctx-band-title").textContent = `B${idx + 1} · ${formatFreq(b.freq_hz)}${gainTxt}`;

    $("ctx-shapes-grid").querySelectorAll(".ctx-shape-btn").forEach((btn) => {
      btn.classList.toggle("active", btn.dataset.shape === b.filter_type);
    });

    $("ctx-q-val").textContent = `Q ${b.q.toFixed(2)}`;
    $("ctx-rng-q").value = qToNormSlider(b.q);
    $("ctx-q-presets").querySelectorAll(".ctx-chip").forEach((btn) => {
      const targetQ = parseFloat(btn.dataset.q);
      btn.classList.toggle("active", Math.abs(b.q - targetQ) / targetQ < 0.18);
    });

    const hasSlope = bandHasSlope(b.filter_type);
    $("ctx-slope-section").hidden = !hasSlope;
    if (hasSlope) {
      const sl = String(b.slope_db || 12);
      $("ctx-slopes-row").querySelectorAll(".ctx-chip").forEach((btn) => {
        btn.classList.toggle("active", btn.dataset.slope === sl);
      });
    }

    const isSolo = state.settings.config.solo_band === idx;
    $("ctx-btn-solo").classList.toggle("soloing", isSolo);
    $("ctx-btn-zero").disabled = !bandHasGain(b.filter_type);
  }

  function openNodeContextMenu(idx, clientX, clientY) {
    if (!state.settings) return;
    state.selectedBand = idx;
    state.ctxBandIdx = idx;
    syncEqControls();
    drawEqCanvas();

    const menu = $("eq-node-menu");
    menu.hidden = false;
    syncNodeContextMenu();

    // Clamp cleanly inside viewport so it never clips off-screen
    const mw = menu.offsetWidth || 286;
    const mh = menu.offsetHeight || 310;
    const x = Math.max(10, Math.min(window.innerWidth - mw - 10, clientX + 8));
    const y = Math.max(10, Math.min(window.innerHeight - mh - 10, clientY + 8));
    menu.style.left = `${x}px`;
    menu.style.top = `${y}px`;
  }

  function closeNodeContextMenu() {
    state.ctxBandIdx = -1;
    $("eq-node-menu").hidden = true;
  }

  $("ctx-close").addEventListener("click", closeNodeContextMenu);

  $("ctx-shapes-grid").querySelectorAll(".ctx-shape-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      const b = state.settings?.config.eq_bands[state.ctxBandIdx];
      if (!b) return;
      recordUndoPoint(state.settings.config);
      b.filter_type = btn.dataset.shape;
      syncEqControls();
      syncNodeContextMenu();
      pushConfig(true);
    });
  });

  $("ctx-q-presets").querySelectorAll(".ctx-chip").forEach((btn) => {
    btn.addEventListener("click", () => {
      const b = state.settings?.config.eq_bands[state.ctxBandIdx];
      if (!b) return;
      recordUndoPoint(state.settings.config);
      b.q = parseFloat(btn.dataset.q) || 1.41;
      syncEqControls();
      syncNodeContextMenu();
      pushConfig(true);
    });
  });

  $("ctx-rng-q").addEventListener("input", (e) => {
    const b = state.settings?.config.eq_bands[state.ctxBandIdx];
    if (!b) return;
    beginContinuousEdit();
    b.q = normSliderToQ(parseFloat(e.target.value));
    syncEqControls();
    syncNodeContextMenu();
    pushConfig(false);
  });

  $("ctx-slopes-row").querySelectorAll(".ctx-chip").forEach((btn) => {
    btn.addEventListener("click", () => {
      const b = state.settings?.config.eq_bands[state.ctxBandIdx];
      if (!b) return;
      recordUndoPoint(state.settings.config);
      b.slope_db = parseInt(btn.dataset.slope, 10) || 12;
      syncEqControls();
      syncNodeContextMenu();
      pushConfig(true);
    });
  });

  $("ctx-btn-solo").addEventListener("click", () => {
    if (!state.settings || state.ctxBandIdx < 0) return;
    const cur = state.settings.config.solo_band;
    state.settings.config.solo_band = cur === state.ctxBandIdx ? -1 : state.ctxBandIdx;
    syncEqControls();
    syncNodeContextMenu();
    pushConfig(true);
  });

  $("ctx-btn-zero").addEventListener("click", () => {
    const b = state.settings?.config.eq_bands[state.ctxBandIdx];
    if (!b || !bandHasGain(b.filter_type)) return;
    recordUndoPoint(state.settings.config);
    b.gain_db = 0;
    syncEqControls();
    syncNodeContextMenu();
    pushConfig(true);
  });

  $("ctx-btn-delete").addEventListener("click", () => {
    const idx = state.ctxBandIdx;
    closeNodeContextMenu();
    if (idx >= 0) deleteBand(idx);
  });

  window.addEventListener("mousedown", (e) => {
    const menu = $("eq-node-menu");
    if (!menu.hidden && !menu.contains(e.target)) {
      closeNodeContextMenu();
    }
  });

  eqCanvas.addEventListener("contextmenu", (e) => {
    e.preventDefault();
    if (!state.settings) return;
    const r = eqCanvas.getBoundingClientRect();
    const plot = eqPlotRect(r.width, r.height);
    const hit = hitTestBand(e.clientX - r.left, e.clientY - r.top, plot);
    if (hit >= 0) {
      openNodeContextMenu(hit, e.clientX, e.clientY);
    } else {
      closeNodeContextMenu();
    }
  });

  eqCanvas.addEventListener("dblclick", (e) => {
    if (!state.settings) return;
    const r = eqCanvas.getBoundingClientRect();
    const mx = e.clientX - r.left;
    const my = e.clientY - r.top;
    const plot = eqPlotRect(r.width, r.height);

    const hit = hitTestBand(mx, my, plot);
    if (hit >= 0) {
      // Double-click existing node -> reset gain to 0 dB
      recordUndoPoint(state.settings.config);
      state.settings.config.eq_bands[hit].gain_db = 0;
      syncEqControls();
      pushConfig(true);
    } else if (mx >= plot.x && mx <= plot.x + plot.w && my >= plot.y && my <= plot.y + plot.h) {
      // Pro-Q Double-click empty canvas -> add a brand-new EQ point right there!
      const freq = normToFreq((mx - plot.x) / plot.w);
      const gain = yToGain(my, plot);
      const slot = addBandAt(freq, gain);
      if (slot >= 0) showToast(t("toast_band_added", { freq: formatFreq(freq) }));
    }
  });

  window.addEventListener("mousemove", (e) => {
    if (!state.settings) return;
    const r = eqCanvas.getBoundingClientRect();
    const mx = e.clientX - r.left;
    const my = e.clientY - r.top;
    const plot = eqPlotRect(r.width, r.height);

    if (state.draggingBand >= 0) {
      const b = state.settings.config.eq_bands[state.draggingBand];
      if (!b) return;
      const norm = (mx - plot.x) / plot.w;
      const rawFreq = normToFreq(norm);
      b.freq_hz = e.shiftKey
        ? Math.round(b.freq_hz + (rawFreq - b.freq_hz) * 0.2)
        : Math.round(rawFreq);
      b.freq_hz = Math.max(15, Math.min(20000, b.freq_hz));
      if (bandHasGain(b.filter_type)) {
        const rawGain = yToGain(my, plot);
        b.gain_db = e.shiftKey
          ? Math.round((b.gain_db + (rawGain - b.gain_db) * 0.2) * 10) / 10
          : Math.round(rawGain * 10) / 10;
      }
      const slopePart = bandHasSlope(b.filter_type) ? ` · ${b.slope_db || 12} dB/oct` : "";
      const soloPart = state.settings.config.solo_band === state.draggingBand ? " · 🎧 SOLO" : "";
      showCursorHud(mx, my, `${formatFreq(b.freq_hz)} · ${b.gain_db >= 0 ? "+" : ""}${b.gain_db.toFixed(1)} dB · Q ${b.q.toFixed(2)}${slopePart}${soloPart}`);
      syncEqControls();
      pushConfig(false);
      return;
    }

    // Hover highlight & cursor readout when inside canvas
    if (mx >= 0 && mx <= r.width && my >= 0 && my <= r.height) {
      const hit = hitTestBand(mx, my, plot);
      if (hit !== state.hoveredBand) {
        state.hoveredBand = hit;
        drawEqCanvas();
      }
      const overPeak = state.peakHitBoxes.some(
        (box) => mx >= box.x && mx <= box.x + box.w && my >= box.y && my <= box.y + box.h
      );
      eqCanvas.style.cursor = hit >= 0 || overPeak ? "pointer" : "crosshair";
      if (hit >= 0) {
        const b = state.settings.config.eq_bands[hit];
        showCursorHud(mx, my, `B${hit + 1} · ${formatFreq(b.freq_hz)} · ${b.gain_db >= 0 ? "+" : ""}${b.gain_db.toFixed(1)} dB · Q ${b.q.toFixed(2)}`);
      } else {
        showCursorHud(0, 0, null);
      }
    } else if (state.hoveredBand !== -1) {
      state.hoveredBand = -1;
      showCursorHud(0, 0, null);
      drawEqCanvas();
    }
  });

  window.addEventListener("mouseup", () => {
    if (state.draggingBand >= 0) {
      state.draggingBand = -1;
      showCursorHud(0, 0, null);
      if (state.altSoloActive) {
        state.altSoloActive = false;
        state.settings.config.solo_band = -1;
        syncEqControls();
      }
      commitContinuousEditNow();
      pushConfig(true);
    }
  });

  eqCanvas.addEventListener("wheel", (e) => {
    if (!state.settings) return;
    e.preventDefault();
    const b = state.settings.config.eq_bands[state.selectedBand];
    if (!b || !b.enabled) return;
    beginContinuousEdit();
    const factor = e.deltaY < 0 ? 1.12 : 0.89;
    b.q = Math.max(0.1, Math.min(24.0, Math.round(b.q * factor * 100) / 100));
    syncEqControls();
    pushConfig(false);
  });

  /* ---- Compressor Transfer Curve Canvas ---- */
  const compCanvas = $("comp-canvas");
  const compCtx = compCanvas.getContext("2d");

  function drawCompCanvas() {
    if (!compCanvas || !state.settings) return;
    const dpr = window.devicePixelRatio || 1;
    const cw = compCanvas.clientWidth;
    const ch = compCanvas.clientHeight;
    if (cw === 0 || ch === 0) return;
    if (compCanvas.width !== Math.round(cw * dpr) || compCanvas.height !== Math.round(ch * dpr)) {
      compCanvas.width = Math.round(cw * dpr);
      compCanvas.height = Math.round(ch * dpr);
    }

    const ctx = compCtx;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cw, ch);

    const pad = 34;
    const pw = cw - pad * 1.5;
    const ph = ch - pad * 1.6;
    const xOf = (db) => pad + ((db + 60) / 60) * pw;
    const yOf = (db) => pad * 0.6 + (1 - (Math.max(-60, Math.min(0, db)) + 60) / 60) * ph;

    ctx.strokeStyle = "rgba(148, 163, 184, 0.14)";
    ctx.lineWidth = 1;
    ctx.font = "10.5px Inter, sans-serif";
    ctx.fillStyle = "rgba(148, 163, 184, 0.72)";
    for (let db = -60; db <= 0; db += 12) {
      const x = xOf(db);
      const y = yOf(db);
      ctx.beginPath(); ctx.moveTo(x, yOf(0)); ctx.lineTo(x, yOf(-60)); ctx.stroke();
      ctx.beginPath(); ctx.moveTo(xOf(-60), y); ctx.lineTo(xOf(0), y); ctx.stroke();
      ctx.textAlign = "center";
      ctx.fillText(`${db}`, x, yOf(-60) + 14);
      ctx.textAlign = "right";
      ctx.fillText(`${db}`, xOf(-60) - 6, y + 3);
    }

    ctx.setLineDash([4, 4]);
    ctx.strokeStyle = "rgba(148, 163, 184, 0.35)";
    ctx.beginPath();
    ctx.moveTo(xOf(-60), yOf(-60));
    ctx.lineTo(xOf(0), yOf(0));
    ctx.stroke();
    ctx.setLineDash([]);

    const th = state.settings.config.comp.threshold_db;
    ctx.strokeStyle = "rgba(245, 158, 11, 0.5)";
    ctx.beginPath();
    ctx.moveTo(xOf(th), yOf(-60));
    ctx.lineTo(xOf(th), yOf(0));
    ctx.stroke();

    if (state.compCurve.length > 1) {
      ctx.beginPath();
      state.compCurve.forEach(([x, y], i) => {
        const px = xOf(x);
        const py = yOf(y);
        if (i === 0) ctx.moveTo(px, py);
        else ctx.lineTo(px, py);
      });
      ctx.strokeStyle = state.settings.config.comp.enabled ? "#fbbf24" : "rgba(148,163,184,0.45)";
      ctx.lineWidth = 2.6;
      ctx.stroke();
    }

    if (state.telemetry) {
      const inDb = Math.max(-60, Math.min(0, Math.max(state.telemetry.input_peak_db[0], state.telemetry.input_peak_db[1])));
      const idx = Math.max(0, Math.min(state.compCurve.length - 1, Math.round(inDb + 60)));
      const pt = state.compCurve[idx];
      if (pt) {
        ctx.beginPath();
        ctx.arc(xOf(pt[0]), yOf(pt[1]), 6, 0, Math.PI * 2);
        ctx.fillStyle = "#38bdf8";
        ctx.fill();
        ctx.strokeStyle = "#fff";
        ctx.lineWidth = 1.8;
        ctx.stroke();
      }
    }
  }

  /* ---- UI Sync Helpers ---- */
  function renderBandPills() {
    const wrap = $("band-pills");
    wrap.innerHTML = "";
    let activeCount = 0;
    state.settings.config.eq_bands.forEach((b, idx) => {
      if (!b.enabled) return;
      activeCount++;
      const btn = document.createElement("button");
      const isSolo = state.settings.config.solo_band === idx;
      btn.className = `band-pill enabled${idx === state.selectedBand ? " selected" : ""}`;
      btn.innerHTML = `<span class="pill-swatch" style="background:${bandColor(idx)}"></span><span>B${idx + 1} · ${formatFreq(b.freq_hz)}${isSolo ? " 🎧" : ""}</span>`;
      btn.addEventListener("click", () => {
        state.selectedBand = idx;
        syncEqControls();
        drawEqCanvas();
      });
      wrap.appendChild(btn);
    });
    $("lbl-band-count").textContent = `${activeCount} / ${state.settings.config.eq_bands.length}`;
  }

  function syncEqControls() {
    const cfg = state.settings.config;
    $("rng-preamp").value = cfg.preamp_db;
    $("lbl-preamp").textContent = `${cfg.preamp_db >= 0 ? "+" : ""}${cfg.preamp_db.toFixed(1)} dB`;
    renderBandPills();

    const b = cfg.eq_bands[state.selectedBand];
    if (!b) return;
    const isSolo = cfg.solo_band === state.selectedBand;
    $("btn-band-solo").classList.toggle("soloing", isSolo);
    $("btn-band-toggle").textContent = b.enabled ? t("band_on") : t("band_off");
    $("btn-band-toggle").classList.toggle("btn-primary", b.enabled);
    $("sel-band-type").value = b.filter_type;
    const showSlope = bandHasSlope(b.filter_type);
    $("ctrl-band-slope").style.opacity = showSlope ? "1" : "0.35";
    $("sel-band-slope").disabled = !showSlope;
    $("sel-band-slope").value = String(b.slope_db || 12);
    $("rng-band-freq").value = Math.round(freqToNorm(b.freq_hz) * 1000);
    $("lbl-band-freq").textContent = formatFreq(b.freq_hz);
    const hasG = bandHasGain(b.filter_type);
    $("rng-band-gain").disabled = !hasG;
    $("rng-band-gain").value = hasG ? b.gain_db : 0;
    $("lbl-band-gain").textContent = hasG ? `${b.gain_db >= 0 ? "+" : ""}${b.gain_db.toFixed(1)} dB` : "—";
    $("rng-band-q").value = b.q;
    $("lbl-band-q").textContent = b.q.toFixed(2);
  }

  function syncWarmthControls() {
    const w = state.settings.config.warmth || { enabled: false, model: "triode_tube", drive: 0.35, mix: 1.0 };
    state.settings.config.warmth = w;
    $("btn-warmth-enable").textContent = w.enabled ? t("warmth_on") : t("warmth_off");
    $("btn-warmth-enable").classList.toggle("btn-primary", w.enabled);
    $("btn-warmth-quick-toggle").textContent = w.enabled ? "ON" : "OFF";
    $("btn-warmth-quick-toggle").classList.toggle("btn-primary", w.enabled);

    const modelLbl =
      w.model === "warm_tape"
        ? t("warmth_m_tape")
        : w.model === "console_xform"
        ? t("warmth_m_console")
        : t("warmth_m_triode");
    $("summary-warmth").textContent = w.enabled
      ? `${modelLbl} · Drive ${Math.round(w.drive * 100)}%`
      : t("dock_off_hint");

    $("btn-warmth-triode").classList.toggle("active", w.model === "triode_tube");
    $("btn-warmth-tape").classList.toggle("active", w.model === "warm_tape");
    $("btn-warmth-console").classList.toggle("active", w.model === "console_xform");
    $("rng-warmth-drive").value = Math.round(w.drive * 100);
    $("lbl-warmth-drive").textContent = `${Math.round(w.drive * 100)}%`;
    $("rng-warmth-mix").value = Math.round(w.mix * 100);
    $("lbl-warmth-mix").textContent = `${Math.round(w.mix * 100)}%`;
  }

  function syncCompControls() {
    const c = state.settings.config.comp;
    $("btn-comp-enable").textContent = c.enabled ? t("comp_on") : t("comp_off");
    $("btn-comp-enable").classList.toggle("btn-primary", c.enabled);
    $("btn-comp-quick-toggle").textContent = c.enabled ? "ON" : "OFF";
    $("btn-comp-quick-toggle").classList.toggle("btn-primary", c.enabled);
    $("summary-comp").textContent = c.enabled
      ? `Thresh ${c.threshold_db.toFixed(0)} dB · ${c.ratio.toFixed(1)}:1 · Makeup ${c.makeup_db >= 0 ? "+" : ""}${c.makeup_db.toFixed(1)} dB`
      : t("dock_off_hint");
    $("rng-comp-thresh").value = c.threshold_db;
    $("lbl-comp-thresh").textContent = `${c.threshold_db.toFixed(1)} dB`;
    $("rng-comp-ratio").value = c.ratio;
    $("lbl-comp-ratio").textContent = `${c.ratio.toFixed(1)} : 1`;
    $("rng-comp-knee").value = c.knee_db;
    $("lbl-comp-knee").textContent = `${c.knee_db.toFixed(1)} dB`;
    $("rng-comp-attack").value = c.attack_ms;
    $("lbl-comp-attack").textContent = `${c.attack_ms.toFixed(1)} ms`;
    $("rng-comp-release").value = c.release_ms;
    $("lbl-comp-release").textContent = `${Math.round(c.release_ms)} ms`;
    $("rng-comp-makeup").value = c.makeup_db;
    $("lbl-comp-makeup").textContent = `${c.makeup_db >= 0 ? "+" : ""}${c.makeup_db.toFixed(1)} dB`;
    $("rng-comp-schpf").value = c.sidechain_hpf_hz;
    $("lbl-comp-schpf").textContent = c.sidechain_hpf_hz < 15 ? t("off_fullband") : `${Math.round(c.sidechain_hpf_hz)} Hz`;
    $("rng-comp-mix").value = Math.round(c.mix * 100);
    $("lbl-comp-mix").textContent = `${Math.round(c.mix * 100)}%`;
    $("chk-comp-automakeup").checked = c.auto_makeup;
  }

  function syncLimiterControls() {
    const l = state.settings.config.limiter;
    $("btn-lim-enable").textContent = l.enabled ? t("lim_on") : t("lim_off");
    $("btn-lim-enable").classList.toggle("btn-primary", l.enabled);
    $("btn-lim-quick-toggle").textContent = l.enabled ? "ON" : "OFF";
    $("btn-lim-quick-toggle").classList.toggle("btn-primary", l.enabled);
    const modeTxt = l.mode === "lookahead" ? `Lookahead (${l.lookahead_ms.toFixed(1)} ms)` : "Zero-Latency (0 ms)";
    $("summary-lim").textContent = l.enabled
      ? `${modeTxt} · Ceiling ${l.ceiling_db.toFixed(1)} dBFS`
      : t("dock_off_hint");
    $("btn-lim-zero").classList.toggle("active", l.mode === "zero_latency");
    $("btn-lim-lookahead").classList.toggle("active", l.mode === "lookahead");
    $("ctrl-lim-lookahead").style.opacity = l.mode === "lookahead" ? "1" : "0.4";
    $("rng-lim-ceiling").value = l.ceiling_db;
    $("lbl-lim-ceiling").textContent = `${l.ceiling_db.toFixed(1)} dBFS`;
    $("rng-lim-release").value = l.release_ms;
    $("lbl-lim-release").textContent = `${Math.round(l.release_ms)} ms`;
    $("rng-lim-lookahead").value = l.lookahead_ms;
    $("lbl-lim-lookahead").textContent = `${l.lookahead_ms.toFixed(1)} ms`;
    const lat = l.enabled && l.mode === "lookahead" ? l.lookahead_ms : 0;
    $("stat-lim-latency").textContent = `${lat.toFixed(2)} ms`;
  }

  function syncHeaderAndStatus() {
    const cfg = state.settings.config;
    const isOn = !cfg.bypass;
    const isGaming = cfg.profile_mode === "gaming";
    $("mode-music-btn").classList.toggle("active", !isGaming);
    $("mode-gaming-btn").classList.toggle("active", isGaming);

    $("chip-eq").classList.toggle("on", cfg.eq_enabled && isOn);
    $("chip-warmth").classList.toggle("on", Boolean(cfg.warmth?.enabled) && isOn);
    $("chip-comp").classList.toggle("on", cfg.comp.enabled && isOn);
    $("chip-limiter").classList.toggle("on", cfg.limiter.enabled && isOn);
    $("dot-eq").classList.toggle("on", cfg.eq_enabled && isOn);
    $("dot-warmth").classList.toggle("on", Boolean(cfg.warmth?.enabled) && isOn);
    $("dot-comp").classList.toggle("on", cfg.comp.enabled && isOn);
    $("dot-limiter").classList.toggle("on", cfg.limiter.enabled && isOn);

    const brandStatus = $("brand-power-status");
    brandStatus.classList.toggle("on", isOn);
    brandStatus.classList.toggle("off", !isOn);
    $("brand-power-text").textContent = isOn ? "ON" : "OFF";

    const pwrBtn = $("btn-power");
    pwrBtn.classList.toggle("is-on", isOn);
    pwrBtn.classList.toggle("is-off", !isOn);
    $("power-btn-label").textContent = isOn ? "ON" : "OFF";

    $("btn-sim-toggle").textContent = state.previewRunning ? t("sim_on") : t("sim_off");
    $("btn-sim-toggle").classList.toggle("btn-primary", state.previewRunning);

    const selTop = $("sel-topbar-preset");
    if (selTop && selTop.value !== state.settings.active_preset_id) {
      selTop.value = state.settings.active_preset_id;
    }

    const badge = $("auto-process-badge");
    if (state.autoProcess) {
      badge.textContent = `Auto-Switch: ${state.autoProcess}`;
      badge.style.display = "inline-block";
    } else {
      badge.style.display = "none";
    }
  }

  function renderTopbarPresets() {
    const sel = $("sel-topbar-preset");
    if (!sel) return;
    sel.innerHTML = "";
    const groups = [
      { label: t("mode_music"), cat: "music" },
      { label: t("mode_gaming"), cat: "gaming" },
    ];
    for (const g of groups) {
      const og = document.createElement("optgroup");
      og.label = g.label;
      for (const p of state.presets.filter((x) => x.category === g.cat)) {
        const opt = document.createElement("option");
        opt.value = p.id;
        opt.textContent = p.name;
        if (p.id === state.settings?.active_preset_id) opt.selected = true;
        og.appendChild(opt);
      }
      sel.appendChild(og);
    }
  }

  function renderPresets() {
    const gamingEl = $("gaming-presets-list");
    const musicEl = $("music-presets-list");
    gamingEl.innerHTML = "";
    musicEl.innerHTML = "";

    for (const p of state.presets) {
      const card = document.createElement("div");
      card.className = `preset-card${p.id === state.settings.active_preset_id ? " active" : ""}`;
      const procs = (p.process_match || []).map((pr) => `<span class="proc-chip">${pr}</span>`).join("");
      card.innerHTML = `
        <div class="preset-head">
          <span class="preset-title">${p.name}</span>
          <div class="preset-card-actions">
            <button class="preset-act-btn btn-rename" title="${t("tip_rename")}">
              <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 20h9"/><path d="M16.5 3.5a2.1 2.1 0 0 1 3 3L7 19l-4 1 1-4Z"/></svg>
            </button>
            <button class="preset-act-btn btn-import-txt" title="${t("tip_import_txt")}">
              <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="7 10 12 15 17 10"/><line x1="12" y1="15" x2="12" y2="3"/></svg>
            </button>
            <button class="preset-act-btn btn-export-txt" title="${t("tip_export_txt")}">
              <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="17 8 12 3 7 8"/><line x1="12" y1="3" x2="12" y2="15"/></svg>
            </button>
            ${!p.builtin ? `<button class="preset-act-btn danger btn-del" title="${t("btn_delete")}"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polyline points="3 6 5 6 21 6"/><path d="M19 6l-1 14a2 2 0 0 1-2 2H8a2 2 0 0 1-2-2L5 6"/><path d="M10 11v6M14 11v6"/></svg></button>` : ""}
          </div>
        </div>
        <div class="preset-desc">${p.description}</div>
        ${procs ? `<div class="preset-meta">${procs}</div>` : ""}
      `;
      card.addEventListener("click", (e) => {
        if (e.target.closest(".preset-card-actions")) return;
        applyPreset(p.id);
      });
      card.querySelector(".btn-rename").addEventListener("click", (e) => {
        e.stopPropagation();
        openRenameModal(p.id);
      });
      card.querySelector(".btn-import-txt").addEventListener("click", (e) => {
        e.stopPropagation();
        triggerImportTxt(p.id);
      });
      card.querySelector(".btn-export-txt").addEventListener("click", (e) => {
        e.stopPropagation();
        triggerExportTxt(p.id);
      });
      const del = card.querySelector(".btn-del");
      if (del) {
        del.addEventListener("click", async (e) => {
          e.stopPropagation();
          try {
            const data = await invoke("remove_custom_preset", { presetId: p.id });
            state.undoStack = [];
            state.redoStack = [];
            state.dirty = false;
            applyBootstrap(data);
            showToast(t("toast_preset_deleted"));
          } catch (err) {
            showToast(String(err));
          }
        });
      }
      if (p.category === "gaming") gamingEl.appendChild(card);
      else musicEl.appendChild(card);
    }
  }

  function applyBootstrap(data) {
    state.settings = data.settings;
    state.resolvedLang = data.resolved_language || "en";
    state.systemLang = data.system_language || "en";
    state.appVersion = data.app_version || "0.1.0";
    state.latestUpdate = data.latest_update || state.latestUpdate;
    state.presets = data.presets;
    state.eqCurve = data.eq_curve;
    state.eqBandCurves = data.eq_band_curves || [];
    state.compCurve = data.comp_curve;
    state.autoProcess = data.auto_switched_process;
    state.previewRunning = data.preview_running;
    state.platform = data.platform;
    state.aiEnabled = Boolean(data.settings.ai_assist_enabled);
    state.aiAutoScene = Boolean(data.settings.ai_auto_scene);

    document.documentElement.dataset.theme = state.settings.theme || "graphite";
    document.querySelectorAll(".theme-chip").forEach((b) =>
      b.classList.toggle("active", b.dataset.theme === (state.settings.theme || "graphite"))
    );
    $("sel-language").value = state.settings.language || "auto";
    $("chk-tray-close").checked = state.settings.minimize_to_tray !== false;
    $("chk-autostart").checked = Boolean(state.settings.autostart);
    $("chk-auto-switch").checked = state.settings.auto_switch_games !== false;
    $("chk-auto-updates").checked = state.settings.auto_check_updates !== false;
    $("lbl-app-version").textContent = `v${state.appVersion}`;

    const firstOn = state.settings.config.eq_bands.findIndex((b) => b.enabled);
    if (firstOn >= 0 && !state.settings.config.eq_bands[state.selectedBand]?.enabled) {
      state.selectedBand = firstOn;
    }

    applyLanguageUI();
  }

  /* ---- 30fps Telemetry & FFT Poll ---- */
  function dbToMeterPct(db) {
    return Math.max(0, Math.min(100, ((db + 60) / 60) * 100));
  }
  function grToPct(grDb) {
    return Math.max(0, Math.min(100, (Math.abs(grDb) / 24) * 100));
  }

  async function pollTelemetry() {
    if (!invoke || !state.settings || document.hidden || state.telemetryInFlight) return;
    state.telemetryInFlight = true;
    const eqViewActive = $("view-eq").classList.contains("active");
    const wantFft = eqViewActive && state.spectrumVisible && !state.spectrumFrozen;
    try {
      const tel = await invoke("get_telemetry", { includeFft: wantFft });
      state.telemetry = tel;

      // Update smooth exponential live spectrum + Peak-Hold envelope for Pro-Q analyzer
      if (wantFft && tel.spectrum_db && tel.spectrum_db.length > 0) {
        if (!state.smoothBins || state.smoothBins.length !== tel.spectrum_db.length) {
          state.smoothBins = [...tel.spectrum_db];
        } else {
          for (let i = 0; i < tel.spectrum_db.length; i++) {
            const cur = tel.spectrum_db[i];
            const prev = state.smoothBins[i];
            const alpha = cur > prev ? 0.48 : 0.16;
            state.smoothBins[i] = prev + alpha * (cur - prev);
          }
        }
        if (!state.peakHoldBins || state.peakHoldBins.length !== tel.spectrum_db.length) {
          state.peakHoldBins = [...tel.spectrum_db];
        } else {
          for (let i = 0; i < tel.spectrum_db.length; i++) {
            const cur = tel.spectrum_db[i];
            const prev = state.peakHoldBins[i];
            state.peakHoldBins[i] = cur > prev ? cur : Math.max(-96, prev - 0.35);
          }
        }
      }

      const outL = tel.output_peak_db[0];
      const outR = tel.output_peak_db[1];
      $("meter-out-l").style.width = `${dbToMeterPct(outL)}%`;
      $("meter-out-r").style.width = `${dbToMeterPct(outR)}%`;
      $("val-out-l").textContent = outL <= -95 ? "-∞" : outL.toFixed(1);
      $("val-out-r").textContent = outR <= -95 ? "-∞" : outR.toFixed(1);

      const cgr = tel.comp_gr_db;
      const lgr = tel.limiter_gr_db;
      $("meter-comp-gr").style.width = `${grToPct(cgr)}%`;
      $("val-comp-gr").textContent = cgr.toFixed(1);
      $("meter-lim-gr").style.width = `${grToPct(lgr)}%`;
      $("val-lim-gr").textContent = lgr.toFixed(1);

      $("comp-big-gr").style.height = `${grToPct(cgr)}%`;
      $("comp-big-gr-val").textContent = `${cgr.toFixed(1)} dB`;
      $("mini-comp-gr").style.width = `${grToPct(cgr)}%`;
      $("mini-comp-gr-val").textContent = `${cgr.toFixed(1)} dB`;

      $("lim-big-gr").style.width = `${grToPct(lgr)}%`;
      $("mini-lim-gr").style.width = `${grToPct(lgr)}%`;
      $("mini-lim-gr-val").textContent = `${lgr.toFixed(1)} dB`;
      $("stat-lim-gr").textContent = `${lgr.toFixed(1)} dB`;
      $("stat-lim-hit").textContent = tel.limiter_hit ? t("active") : t("clean");
      $("stat-lim-hit").style.color = tel.limiter_hit ? "var(--rose)" : "var(--emerald)";

      const wsat = Math.max(0, Math.min(100, tel.warmth_sat_pct || 0));
      $("mini-warmth-bar").style.width = `${wsat}%`;
      $("mini-warmth-val").textContent = `${Math.round(wsat)}%`;
      $("warmth-big-sat").style.width = `${wsat}%`;
      $("stat-warmth-sat").textContent = `${Math.round(wsat)}%`;

      $("backend-status").textContent = t(`backend_${tel.backend}`) || tel.backend;

      if (eqViewActive) {
        if (state.spectrumVisible) drawEqCanvas();
        if (state.openDrawer === "comp") drawCompCanvas();
      }
    } catch (_) {
      // Ignore transient poll errors
    } finally {
      state.telemetryInFlight = false;
    }
  }

  document.addEventListener("visibilitychange", () => {
    if (!document.hidden && state.settings) {
      pollTelemetry();
      drawEqCanvas();
      if (state.openDrawer === "comp") drawCompCanvas();
    }
  });

  async function init() {
    if (!invoke) return;
    try {
      const savedSpec = localStorage.getItem("goat_spectrum_visible");
      if (savedSpec === "0") state.spectrumVisible = false;
    } catch (_) {}
    syncSpectrumToolbar();
    const data = await invoke("get_bootstrap");
    applyBootstrap(data);
    refreshDevices();
    setInterval(pollTelemetry, 33);
    setInterval(pollAiAssist, 260);

    if (listen) {
      listen("goat-state-changed", async () => {
        const fresh = await invoke("get_bootstrap");
        applyBootstrap(fresh);
      });
      listen("goat-devices-changed", async () => {
        await refreshDevices();
      });
      listen("goat-update-available", (ev) => {
        if (ev.payload) renderUpdateState(ev.payload);
      });
      listen("goat-update-progress", (ev) => {
        const pct = Number(ev.payload || 0);
        $("update-progress-track").hidden = false;
        $("update-progress-fill").style.width = `${pct}%`;
        $("update-banner-progress").textContent = t("upd_downloading", { pct });
      });
      listen("goat-update-status", () => {
        $("update-banner-progress").textContent = t("upd_launching");
      });
      listen("goat-update-error", (ev) => {
        showToast(String(ev.payload));
        $("btn-banner-install").disabled = false;
        $("btn-settings-install").disabled = false;
      });
    }
  }

  window.addEventListener("resize", () => {
    drawEqCanvas();
    drawCompCanvas();
  });

  init();
})();
