// 读取 CI 生成的 firmware/index.json，填好版本信息和下载表，再把刷机按钮指向 firmware/manifest.json。
// 页面上的文字一律用 textContent 填，不拼 HTML。

const FIRMWARE_DIR = "firmware/";

function el(tag, text, attrs) {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  for (const [k, v] of Object.entries(attrs || {})) node.setAttribute(k, v);
  return node;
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

function render(index) {
  const built = index.built ? new Date(index.built).toLocaleString() : "";
  const commit = index.commit ? index.commit.slice(0, 7) : "";
  const meta = document.getElementById("meta");
  meta.textContent = "固件版本 " + index.version + (built ? " · 构建于 " + built : "");
  if (commit) {
    meta.append(" · 提交 ");
    meta.append(
      index.repo
        ? el("a", commit, { href: index.repo + "/commit/" + index.commit, rel: "noopener" })
        : el("code", commit),
    );
  }
  if (index.repo) document.getElementById("repo-link").href = index.repo;

  const rows = index.chips.map((c) => {
    const tr = el("tr");
    tr.append(el("td", c.chipFamily), downloadCell(c.chip, c.app), downloadCell(c.chip, c.factory));
    return tr;
  });
  document.getElementById("chips").replaceChildren(...rows);

  if (index.chips.length > 0) {
    const c = index.chips.find((x) => x.chip === "esp32c3") || index.chips[0];
    document.getElementById("esptool-cmd").textContent =
      "esptool.py --chip " + c.chip + " write_flash 0x0 " + c.factory.path;
  }

  const button = document.getElementById("install-button");
  button.setAttribute("manifest", FIRMWARE_DIR + "manifest.json");
  button.hidden = false;
}

function fail(reason) {
  document.getElementById("meta").textContent = "固件信息读取失败";
  document.getElementById("chips").replaceChildren();
  const box = document.getElementById("load-error");
  box.textContent = "没有读到固件列表（" + reason + "）。请稍后刷新重试。";
  box.hidden = false;
}

fetch(FIRMWARE_DIR + "index.json", { cache: "no-cache" })
  .then((r) => {
    if (!r.ok) throw new Error("HTTP " + r.status);
    return r.json();
  })
  .then(render)
  .catch((e) => fail(e.message));
