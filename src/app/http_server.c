#include "http_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"
#include "cJSON.h"
#include "qr.h"

static const char *TAG = "http";

#define HTTP_MAX_REQUEST 8192
#define HTTP_IO_TIMEOUT  5000

struct http_server {
    oih_gateway_t *gw;
    oih_sock_t *listener;
    oih_thread_t *thread;
    int port;          /* 实际监听的端口 */
    uint64_t start_ms; /* 启动时刻（单调时钟），/api/status 的 uptime 由此起算 */
};

/* 与 gateway-go 的 IndexHandler 同样用途的说明页。
 * 文案跟随浏览器语言（英、简体中文、繁体中文、日、韩），对不上就用英语。 */
static const char k_index_html[] =
    "<!DOCTYPE html>\n"
    "<!-- en, zh, zh-Hant, ja, ko. Follows the browser language; anything else is English. -->\n"
    "<html lang=\"en\">\n"
    "<head>\n"
    "    <meta charset=\"UTF-8\">\n"
    "    <meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
    "    <title>OpenIoTHub gateway-c</title>\n"
    "    <style>\n"
    "        body {\n"
    "            display: flex;\n"
    "            flex-direction: column;\n"
    "            justify-content: center;\n"
    "            align-items: center;\n"
    "            min-height: 100vh;\n"
    "            margin: 0;\n"
    "            font-family: system-ui, sans-serif;\n"
    "        }\n"
    "        .bar {\n"
    "            align-self: flex-end;\n"
    "            margin: 12px 16px 0 0;\n"
    "            font-size: 0.9em;\n"
    "        }\n"
    "        .bar label { margin-right: 6px; }\n"
    "        .qr-box {\n"
    "            display: flex;\n"
    "            flex-direction: column;\n"
    "            align-items: center;\n"
    "            margin: 16px 0 20px;\n"
    "            padding: 16px 20px;\n"
    "            border: 1px solid #f0c36d;\n"
    "            background: #fffaf0;\n"
    "            border-radius: 10px;\n"
    "            max-width: min(420px, 92vw);\n"
    "            text-align: center;\n"
    "        }\n"
    "        .qr-warn {\n"
    "            color: #b45309;\n"
    "            font-size: 0.92em;\n"
    "            line-height: 1.5;\n"
    "            margin: 0 0 12px;\n"
    "        }\n"
    "        .qr-toggle {\n"
    "            padding: 8px 18px;\n"
    "            font-size: 0.95em;\n"
    "            border-radius: 8px;\n"
    "            border: 0;\n"
    "            background: #07c160;\n"
    "            color: #fff;\n"
    "            cursor: pointer;\n"
    "        }\n"
    "        .qr-toggle:hover { opacity: 0.9; }\n"
    "        [hidden] { display: none !important; }\n"
    "        img {\n"
    "            max-width: 100%;\n"
    "            height: auto;\n"
    "            margin: 14px 0 4px;\n"
    "        }\n"
    "        .tip {\n"
    "            color: green;\n"
    "            text-align: center;\n"
    "            font-size: 1.2em;\n"
    "            max-width: 960px;\n"
    "            padding: 0 16px;\n"
    "        }\n"
    "        #access-log {\n"
    "            width: min(960px, 96vw);\n"
    "            margin: 32px 0 24px;\n"
    "        }\n"
    "        #access-log h2 { font-size: 1.1em; margin: 0 0 8px; text-align: center; }\n"
    "        #access-log table { width: 100%; border-collapse: collapse; font-size: 0.9em; }\n"
    "        #access-log th, #access-log td {\n"
    "            text-align: left;\n"
    "            padding: 6px 8px;\n"
    "            border-bottom: 1px solid #ddd;\n"
    "            vertical-align: top;\n"
    "        }\n"
    "        #access-log th, #access-log td.nowrap { white-space: nowrap; }\n"
    "        #access-log td.target { font-family: ui-monospace, monospace; word-break: break-all; }\n"
    "        #access-log .ok { color: green; }\n"
    "        #access-log .failed { color: #c0392b; }\n"
    "        #access-log .empty { color: #888; padding: 12px 0; text-align: center; }\n"
    "    </style>\n"
    "</head>\n"
    "<body>\n"
    "    <div class=\"bar\">\n"
    "        <label id=\"lang-label\" for=\"lang\">Language</label>\n"
    "        <select id=\"lang\"></select>\n"
    "    </div>\n"
    "    <div class=\"qr-box\">\n"
    "        <div id=\"qr-warn\" class=\"qr-warn\">Keep this QR code private. Do not screenshot or share it with others, or unauthorized users may access your gateway.</div>\n"
    "        <button id=\"qr-toggle\" class=\"qr-toggle\" type=\"button\">Show QR code</button>\n"
    "        <img id=\"qr\" data-src=\"/DisplayQrHandler\" alt=\"QR code to add this gateway\" hidden>\n"
    "    </div>\n"
    "    <div id=\"tip\" class=\"tip\">Use <a href=\"https://m.malink.cn/s/RNzqia\" rel=\"noopener\">云亿连</a> (install it from an app store, or open this link on a phone) to scan the QR code above and add this gateway. Then add a host, and add a port under that host, to reach the target. <a href=\"https://www.bilibili.com/video/BV1Tw9pYJE4B\" rel=\"noopener\">Video</a> <a href=\"https://docs.iothub.cloud/typical/index.html#casaoszimaos\" rel=\"noopener\">Docs</a> <a id=\"source-link\" href=\"https://github.com/OpenIoTHub/gateway-go\" rel=\"noopener\">Source</a></div>\n"
    "    <div id=\"access-log\">\n"
    "        <h2 id=\"log-title\">Access log</h2>\n"
    "        <table id=\"access-log-table\" hidden>\n"
    "            <thead>\n"
    "                <tr>\n"
    "                    <th id=\"col-time\">Time</th>\n"
    "                    <th id=\"col-type\">Type</th>\n"
    "                    <th id=\"col-target\">Target</th>\n"
    "                    <th id=\"col-result\">Result</th>\n"
    "                    <th id=\"col-count\">Count</th>\n"
    "                </tr>\n"
    "            </thead>\n"
    "            <tbody id=\"access-log-body\"></tbody>\n"
    "        </table>\n"
    "        <div class=\"empty\" id=\"access-log-empty\">No access yet</div>\n"
    "    </div>\n"
    "    <script>\n"
    "    (function () {\n"
    "        // 英语、简体中文、繁体中文、日语、韩语。跟随 navigator.languages；都对不上用英语。\n"
    "        // 右上角的选择记在 localStorage，默认「跟随系统」。文案只用 textContent 写入。\n"
    "        var SOURCE = \"https://github.com/OpenIoTHub/gateway-go\";\n"
    "        var PRODUCT = \"gateway-c\";\n"
    "        var LANG_KEY = \"oih-gw-lang\";\n"
    "        var PACKS = {\n"
    "            en: {\n"
    "                htmlLang: \"en\",\n"
    "                name: \"English\",\n"
    "                langLabel: \"Language\",\n"
    "                langAuto: \"System language\",\n"
    "                docTitle: \"OpenIoTHub {product}\",\n"
    "                qrAlt: \"QR code to add this gateway\",\n"
    "                qrWarn: \"Keep this QR code private. Do not screenshot or share it with others, or unauthorized users may access your gateway.\",\n"
    "                qrShow: \"Show QR code\",\n"
    "                qrHide: \"Hide QR code\",\n"
    "                tipLead: \"Use \",\n"
    "                appName: \"云亿连\",\n"
    "                tipMid: \" (install it from an app store, or open this link on a phone) to scan the QR code above and add this gateway. Then add a host, and add a port under that host, to reach the target. \",\n"
    "                video: \"Video\",\n"
    "                docs: \"Docs\",\n"
    "                source: \"Source\",\n"
    "                logTitle: \"Access log\",\n"
    "                time: \"Time\",\n"
    "                type: \"Type\",\n"
    "                target: \"Target\",\n"
    "                result: \"Result\",\n"
    "                count: \"Count\",\n"
    "                empty: \"No access yet\",\n"
    "                ok: \"OK\",\n"
    "                failed: \"Failed\"\n"
    "            },\n"
    "            zh: {\n"
    "                htmlLang: \"zh-CN\",\n"
    "                name: \"简体中文\",\n"
    "                langLabel: \"语言\",\n"
    "                langAuto: \"跟随系统\",\n"
    "                docTitle: \"OpenIoTHub 网关 {product}\",\n"
    "                qrAlt: \"扫码添加本网关的二维码\",\n"
    "                qrWarn: \"请勿将此二维码截图或泄露给他人，以免他人添加或访问您的网关。\",\n"
    "                qrShow: \"点击显示二维码\",\n"
    "                qrHide: \"隐藏二维码\",\n"
    "                tipLead: \"使用\",\n"
    "                appName: \"云亿连\",\n"
    "                tipMid: \"（在应用市场搜索下载，或在手机上打开此链接）扫描上面的二维码添加本网关，然后添加主机，在主机下添加端口，就可以访问目标端口了。\",\n"
    "                video: \"视频教程\",\n"
    "                docs: \"文档\",\n"
    "                source: \"开源地址\",\n"
    "                logTitle: \"访问日志\",\n"
    "                time: \"时间\",\n"
    "                type: \"类型\",\n"
    "                target: \"目标\",\n"
    "                result: \"结果\",\n"
    "                count: \"次数\",\n"
    "                empty: \"暂无访问记录\",\n"
    "                ok: \"成功\",\n"
    "                failed: \"失败\"\n"
    "            },\n"
    "            \"zh-Hant\": {\n"
    "                htmlLang: \"zh-Hant\",\n"
    "                name: \"繁體中文\",\n"
    "                langLabel: \"語言\",\n"
    "                langAuto: \"跟隨系統\",\n"
    "                docTitle: \"OpenIoTHub 閘道 {product}\",\n"
    "                qrAlt: \"掃碼加入此閘道的 QR code\",\n"
    "                qrWarn: \"請勿將此 QR code 截圖或洩漏給他人，以免他人加入或存取您的閘道。\",\n"
    "                qrShow: \"點擊顯示 QR code\",\n"
    "                qrHide: \"隱藏 QR code\",\n"
    "                tipLead: \"使用\",\n"
    "                appName: \"云亿连\",\n"
    "                tipMid: \"（在應用商店搜尋下載，或在手機上打開此連結）掃描上方的 QR code 加入此閘道，然後新增主機，在主機下新增連接埠，就可以存取目標連接埠。\",\n"
    "                video: \"影片教學\",\n"
    "                docs: \"文件\",\n"
    "                source: \"原始碼\",\n"
    "                logTitle: \"存取紀錄\",\n"
    "                time: \"時間\",\n"
    "                type: \"類型\",\n"
    "                target: \"目標\",\n"
    "                result: \"結果\",\n"
    "                count: \"次數\",\n"
    "                empty: \"尚無存取紀錄\",\n"
    "                ok: \"成功\",\n"
    "                failed: \"失敗\"\n"
    "            },\n"
    "            ja: {\n"
    "                htmlLang: \"ja\",\n"
    "                name: \"日本語\",\n"
    "                langLabel: \"言語\",\n"
    "                langAuto: \"システムの言語\",\n"
    "                docTitle: \"OpenIoTHub ゲートウェイ {product}\",\n"
    "                qrAlt: \"このゲートウェイを追加する QR コード\",\n"
    "                qrWarn: \"この QR コードをスクリーンショットしたり他人に共有しないでください。不正にゲートウェイへアクセスされる恐れがあります。\",\n"
    "                qrShow: \"QR コードを表示\",\n"
    "                qrHide: \"QR コードを隠す\",\n"
    "                tipLead: \"\",\n"
    "                appName: \"云亿连\",\n"
    "                tipMid: \"（アプリストアで検索するか、このリンクをスマートフォンで開いてください）で上の QR コードを読み取り、このゲートウェイを追加します。続いてホストを追加し、その下にポートを追加すると、対象のポートに接続できます。\",\n"
    "                video: \"動画\",\n"
    "                docs: \"ドキュメント\",\n"
    "                source: \"ソース\",\n"
    "                logTitle: \"アクセスログ\",\n"
    "                time: \"時刻\",\n"
    "                type: \"種類\",\n"
    "                target: \"対象\",\n"
    "                result: \"結果\",\n"
    "                count: \"回数\",\n"
    "                empty: \"アクセスはまだありません\",\n"
    "                ok: \"成功\",\n"
    "                failed: \"失敗\"\n"
    "            },\n"
    "            ko: {\n"
    "                htmlLang: \"ko\",\n"
    "                name: \"한국어\",\n"
    "                langLabel: \"언어\",\n"
    "                langAuto: \"시스템 언어\",\n"
    "                docTitle: \"OpenIoTHub 게이트웨이 {product}\",\n"
    "                qrAlt: \"이 게이트웨이를 추가하는 QR 코드\",\n"
    "                qrWarn: \"이 QR 코드를 캡처하거나 타인에게 공유하지 마세요. 권한 없는 사용자가 게이트웨이에 접근할 수 있습니다.\",\n"
    "                qrShow: \"QR 코드 표시\",\n"
    "                qrHide: \"QR 코드 숨기기\",\n"
    "                tipLead: \"\",\n"
    "                appName: \"云亿连\",\n"
    "                tipMid: \"(앱 스토어에서 검색하거나 휴대폰에서 이 링크를 여세요)으로 위의 QR 코드를 스캔해 이 게이트웨이를 추가하세요. 그런 다음 호스트를 추가하고 그 아래에 포트를 추가하면 대상 포트에 접속할 수 있습니다. \",\n"
    "                video: \"동영상\",\n"
    "                docs: \"문서\",\n"
    "                source: \"소스\",\n"
    "                logTitle: \"접근 로그\",\n"
    "                time: \"시간\",\n"
    "                type: \"유형\",\n"
    "                target: \"대상\",\n"
    "                result: \"결과\",\n"
    "                count: \"횟수\",\n"
    "                empty: \"아직 접근 기록이 없습니다\",\n"
    "                ok: \"성공\",\n"
    "                failed: \"실패\"\n"
    "            }\n"
    "        };\n"
    "\n"
    "        function match(tag) {\n"
    "            var parts, primary, i;\n"
    "            if (!tag) return null;\n"
    "            parts = String(tag).toLowerCase().replace(/_/g, \"-\").split(\"-\");\n"
    "            primary = parts[0];\n"
    "            if (primary === \"zh\") {\n"
    "                for (i = 1; i < parts.length; i++) {\n"
    "                    if (parts[i] === \"hant\" || parts[i] === \"tw\" || parts[i] === \"hk\" || parts[i] === \"mo\") return \"zh-Hant\";\n"
    "                }\n"
    "                return \"zh\";\n"
    "            }\n"
    "            if (primary === \"en\" || primary === \"ja\" || primary === \"ko\") return primary;\n"
    "            return null;\n"
    "        }\n"
    "\n"
    "        function resolve(list) {\n"
    "            var i, hit;\n"
    "            if (!list) return \"en\";\n"
    "            for (i = 0; i < list.length; i++) {\n"
    "                hit = match(list[i]);\n"
    "                if (hit) return hit;\n"
    "            }\n"
    "            return \"en\";\n"
    "        }\n"
    "\n"
    "        function systemLanguages() {\n"
    "            var out, i;\n"
    "            if (typeof navigator === \"undefined\" || !navigator) return [\"en\"];\n"
    "            if (navigator.languages && navigator.languages.length) {\n"
    "                out = [];\n"
    "                for (i = 0; i < navigator.languages.length; i++) out.push(navigator.languages[i]);\n"
    "                return out;\n"
    "            }\n"
    "            return [navigator.language || \"en\"];\n"
    "        }\n"
    "\n"
    "        function storedMode() {\n"
    "            var saved;\n"
    "            try {\n"
    "                if (typeof localStorage === \"undefined\") return \"auto\";\n"
    "                saved = localStorage.getItem(LANG_KEY);\n"
    "                if (saved === \"auto\" || (saved && PACKS[saved])) return saved;\n"
    "            } catch (e) {}\n"
    "            return \"auto\";\n"
    "        }\n"
    "\n"
    "        function fill(template) {\n"
    "            return String(template).split(\"{product}\").join(PRODUCT);\n"
    "        }\n"
    "\n"
    "        function packFor(mode) {\n"
    "            var code = mode === \"auto\" ? resolve(systemLanguages()) : mode;\n"
    "            return PACKS[code] || PACKS.en;\n"
    "        }\n"
    "\n"
    "        function text(id, value) {\n"
    "            var el = document.getElementById(id);\n"
    "            if (el) el.textContent = value;\n"
    "        }\n"
    "\n"
    "        function addText(parent, value) {\n"
    "            parent.appendChild(document.createTextNode(value));\n"
    "        }\n"
    "\n"
    "        function addLink(parent, href, label) {\n"
    "            var a = document.createElement(\"a\");\n"
    "            a.setAttribute(\"href\", href);\n"
    "            a.setAttribute(\"rel\", \"noopener\");\n"
    "            a.textContent = label;\n"
    "            parent.appendChild(a);\n"
    "        }\n"
    "\n"
    "        function fillTip(pack) {\n"
    "            var el = document.getElementById(\"tip\");\n"
    "            if (!el) return;\n"
    "            while (el.firstChild) el.removeChild(el.firstChild);\n"
    "            addText(el, pack.tipLead);\n"
    "            addLink(el, \"https://m.malink.cn/s/RNzqia\", pack.appName);\n"
    "            addText(el, pack.tipMid);\n"
    "            addLink(el, \"https://www.bilibili.com/video/BV1Tw9pYJE4B\", pack.video);\n"
    "            addText(el, \" \");\n"
    "            addLink(el, \"https://docs.iothub.cloud/typical/index.html#casaoszimaos\", pack.docs);\n"
    "            addText(el, \" \");\n"
    "            addLink(el, SOURCE, pack.source);\n"
    "        }\n"
    "\n"
    "        function fillSelect(select, mode, pack) {\n"
    "            var codes = [\"en\", \"zh\", \"zh-Hant\", \"ja\", \"ko\"];\n"
    "            var i, opt;\n"
    "            while (select.firstChild) select.removeChild(select.firstChild);\n"
    "            opt = document.createElement(\"option\");\n"
    "            opt.value = \"auto\";\n"
    "            opt.textContent = pack.langAuto;\n"
    "            select.appendChild(opt);\n"
    "            for (i = 0; i < codes.length; i++) {\n"
    "                opt = document.createElement(\"option\");\n"
    "                opt.value = codes[i];\n"
    "                opt.textContent = PACKS[codes[i]].name;\n"
    "                select.appendChild(opt);\n"
    "            }\n"
    "            select.value = mode;\n"
    "        }\n"
    "\n"
    "        var qrShown = false;\n"
    "\n"
    "        function updateQrButton(pack) {\n"
    "            text(\"qr-toggle\", qrShown ? pack.qrHide : pack.qrShow);\n"
    "        }\n"
    "\n"
    "        function apply(mode) {\n"
    "            var pack = packFor(mode);\n"
    "            var select = document.getElementById(\"lang\");\n"
    "            var qr = document.getElementById(\"qr\");\n"
    "            if (document.documentElement) document.documentElement.lang = pack.htmlLang;\n"
    "            document.title = fill(pack.docTitle);\n"
    "            text(\"lang-label\", pack.langLabel);\n"
    "            text(\"qr-warn\", pack.qrWarn);\n"
    "            updateQrButton(pack);\n"
    "            text(\"log-title\", pack.logTitle);\n"
    "            text(\"col-time\", pack.time);\n"
    "            text(\"col-type\", pack.type);\n"
    "            text(\"col-target\", pack.target);\n"
    "            text(\"col-result\", pack.result);\n"
    "            text(\"col-count\", pack.count);\n"
    "            text(\"access-log-empty\", pack.empty);\n"
    "            if (qr) qr.setAttribute(\"alt\", pack.qrAlt);\n"
    "            fillTip(pack);\n"
    "            if (select) fillSelect(select, mode, pack);\n"
    "            return pack;\n"
    "        }\n"
    "\n"
    "        function cell(row, value, cls) {\n"
    "            var td = document.createElement(\"td\");\n"
    "            td.textContent = value;\n"
    "            if (cls) td.className = cls;\n"
    "            row.appendChild(td);\n"
    "        }\n"
    "\n"
    "        function refresh() {\n"
    "            var table = document.getElementById(\"access-log-table\");\n"
    "            var body = document.getElementById(\"access-log-body\");\n"
    "            var empty = document.getElementById(\"access-log-empty\");\n"
    "            var pack;\n"
    "            if (!table || !body || !empty) return;\n"
    "            pack = packFor(storedMode());\n"
    "            fetch(\"/api/access-log?limit=50\", { cache: \"no-store\" })\n"
    "                .then(function (r) { return r.json(); })\n"
    "                .then(function (data) {\n"
    "                    var entries = data && Array.isArray(data.entries) ? data.entries : [];\n"
    "                    var i, entry, row;\n"
    "                    while (body.firstChild) body.removeChild(body.firstChild);\n"
    "                    for (i = 0; i < entries.length; i++) {\n"
    "                        entry = entries[i];\n"
    "                        row = document.createElement(\"tr\");\n"
    "                        cell(row, entry.time > 0 ? new Date(entry.time * 1000).toLocaleString(pack.htmlLang) : \"-\", \"nowrap\");\n"
    "                        cell(row, String(entry.type), \"nowrap\");\n"
    "                        cell(row, String(entry.target), \"target\");\n"
    "                        cell(row, entry.ok ? pack.ok : pack.failed + (entry.error ? \": \" + entry.error : \"\"), entry.ok ? \"ok\" : \"failed\");\n"
    "                        cell(row, String(entry.count));\n"
    "                        body.appendChild(row);\n"
    "                    }\n"
    "                    table.hidden = entries.length === 0;\n"
    "                    empty.hidden = entries.length !== 0;\n"
    "                })\n"
    "                .catch(function () {});\n"
    "        }\n"
    "\n"
    "        var initial = storedMode();\n"
    "        var select = document.getElementById(\"lang\");\n"
    "        var qrToggle = document.getElementById(\"qr-toggle\");\n"
    "        apply(initial);\n"
    "        if (qrToggle && qrToggle.addEventListener) {\n"
    "            qrToggle.addEventListener(\"click\", function () {\n"
    "                var qr = document.getElementById(\"qr\");\n"
    "                qrShown = !qrShown;\n"
    "                if (qr) {\n"
    "                    if (qrShown && !qr.getAttribute(\"src\")) {\n"
    "                        qr.setAttribute(\"src\", qr.getAttribute(\"data-src\") || \"/DisplayQrHandler\");\n"
    "                    }\n"
    "                    qr.hidden = !qrShown;\n"
    "                    qr.style.display = qrShown ? \"block\" : \"none\";\n"
    "                }\n"
    "                updateQrButton(packFor(storedMode()));\n"
    "            });\n"
    "        }\n"
    "        if (select && select.addEventListener) {\n"
    "            select.addEventListener(\"change\", function () {\n"
    "                try {\n"
    "                    if (typeof localStorage !== \"undefined\") localStorage.setItem(LANG_KEY, select.value);\n"
    "                } catch (e) {}\n"
    "                apply(select.value || \"auto\");\n"
    "                refresh();\n"
    "            });\n"
    "        }\n"
    "        refresh();\n"
    "        setInterval(refresh, 5000);\n"
    "        var root = typeof globalThis !== \"undefined\" ? globalThis : this;\n"
    "        root.OIH_GW_I18N = { match: match, resolve: resolve };\n"
    "    })();\n"
    "    </script>\n"
    "</body>\n"
    "</html>\n"
    "";

