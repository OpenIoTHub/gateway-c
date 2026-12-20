// 读取 CI 生成的 firmware/index.json（以及各 Flash 规格对应的 index-<flash>.json），
// 填好版本信息、Flash 容量选择和下载表，再把刷机按钮指向对应的 firmware/manifest-<flash>.json。
// 语言见 i18n.js：默认跟随浏览器，三十五种都对不上就用英语；右上角的选择记在 localStorage。
// 页面上的文字只用 textContent，或 i18n.js 的 renderInline（只生成文本和固定标签）。

const FIRMWARE_DIR = "firmware/";
const LANG_KEY = "oih-fw-lang";
const FLASH_KEY = "oih-fw-flash";

const indexCache = Object.create(null);
let flashVariants = [];
let selectedFlash = "4mb";
let firmwareIndex = null;
let loadFailure = null;
let loadSeq = 0;
let locale = "en";
let mode = "auto";

function msg(key) {
  const pack = OIH_I18N.locales[locale] && OIH_I18N.locales[locale].messages;
  if (pack && Object.prototype.hasOwnProperty.call(pack, key)) return pack[key];
  return OIH_I18N.locales.en.messages[key];
}

function fill(template, vars) {
  return String(template || "").replace(/\{(\w+)\}/g, function (whole, key) {
    return Object.prototype.hasOwnProperty.call(vars, key) ? String(vars[key]) : whole;
  });
}

function el(tag, text, attrs) {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  const names = attrs || {};
  for (const key of Object.keys(names)) node.setAttribute(key, names[key]);
  return node;
}

function systemLanguages() {
  if (navigator.languages && navigator.languages.length) return Array.from(navigator.languages);
  return [navigator.language || "en"];
}

function storedMode() {
  try {
    const saved = localStorage.getItem(LANG_KEY);
    if (saved === "auto" || (saved && OIH_I18N.locales[saved])) return saved;
  } catch (e) {
    /* 隐私模式下读不到 localStorage 就跟随系统 */
  }
  return "auto";
}

function normalizeFlashKey(raw) {
  if (!raw) return "";
  const v = String(raw).trim().toLowerCase();
  const map = {
    "4": "4mb", "4m": "4mb", "4mb": "4mb",
    "8": "8mb", "8m": "8mb", "8mb": "8mb",
    "16": "16mb", "16m": "16mb", "16mb": "16mb",
    "32": "32mb", "32m": "32mb", "32mb": "32mb",
    "64": "64mb", "64m": "64mb", "64mb": "64mb",
    "128": "128mb", "128m": "128mb", "128mb": "128mb",
  };
  return map[v] || "";
}

function preferredFlash(variants, fallbackKey) {
  try {
    const params = new URLSearchParams(window.location.search);
    const fromQuery = normalizeFlashKey(params.get("flash"));
    if (fromQuery && variants.some(function (v) { return v.key === fromQuery; })) return fromQuery;
  } catch (e) {
    /* 忽略 URL 解析错误 */
  }
  try {
    const saved = normalizeFlashKey(localStorage.getItem(FLASH_KEY));
    if (saved && variants.some(function (v) { return v.key === saved; })) return saved;
  } catch (e) {
    /* 隐私模式下读不到 localStorage */
  }
  if (fallbackKey && variants.some(function (v) { return v.key === fallbackKey; })) return fallbackKey;
  return variants.length ? variants[0].key : "4mb";
}

function currentVariant() {
  return (
    flashVariants.find(function (v) { return v.key === selectedFlash; }) ||
    flashVariants[0] || {
      key: "4mb",
      label: "4MB",
      sizeMb: 4,
      ota: false,
      otaSlot: "3.88 MB",
      storageMb: 0,
      chipCount: 0,
      prefix: "",
      manifest: "manifest.json",
      index: "index.json",
    }
  );
}

function flashDisplayLabel(variant) {
  return variant.sizeMb ? variant.sizeMb + " MB" : variant.label || "4 MB";
}

function flashShortLabel(key) {
  const m = /^(\d+)mb$/i.exec(String(key || ""));
  return m ? m[1] + "M" : String(key || "").toUpperCase();
}

function fillLangSelect() {
  const select = document.getElementById("lang");
  const options = [["auto", msg("langAuto")]].concat(
    OIH_I18N.order.map(function (code) {
      return [code, OIH_I18N.locales[code].name];
    }),
  );
  select.replaceChildren.apply(
    select,
    options.map(function (pair) {
      return el("option", pair[1], { value: pair[0] });
    }),
  );
  select.value = mode;
}

