// 读取 CI 生成的 firmware/index.json，填好版本信息和下载表，再把刷机按钮指向 firmware/manifest.json。
// 语言见 i18n.js：默认跟随浏览器，二十五种都对不上就用英语；右上角的选择记在 localStorage。
// 页面上的文字只用 textContent，或 i18n.js 的 renderInline（只生成文本和固定标签）。

const FIRMWARE_DIR = "firmware/";
const LANG_KEY = "oih-fw-lang";

let firmwareIndex = null;
let loadFailure = null;
let locale = "en";
let mode = "auto";

function messages() {
  return OIH_I18N.locales[locale].messages;
}

function fill(template, vars) {
  return template.replace(/\{(\w+)\}/g, function (whole, key) {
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

function fillLangSelect() {
  const select = document.getElementById("lang");
  const options = [["auto", messages().langAuto]].concat(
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
  const m = pack.messages;
  document.documentElement.lang = pack.htmlLang;
  document.documentElement.dir = pack.dir || "ltr";
  document.title = m.docTitle;
  const desc = document.querySelector('meta[name="description"]');
  if (desc) desc.setAttribute("content", m.docDescription);

  document.querySelectorAll("[data-i18n]").forEach(function (node) {
    node.replaceChildren(OIH_I18N.renderInline(m[node.getAttribute("data-i18n")]));
  });
  document.querySelectorAll("[data-i18n-list]").forEach(function (node) {
    const items = m[node.getAttribute("data-i18n-list")];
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

function setLocale(nextMode) {
  mode = nextMode;
  locale = mode === "auto" ? OIH_I18N.resolve(systemLanguages()) : mode;
  applyStatic();
  if (firmwareIndex) renderFirmware(firmwareIndex);
  else if (loadFailure) showFailure(loadFailure);
}

function sizeText(bytes) {
  return (bytes / 1024 / 1024).toFixed(2) + " MB";
}

function downloadCell(chip, file) {
  const td = el("td");
  td.append(
    el("a", file.path, { href: FIRMWARE_DIR + chip + "/" + file.path, download: "" }),
    el("span", "  " + sizeText(file.size), { class: "muted" }),
  );
  return td;
}

function renderFirmware(index) {
  const m = messages();
  const built = index.built ? new Date(index.built).toLocaleString(OIH_I18N.locales[locale].htmlLang) : "";
  const commit = index.commit ? index.commit.slice(0, 7) : "";
  const meta = document.getElementById("meta");
  const parts = [fill(m.metaVersion, { version: index.version })];
  if (built) parts.push(fill(m.metaBuilt, { when: built }));
  meta.textContent = parts.join(" · ");
  if (commit) {
    meta.append(" · " + m.metaCommit + " ");
    meta.append(
      index.repo
        ? el("a", commit, { href: index.repo + "/commit/" + index.commit, rel: "noopener" })
        : el("code", commit),
    );
  }
  if (index.repo) document.getElementById("repo-link").href = index.repo;

  document.getElementById("chips").replaceChildren.apply(
    document.getElementById("chips"),
    index.chips.map(function (c) {
      const tr = el("tr");
      tr.append(el("td", c.chipFamily), downloadCell(c.chip, c.app), downloadCell(c.chip, c.factory));
      return tr;
    }),
  );

  if (index.chips.length > 0) {
    const c = index.chips.find(function (x) { return x.chip === "esp32c3"; }) || index.chips[0];
    document.getElementById("esptool-cmd").textContent =
      "esptool.py --chip " + c.chip + " write_flash 0x0 " + c.factory.path;
  }

  const button = document.getElementById("install-button");
  button.setAttribute("manifest", FIRMWARE_DIR + "manifest.json");
  button.hidden = false;
}

function showFailure(reason) {
  document.getElementById("meta").textContent = messages().metaFail;
  document.getElementById("chips").replaceChildren();
  const box = document.getElementById("load-error");
  box.textContent = fill(messages().loadError, { reason: reason });
  box.hidden = false;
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
    firmwareIndex = index;
    renderFirmware(index);
  })
  .catch(function (e) {
    loadFailure = e.message;
    showFailure(e.message);
  });