static void send_response(oih_sock_t *c, int status, const char *reason, const char *ctype, const char *body,
                          size_t body_len, bool head_only)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %lu\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     status, reason, ctype, (unsigned long)body_len);
    if (oih_sock_send(c, hdr, (size_t)n, HTTP_IO_TIMEOUT) != n) {
        return;
    }
    if (!head_only && body_len > 0) {
        oih_sock_send(c, body, body_len, HTTP_IO_TIMEOUT);
    }
}

static void send_text(oih_sock_t *c, int status, const char *reason, const char *text, bool head_only)
{
    send_response(c, status, reason, "text/plain; charset=utf-8", text, strlen(text), head_only);
}

static void handle_qr(http_server_t *srv, oih_sock_t *c, bool head_only)
{
    char run_id[64], host[256], url[512];
    char *svg;

    if (!oih_gateway_logged(srv->gw) ||
        oih_gateway_login_info(srv->gw, run_id, sizeof(run_id), host, sizeof(host)) != 0) {
        send_text(c, 200, "OK", "no gateway login", head_only);
        return;
    }
    qr_gateway_url(run_id, host, url, sizeof(url));
    svg = qr_render_svg(url, 300);
    if (!svg) {
        send_text(c, 200, "OK", "failed to render QR code", head_only);
        return;
    }
    send_response(c, 200, "OK", "image/svg+xml", svg, strlen(svg), head_only);
    free(svg);
}