function applyStatic() {
  const pack = OIH_I18N.locales[locale];
  document.documentElement.lang = pack.htmlLang;
  document.documentElement.dir = pack.dir || "ltr";
  document.title = msg("docTitle");
  const desc = document.querySelector('meta[name="description"]');
  if (desc) desc.setAttribute("content", msg("docDescription"));

  document.querySelectorAll("[data-i18n]").forEach(function (node) {
    const key = node.getAttribute("data-i18n");
    node.replaceChildren(OIH_I18N.renderInline(msg(key)));
  });
  document.querySelectorAll("[data-i18n-list]").forEach(function (node) {
    const items = msg(node.getAttribute("data-i18n-list"));
    node.replaceChildren.apply(
      node,
      items.map(function (item) {
        const li = document.createElement("li");
        li.append(OIH_I18N.renderInline(item));
        return li;
      }),
    );
  });
  fillLangSelect();
}

function renderFlashControls() {
  const picker = document.getElementById("flash-picker");
  const mainGroup = document.getElementById("flash-options");
  const tableGroup = document.getElementById("chips-flash-options");
  const hint = document.getElementById("flash-hint");

  if (!flashVariants.length) {
    picker.hidden = true;
    tableGroup.hidden = true;
    return;
  }

  const label = msg("flashLabel");
  mainGroup.setAttribute("aria-label", label);
  tableGroup.setAttribute("aria-label", label);

  function buildButtons(container) {
    container.replaceChildren.apply(
      container,
      flashVariants.map(function (variant) {
        const active = variant.key === selectedFlash;
        const btn = el("button", flashDisplayLabel(variant), {
          type: "button",
          class: "flash-btn",
          role: "radio",
          "aria-checked": active ? "true" : "false",
          "data-flash": variant.key,
        });
        btn.addEventListener("click", function () {
          selectFlash(variant.key);
        });
        return btn;
      }),
    );
  }

  buildButtons(mainGroup);
  buildButtons(tableGroup);

  const v = currentVariant();
  const vars = {
    flash: flashDisplayLabel(v),
    slot: v.otaSlot || (v.ota === false ? "3.88 MB" : "2×3.81 MB"),
    storage: v.storageMb || 0,
    count: v.chipCount || (firmwareIndex && firmwareIndex.chips ? firmwareIndex.chips.length : 0),
  };
  if (v.ota === false) {
    hint.textContent = fill(msg("flashHintNoOta"), vars);
    hint.className = "flash-hint warn-inline";
  } else if (v.storageMb && v.storageMb > 0) {
    hint.textContent = fill(msg("flashHintStorage"), vars);
    hint.className = "flash-hint muted";
  } else {
    hint.textContent = fill(msg("flashHint"), vars);
    hint.className = "flash-hint muted";
  }
  picker.hidden = false;
  tableGroup.hidden = flashVariants.length < 2;
}

function setLocale(nextMode) {
  mode = nextMode;
  locale = mode === "auto" ? OIH_I18N.resolve(systemLanguages()) : mode;
  applyStatic();
  renderFlashControls();
  if (firmwareIndex) renderFirmware(firmwareIndex);
  else if (loadFailure) showFailure(loadFailure);
}

function sizeText(bytes) {
  return (bytes / 1024 / 1024).toFixed(2) + " MB";
}

function chipCell(c) {
  const td = el("td");
  td.append(el("div", c.chipFamily, { class: "chip-name" }));
  if (Array.isArray(c.supportedFlashes) && c.supportedFlashes.length > 1) {
    const row = el("div", undefined, { class: "chip-flashes" });
    c.supportedFlashes.forEach(function (fk) {
      const tag = el("button", flashShortLabel(fk), {
        type: "button",
        class: "chip-flash-tag" + (fk === selectedFlash ? " active" : ""),
      });
      tag.addEventListener("click", function () {
        selectFlash(fk);
      });
      row.append(tag);
    });
    td.append(row);
  }
  return td;
}

function downloadCell(prefix, chip, file) {
  const td = el("td");
  td.append(
    el("a", file.path, { href: FIRMWARE_DIR + prefix + chip + "/" + file.path, download: "" }),
    el("span", "  " + sizeText(file.size), { class: "muted" }),
  );
  return td;
}

function noOtaCell() {
  const td = el("td");
  td.append(el("span", msg("otaDisabledCell"), { class: "muted" }));
  return td;
}