/* 查询串里是否有 key=1（或单独的 key） */
static bool query_flag(const char *query, const char *key)
{
    size_t klen = strlen(key);
    const char *p = query;

    while (p && *p) {
        const char *next = strchr(p, '&');
        size_t len = next ? (size_t)(next - p) : strlen(p);

        if (len >= klen && strncmp(p, key, klen) == 0 &&
            (len == klen || (len == klen + 2 && p[klen] == '=' && p[klen + 1] == '1'))) {
            return true;
        }
        p = next ? next + 1 : NULL;
    }
    return false;
}

/* GET /api/status[?qr=1]：网关的运行状态，供管理界面（OpenWrt 的 LuCI 页面等）展示。
 * 只含 /DisplayQrHandler 与启动日志里本来就有的内容（RunId、服务器地址、二维码链接），不含 token。
 * 带 qr=1 时另给出二维码的 SVG 文本（qrSvg），管理界面不必再发一次请求。 */
static void handle_status(http_server_t *srv, oih_sock_t *c, const char *query, bool head_only)
{
    char run_id[64] = "", host[256] = "", url[512] = "";
    cJSON *root = cJSON_CreateObject();
    cJSON *caps;
    uint32_t mask = oih_gateway_capabilities(srv->gw);
    bool logged;
    char *text;
    int i;

    if (!root) {
        send_text(c, 500, "Internal Server Error", "out of memory", head_only);
        return;
    }
    logged = oih_gateway_logged(srv->gw) &&
             oih_gateway_login_info(srv->gw, run_id, sizeof(run_id), host, sizeof(host)) == 0;
    if (logged) {
        qr_gateway_url(run_id, host, url, sizeof(url));
    }
    cJSON_AddStringToObject(root, "name", "gateway-c");
    cJSON_AddStringToObject(root, "version", OIH_GATEWAY_VERSION);
    cJSON_AddStringToObject(root, "os", oih_pal_os());
    cJSON_AddStringToObject(root, "arch", oih_pal_arch());
    cJSON_AddNumberToObject(root, "uptime", (double)((oih_pal_now_ms() - srv->start_ms) / 1000u));
    cJSON_AddBoolToObject(root, "logged", logged);
    cJSON_AddBoolToObject(root, "online", logged && oih_gateway_is_online(srv->gw, run_id));
    cJSON_AddStringToObject(root, "runId", run_id);
    cJSON_AddStringToObject(root, "serverHost", host);
    cJSON_AddStringToObject(root, "qrUrl", url);
    if (logged && query_flag(query, "qr")) {
        char *svg = qr_render_svg(url, 300);
        if (svg) {
            cJSON_AddStringToObject(root, "qrSvg", svg);
            free(svg);
        }
    }
    caps = cJSON_AddArrayToObject(root, "capabilities");
    for (i = 0; caps && i < OIH_CAP_COUNT; i++) {
        if (mask & (1u << i)) {
            cJSON_AddItemToArray(caps, cJSON_CreateString(oih_gateway_capability_id(i)));
        }
    }
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) {
        send_text(c, 500, "Internal Server Error", "out of memory", head_only);
        return;
    }
    send_response(c, 200, "OK", "application/json", text, strlen(text), head_only);
    free(text);
}

/* 查询串里的 limit：缺省或不合法（不是十进制数字、为 0）时返回 0，表示全部（PROTOCOL §12.1） */
static int query_limit(const char *query)
{
    const char *p = query;

    while (p && *p) {
        const char *next = strchr(p, '&');
        size_t len = next ? (size_t)(next - p) : strlen(p);

        if (len > 6 && strncmp(p, "limit=", 6) == 0) {
            long v = 0;
            size_t i;
            for (i = 6; i < len; i++) {
                if (p[i] < '0' || p[i] > '9') {
                    return 0;
                }
                if (v < 1000000) {
                    v = v * 10 + (p[i] - '0'); /* 再大也只是"全部" */
                }
            }
            return (int)v;
        }
        p = next ? next + 1 : NULL;
    }
    return 0;
}

/* GET /api/access-log[?limit=N] */
static void handle_access_log(http_server_t *srv, oih_sock_t *c, const char *query, bool head_only)
{
    size_t len = 0;
    char *json = oih_gateway_access_log_json(srv->gw, query_limit(query), &len);

    if (!json) {
        send_text(c, 500, "Internal Server Error", "out of memory", head_only);
        return;
    }
    send_response(c, 200, "OK", "application/json", json, len, head_only);
    free(json);
}

static void handle_conn(http_server_t *srv, oih_sock_t *c)
{
    char *req = (char *)malloc(HTTP_MAX_REQUEST + 1);
    size_t got = 0;
    char method[8], path[512];
    char *q;
    bool head_only;

    if (!req) {
        return;
    }
    /* 读到请求头结束（不处理请求体：只支持 GET/HEAD） */
    for (;;) {
        int n = oih_sock_recv(c, req + got, HTTP_MAX_REQUEST - got, HTTP_IO_TIMEOUT);
        if (n <= 0) {
            free(req);
            return;
        }
        got += (size_t)n;
        req[got] = '\0';
        if (strstr(req, "\r\n\r\n") || strstr(req, "\n\n")) {
            break;
        }
        if (got >= HTTP_MAX_REQUEST) {
            send_text(c, 431, "Request Header Fields Too Large", "request too large", false);
            free(req);
            return;
        }
    }
    if (sscanf(req, "%7s %511s", method, path) != 2) {
        send_text(c, 400, "Bad Request", "bad request", false);
        free(req);
        return;
    }
    free(req);
    q = strchr(path, '?');
    if (q) {
        *q++ = '\0'; /* q 指向查询串 */
    }
    head_only = strcmp(method, "HEAD") == 0;
    if (strcmp(method, "GET") != 0 && !head_only) {
        send_text(c, 405, "Method Not Allowed", "method not allowed", false);
    } else if (strcmp(path, "/") == 0) {
        send_response(c, 200, "OK", "text/html; charset=utf-8", k_index_html, sizeof(k_index_html) - 1, head_only);
    } else if (strcmp(path, "/DisplayQrHandler") == 0) {
        handle_qr(srv, c, head_only);
    } else if (strcmp(path, "/api/access-log") == 0) {
        handle_access_log(srv, c, q, head_only);
    } else if (strcmp(path, "/api/status") == 0) {
        handle_status(srv, c, q, head_only);
    } else {
        send_text(c, 404, "Not Found", "404 page not found", head_only);
    }
}