function renderFirmware(index) {
  const built = index.built ? new Date(index.built).toLocaleString(OIH_I18N.locales[locale].htmlLang) : "";
  const commit = index.commit ? index.commit.slice(0, 7) : "";
  const meta = document.getElementById("meta");
  const parts = [fill(msg("metaVersion"), { version: index.version })];
  if (built) parts.push(fill(msg("metaBuilt"), { when: built }));
  meta.textContent = parts.join(" · ");
  if (commit) {
    meta.append(" · " + msg("metaCommit") + " ");
    meta.append(
      index.repo
        ? el("a", commit, { href: index.repo + "/commit/" + index.commit, rel: "noopener" })
        : el("code", commit),
    );
  }
  if (index.repo) document.getElementById("repo-link").href = index.repo;

  const variant = currentVariant();
  const prefix = typeof index.pathPrefix === "string" ? index.pathPrefix : (variant.prefix || "");

  document.getElementById("chips").replaceChildren.apply(
    document.getElementById("chips"),
    index.chips.map(function (c) {
      const tr = el("tr");
      const otaSupported = typeof c.ota === "boolean" ? c.ota : variant.ota !== false;
      tr.append(
        chipCell(c),
        otaSupported ? downloadCell(prefix, c.chip, c.app) : noOtaCell(),
        downloadCell(prefix, c.chip, c.factory),
      );
      return tr;
    }),
  );

  if (index.chips.length > 0) {
    const c = index.chips.find(function (x) { return x.chip === "esp32c3"; }) || index.chips[0];
    document.getElementById("esptool-cmd").textContent =
      "esptool.py --chip " + c.chip + " write_flash 0x0 " + c.factory.path;
  }

  const errBox = document.getElementById("load-error");
  errBox.hidden = true;

  const button = document.getElementById("install-button");
  button.setAttribute("manifest", FIRMWARE_DIR + (variant.manifest || "manifest.json"));
  button.hidden = false;
  renderFlashControls();
}

function showFailure(reason) {
  document.getElementById("meta").textContent = msg("metaFail");
  document.getElementById("chips").replaceChildren();
  const box = document.getElementById("load-error");
  box.textContent = fill(msg("loadError"), { reason: reason });
  box.hidden = false;
}

function selectFlash(flashKey) {
  const variant = flashVariants.find(function (v) { return v.key === flashKey; });
  if (!variant) return;
  selectedFlash = variant.key;
  try {
    localStorage.setItem(FLASH_KEY, selectedFlash);
  } catch (e) {
    /* 记不住选择就只对这一页生效 */
  }
  renderFlashControls();

  if (indexCache[selectedFlash]) {
    firmwareIndex = indexCache[selectedFlash];
    renderFirmware(firmwareIndex);
    return;
  }

  const seq = ++loadSeq;
  const tbody = document.getElementById("chips");
  tbody.replaceChildren(el("tr", undefined, {}));
  tbody.firstChild.append(
    el("td", fill(msg("flashLoading"), { flash: flashDisplayLabel(variant) }), { colspan: "3", class: "muted" }),
  );
  const button = document.getElementById("install-button");
  button.hidden = true;

  fetch(FIRMWARE_DIR + variant.index, { cache: "no-cache" })
    .then(function (r) {
      if (!r.ok) throw new Error("HTTP " + r.status);
      return r.json();
    })
    .then(function (index) {
      indexCache[variant.key] = index;
      if (seq !== loadSeq) return;
      firmwareIndex = index;
      renderFirmware(index);
    })
    .catch(function (e) {
      if (seq !== loadSeq) return;
      loadFailure = e.message;
      showFailure(e.message);
    });
}

document.getElementById("lang").addEventListener("change", function () {
  const value = document.getElementById("lang").value;
  try {
    localStorage.setItem(LANG_KEY, value);
  } catch (e) {
    /* 记不住选择就只对这一页生效 */
  }
  setLocale(value);
});

setLocale(storedMode());

fetch(FIRMWARE_DIR + "index.json", { cache: "no-cache" })
  .then(function (r) {
    if (!r.ok) throw new Error("HTTP " + r.status);
    return r.json();
  })
  .then(function (index) {
    const defaultKey = normalizeFlashKey(index.flashKey) || "4mb";
    indexCache[defaultKey] = index;
    if (Array.isArray(index.flashVariants) && index.flashVariants.length) {
      flashVariants = index.flashVariants;
    } else {
      flashVariants = [
        {
          key: defaultKey,
          label: index.flashSize || "4MB",
          sizeMb: 4,
          ota: index.ota !== false,
          otaSlot: index.ota === false ? "3.88 MB" : "2×1.88 MB",
          storageMb: index.storageMb || 0,
          chipCount: Array.isArray(index.chips) ? index.chips.length : 0,
          prefix: index.pathPrefix || "",
          manifest: "manifest.json",
          index: "index.json",
        },
      ];
    }
    const targetKey = preferredFlash(flashVariants, defaultKey);
    if (targetKey === defaultKey) {
      selectedFlash = defaultKey;
      firmwareIndex = index;
      renderFirmware(index);
    } else {
      selectFlash(targetKey);
    }
  })
  .catch(function (e) {
    loadFailure = e.message;
    showFailure(e.message);
  });