static void http_thread(void *arg)
{
    http_server_t *srv = (http_server_t *)arg;
    for (;;) {
        oih_sock_t *c = oih_sock_tcp_accept(srv->listener, -1, NULL);
        if (!c) {
            break; /* 监听套接字已关闭 */
        }
        /* 页面很小、访问量极低：在监听线程里串行处理即可 */
        handle_conn(srv, c);
        oih_sock_shutdown(c);
        oih_sock_close(c);
    }
}

http_server_t *http_server_start_at(oih_gateway_t *gw, const char *bind_ip, int port)
{
    http_server_t *srv;
    oih_addr_t bind_addr, bound;

    if (port < 0 || port > 65535) {
        return NULL;
    }
    if (bind_ip && oih_addr_parse(bind_ip, (uint16_t)port, &bind_addr) != OIH_OK) {
        return NULL;
    }
    srv = (http_server_t *)calloc(1, sizeof(*srv));
    if (!srv) {
        return NULL;
    }
    srv->gw = gw;
    srv->start_ms = oih_pal_now_ms();
    srv->listener = oih_sock_tcp_listen(bind_ip ? &bind_addr : NULL, (uint16_t)port, 16);
    if (!srv->listener) {
        free(srv);
        return NULL;
    }
    srv->port = port;
    if (oih_sock_local_addr(srv->listener, &bound) == OIH_OK) {
        srv->port = bound.port; /* port 为 0 时取系统分配的端口 */
    }
    srv->thread = oih_thread_create(http_thread, srv, 0);
    if (!srv->thread) {
        oih_sock_close(srv->listener);
        free(srv);
        return NULL;
    }
    OIH_LOGI(TAG, "Http 监听端口: %d", srv->port);
    return srv;
}

http_server_t *http_server_start(oih_gateway_t *gw, int port)
{
    if (port <= 0) {
        return NULL;
    }
    return http_server_start_at(gw, NULL, port);
}

int http_server_port(const http_server_t *srv)
{
    return srv ? srv->port : 0;
}

void http_server_stop(http_server_t *srv)
{
    if (!srv) {
        return;
    }
    oih_sock_shutdown(srv->listener);
    oih_thread_join(srv->thread);
    oih_sock_close(srv->listener);
    free(srv);
}
