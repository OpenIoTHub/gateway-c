// 刷机页面的文案。五种语言：英语、简体中文、日语、西班牙语、德语。
// 浏览器语言按 navigator.languages 的顺序匹配（zh-CN、en-GB 这类地区变体用对应的语言），
// 五种都对不上时用英语。
//
// 文案里的标记只这四种，由 renderInline 生成对应元素，文本一律进 textContent：
//   {b}…{/b} 加粗   {i}…{/i} 斜体   {c}…{/c} 行内代码   {k}…{/k} 按键
(function () {
  const TAGS = { b: "strong", c: "code", k: "kbd", i: "em" };

  const locales = {
    en: {
      name: "English",
      htmlLang: "en",
      messages: {
        docTitle: "OpenIoTHub gateway firmware · flash an ESP32 in the browser",
        docDescription:
          "Flash the OpenIoTHub gateway firmware (gateway-c) onto an ESP32 board in the browser. Nothing to install.",
        title: "OpenIoTHub gateway firmware",
        lead:
          "Turn an ESP32 board into an OpenIoTHub (云亿连) gateway that reaches devices on your local network. Plug it into a computer with USB and flash it from this page. Nothing to install.",
        metaLoading: "Loading firmware information…",
        metaVersion: "Firmware {version}",
        metaBuilt: "built {when}",
        metaCommit: "commit",
        metaFail: "Could not load firmware information",
        installTitle: "Flash the firmware",
        installSteps: [
          "Connect the board to the computer with a USB cable that {b}carries data{/b}.",
          "Click the button below and pick the board's serial port from the list.",
          "The page detects the chip and selects the matching firmware. Follow the prompts; writing takes a minute or two.",
        ],
        btnInstall: "Connect and flash",
        unsupported:
          "This browser cannot use the Web Serial API. Open this page in a current version of Chrome or Edge on a computer, or download a firmware file below and flash it with esptool.",
        notAllowed: "Web Serial only works on HTTPS pages and on localhost.",
        notes: [
          "The flashing dialog is in English. {i}Erase device{/i} wipes the whole flash: check it on a new board, or when you want to clear the saved Wi-Fi and gateway settings. Leave it unchecked to upgrade and keep those settings.",
          "If the port is missing from the list, install the driver for the board's USB-to-serial chip (CP210x or CH34x).",
          "If it will not connect, hold {k}BOOT{/k} and tap {k}RESET{/k} (or replug the cable) so the chip enters download mode, then try again. Press {k}RESET{/k} once writing finishes.",
        ],
        chipsTitle: "Supported chips and downloads",
        colChip: "Chip",
        colApp: "Update package (web OTA)",
        colFactory: "Full image (esptool)",
        chipsLoading: "Loading…",
        chipsNote:
          "Firmware is built for 4 MB of flash. The ESP32-S3, C3, C6 and C5 builds include Bluetooth provisioning; the original ESP32 build does not.",
        setupTitle: "After flashing: join your Wi-Fi",
        setupSteps: [
          "On startup the board opens a hotspot named {c}OIH-Gateway-XXXX{/c}. Join it from a phone and the setup page should open on its own. If it does not, open {c}http://192.168.4.1/{/c}.",
          "Choose the Wi-Fi network and enter its password. You can also use device provisioning in the 云亿连 / OpenIoTHub app (AirKiss or Bluetooth).",
          "Once the board is on your router, its admin page is at {c}http://<device IP>:34323/{/c}. Scan the QR code there with the app to add this gateway.",
        ],
        setupHint: "Hold {k}BOOT{/k} for 2 seconds and release to enter setup again. Hold it for 5 seconds to factory-reset.",
        otaTitle: "Already running: update over the web",
        otaBody:
          "If the device is already online, no USB cable is needed. Download the {b}update package{/b} for its chip from the table above, open {c}http://<device IP>:34323/ota{/c} on the device, and upload that file. Wi-Fi and gateway settings are kept. If the new firmware fails to start, the device goes back to the previous version.",
        esptoolTitle: "Flash with esptool",
        esptoolBody:
          "Download the {b}full image{/b} for the chip and write it at address 0. It spans from the bootloader through the app partition and overwrites the settings area in between, so the saved Wi-Fi and gateway settings are erased.",
        footerSource: "Source:",
        footerTool: "Flasher:",
        loadError: "Could not load the firmware list ({reason}). Refresh the page and try again.",
        langLabel: "Language",
        langAuto: "System language",
      },
    },
    zh: {
      name: "简体中文",
      htmlLang: "zh-CN",
      messages: {
        docTitle: "OpenIoTHub 网关固件 · ESP32 网页刷机",
        docDescription: "在浏览器里给 ESP32 系列开发板刷入 OpenIoTHub 网关固件（gateway-c），不需要安装任何工具。",
        title: "OpenIoTHub 网关固件",
        lead: "把 ESP32 开发板变成 OpenIoTHub（云亿连）内网穿透网关。用 USB 线接上电脑，在这个页面里直接刷入，不需要安装工具。",
        metaLoading: "正在读取固件信息…",
        metaVersion: "固件版本 {version}",
        metaBuilt: "构建于 {when}",
        metaCommit: "提交",
        metaFail: "固件信息读取失败",
        installTitle: "刷入固件",
        installSteps: [
          "用{b}能传数据{/b}的 USB 线把开发板接到电脑。",
          "点下面的按钮，在弹出的列表里选中开发板的串口。",
          "页面会识别芯片型号并选用对应的固件，按提示操作，大约一两分钟写完。",
        ],
        btnInstall: "连接开发板并刷入",
        unsupported:
          "这个浏览器不支持网页串口。请在电脑上用新版 Chrome 或 Edge 打开本页，或者下载下面的固件文件用 esptool 烧录。",
        notAllowed: "网页串口只能在 HTTPS 页面或 localhost 上使用。",
        notes: [
          "刷机对话框是英文的。{i}Erase device{/i} 表示先擦除整片 Flash：新板子或想清掉已保存的 Wi-Fi 和网关配置时勾选；只想升级并保留配置就不要勾。",
          "列表里看不到串口时，先装好板上 USB 转串口芯片（CP210x、CH34x）的驱动。",
          "连接不上时，按住板上的 {k}BOOT{/k} 键再点一下 {k}RESET{/k}（或重新插线），让芯片进入下载模式后重试。写完之后按一下 {k}RESET{/k}。",
        ],
        chipsTitle: "支持的芯片与固件下载",
        colChip: "芯片",
        colApp: "升级包（网页 OTA 用）",
        colFactory: "整片镜像（esptool 用）",
        chipsLoading: "正在读取…",
        chipsNote: "固件按 4 MB Flash 编译。ESP32-S3 / C3 / C6 / C5 的固件带蓝牙配网，初代 ESP32 没有。",
        setupTitle: "刷完之后：配网",
        setupSteps: [
          "开发板启动后会开一个名为 {c}OIH-Gateway-XXXX{/c} 的热点。手机连上它，配网页面会自动弹出；没弹出就打开 {c}http://192.168.4.1/{/c}。",
          "选择要接入的 Wi-Fi 并填写密码。也可以用云亿连 / OpenIoTHub 应用里的「设备配网」（AirKiss、蓝牙）。",
          "连上路由器之后，管理页在 {c}http://<device IP>:34323/{/c}，页面上的二维码用应用扫一下就能添加这个网关。",
        ],
        setupHint: "按住 {k}BOOT{/k} 键 2 秒松开重新进入配网，按住 5 秒恢复出厂。",
        otaTitle: "已经在运行的设备：网页 OTA 升级",
        otaBody:
          "设备已经联网时不用接 USB 线：在上表下载对应芯片的{b}升级包{/b}，打开设备管理页的 {c}http://<device IP>:34323/ota{/c}，选中这个文件上传即可。Wi-Fi 和网关配置都会保留；新固件启动失败会自动回到升级前的版本。",
        esptoolTitle: "用 esptool 烧录",
        esptoolBody:
          "下载对应芯片的{b}整片镜像{/b}，从 0 地址写入。它从引导程序一直写到应用分区，中间的配置区也会被覆盖：已保存的 Wi-Fi 和网关配置会被清掉。",
        footerSource: "源码：",
        footerTool: "刷机组件：",
        loadError: "没有读到固件列表（{reason}）。请稍后刷新重试。",
        langLabel: "语言",
        langAuto: "跟随系统",
      },
    },
    ja: {
      name: "日本語",
      htmlLang: "ja",
      messages: {
        docTitle: "OpenIoTHub ゲートウェイファームウェア · ブラウザで ESP32 に書き込む",
        docDescription:
          "ブラウザから ESP32 ボードへ OpenIoTHub ゲートウェイファームウェア（gateway-c）を書き込みます。ツールのインストールは不要です。",
        title: "OpenIoTHub ゲートウェイファームウェア",
        lead:
          "ESP32 ボードを、ローカルネットワークの機器へ外から届く OpenIoTHub（云亿连）ゲートウェイにします。USB でパソコンにつなぎ、このページからそのまま書き込めます。インストールは不要です。",
        metaLoading: "ファームウェア情報を読み込んでいます…",
        metaVersion: "ファームウェア {version}",
        metaBuilt: "ビルド {when}",
        metaCommit: "コミット",
        metaFail: "ファームウェア情報を読み込めませんでした",
        installTitle: "ファームウェアを書き込む",
        installSteps: [
          "{b}データ通信できる{/b} USB ケーブルでボードをパソコンに接続します。",
          "下のボタンを押し、一覧からボードのシリアルポートを選びます。",
          "ページがチップを判別し、対応するファームウェアを選びます。表示に従って操作してください。書き込みは 1〜2 分ほどです。",
        ],
        btnInstall: "接続して書き込む",
        unsupported:
          "このブラウザは Web Serial に対応していません。パソコンの新しい Chrome または Edge で開くか、下のファームウェアをダウンロードして esptool で書き込んでください。",
        notAllowed: "Web Serial は HTTPS のページと localhost でのみ使えます。",
        notes: [
          "書き込みダイアログは英語です。{i}Erase device{/i} は Flash 全体を消去します。新品のボードや、保存した Wi-Fi とゲートウェイ設定を消したいときに選んでください。設定を残して更新するだけなら選ばないでください。",
          "一覧にポートが出ないときは、ボードの USB シリアルチップ（CP210x、CH34x）のドライバをインストールしてください。",
          "接続できないときは {k}BOOT{/k} を押したまま {k}RESET{/k} を一度押す（またはケーブルを挿し直す）とダウンロードモードに入ります。書き込みが終わったら {k}RESET{/k} を一度押してください。",
        ],
        chipsTitle: "対応チップとダウンロード",
        colChip: "チップ",
        colApp: "更新パッケージ（Web OTA）",
        colFactory: "全体イメージ（esptool）",
        chipsLoading: "読み込み中…",
        chipsNote:
          "ファームウェアは 4 MB の Flash 向けです。ESP32-S3 / C3 / C6 / C5 には Bluetooth での初期設定が含まれ、初代 ESP32 にはありません。",
        setupTitle: "書き込み後：Wi-Fi の設定",
        setupSteps: [
          "起動すると {c}OIH-Gateway-XXXX{/c} というアクセスポイントが開きます。スマートフォンで接続すると設定ページが自動で開きます。開かない場合は {c}http://192.168.4.1/{/c} を開いてください。",
          "接続する Wi-Fi を選び、パスワードを入力します。云亿连 / OpenIoTHub アプリのデバイス設定（AirKiss、Bluetooth）も使えます。",
          "ルーターに接続できたら、管理ページは {c}http://<device IP>:34323/{/c} です。ページの QR コードをアプリで読み取ると、このゲートウェイを追加できます。",
        ],
        setupHint: "{k}BOOT{/k} を 2 秒押して離すと、もう一度設定モードに入ります。5 秒押すと初期状態に戻ります。",
        otaTitle: "稼働中のデバイス：ブラウザから更新",
        otaBody:
          "すでにネットへ接続しているデバイスに USB ケーブルは不要です。上の表からそのチップの{b}更新パッケージ{/b}をダウンロードし、デバイスの {c}http://<device IP>:34323/ota{/c} でファイルをアップロードします。Wi-Fi とゲートウェイの設定は残ります。新しいファームウェアが起動に失敗すると、更新前のバージョンに自動で戻ります。",
        esptoolTitle: "esptool で書き込む",
        esptoolBody:
          "そのチップの{b}全体イメージ{/b}をダウンロードし、アドレス 0 から書き込みます。ブートローダーからアプリ領域までを書き込むため、間の設定領域も上書きされ、保存した Wi-Fi とゲートウェイ設定は消えます。",
        footerSource: "ソースコード：",
        footerTool: "書き込みコンポーネント：",
        loadError: "ファームウェア一覧を読み込めませんでした（{reason}）。ページを再読み込みして、もう一度試してください。",
        langLabel: "言語",
        langAuto: "システムの言語",
      },
    },
    es: {
      name: "Español",
      htmlLang: "es",
      messages: {
        docTitle: "Firmware de la pasarela OpenIoTHub · grabar un ESP32 en el navegador",
        docDescription:
          "Graba el firmware de la pasarela OpenIoTHub (gateway-c) en una placa ESP32 desde el navegador. No hay que instalar nada.",
        title: "Firmware de la pasarela OpenIoTHub",
        lead:
          "Convierte una placa ESP32 en una pasarela OpenIoTHub (云亿连) para llegar a los equipos de tu red local. Conéctala por USB a un ordenador y graba el firmware desde esta página. No hay que instalar nada.",
        metaLoading: "Cargando la información del firmware…",
        metaVersion: "Firmware {version}",
        metaBuilt: "compilado el {when}",
        metaCommit: "commit",
        metaFail: "No se pudo cargar la información del firmware",
        installTitle: "Grabar el firmware",
        installSteps: [
          "Conecta la placa al ordenador con un cable USB que {b}transmita datos{/b}.",
          "Pulsa el botón de abajo y elige el puerto serie de la placa en la lista.",
          "La página reconoce el chip y elige el firmware correspondiente. Sigue las indicaciones; la escritura tarda uno o dos minutos.",
        ],
        btnInstall: "Conectar y grabar",
        unsupported:
          "Este navegador no admite el puerto serie web. Ábrela en un ordenador con una versión reciente de Chrome o Edge, o descarga un firmware de abajo y grábalo con esptool.",
        notAllowed: "El puerto serie web solo funciona en páginas HTTPS y en localhost.",
        notes: [
          "El cuadro de grabación está en inglés. {i}Erase device{/i} borra toda la Flash: márcalo en una placa nueva o si quieres eliminar el Wi-Fi y la configuración de la pasarela que hay guardados. Déjalo sin marcar para actualizar y conservar esa configuración.",
          "Si el puerto no aparece, instala el controlador del chip USB-serie de la placa (CP210x o CH34x).",
          "Si no conecta, mantén pulsado {k}BOOT{/k} y pulsa {k}RESET{/k} (o vuelve a conectar el cable) para entrar en el modo de descarga, y reinténtalo. Pulsa {k}RESET{/k} cuando termine la escritura.",
        ],
        chipsTitle: "Chips compatibles y descargas",
        colChip: "Chip",
        colApp: "Paquete de actualización (OTA web)",
        colFactory: "Imagen completa (esptool)",
        chipsLoading: "Cargando…",
        chipsNote:
          "El firmware está compilado para 4 MB de Flash. Las compilaciones de ESP32-S3, C3, C6 y C5 incluyen el aprovisionamiento por Bluetooth; la del ESP32 original, no.",
        setupTitle: "Después de grabar: conectar el Wi-Fi",
        setupSteps: [
          "Al arrancar, la placa abre un punto de acceso llamado {c}OIH-Gateway-XXXX{/c}. Conéctate con el teléfono y la página de configuración debería abrirse sola. Si no, abre {c}http://192.168.4.1/{/c}.",
          "Elige la red Wi-Fi e introduce la contraseña. También puedes usar la configuración de dispositivos de la app 云亿连 / OpenIoTHub (AirKiss o Bluetooth).",
          "Cuando la placa esté conectada al router, su página de administración está en {c}http://<device IP>:34323/{/c}. Escanea el código QR de esa página con la app para añadir esta pasarela.",
        ],
        setupHint:
          "Mantén {k}BOOT{/k} dos segundos y suéltalo para volver a la configuración. Mantenlo cinco segundos para restablecer de fábrica.",
        otaTitle: "Si ya está en marcha: actualizar por la web",
        otaBody:
          "Si el dispositivo ya tiene red, no hace falta el cable USB. Descarga en la tabla de arriba el {b}paquete de actualización{/b} de su chip, abre {c}http://<device IP>:34323/ota{/c} en el dispositivo y sube el archivo. Se conservan el Wi-Fi y la configuración de la pasarela. Si el firmware nuevo no arranca, el dispositivo vuelve solo a la versión anterior.",
        esptoolTitle: "Grabar con esptool",
        esptoolBody:
          "Descarga la {b}imagen completa{/b} del chip y escríbela en la dirección 0. Abarca desde el gestor de arranque hasta la partición de la aplicación y sobrescribe la zona de configuración que hay en medio, así que se borran el Wi-Fi y la configuración de la pasarela guardados.",
        footerSource: "Código:",
        footerTool: "Componente de grabación:",
        loadError: "No se pudo leer la lista de firmware ({reason}). Actualiza la página e inténtalo de nuevo.",
        langLabel: "Idioma",
        langAuto: "Idioma del sistema",
      },
    },
    de: {
      name: "Deutsch",
      htmlLang: "de",
      messages: {
        docTitle: "OpenIoTHub-Gateway-Firmware · ESP32 im Browser flashen",
        docDescription:
          "Flashe die OpenIoTHub-Gateway-Firmware (gateway-c) im Browser auf ein ESP32-Board. Nichts zu installieren.",
        title: "OpenIoTHub-Gateway-Firmware",
        lead:
          "Mach aus einem ESP32-Board ein OpenIoTHub-Gateway (云亿连), das Geräte im lokalen Netz von außen erreicht. Per USB an den Rechner anschließen und auf dieser Seite flashen. Nichts zu installieren.",
        metaLoading: "Firmware-Informationen werden geladen…",
        metaVersion: "Firmware {version}",
        metaBuilt: "gebaut am {when}",
        metaCommit: "Commit",
        metaFail: "Firmware-Informationen konnten nicht geladen werden",
        installTitle: "Firmware flashen",
        installSteps: [
          "Verbinde das Board mit einem USB-Kabel, das {b}Daten überträgt{/b}, mit dem Rechner.",
          "Klicke auf die Schaltfläche unten und wähle den seriellen Anschluss des Boards aus.",
          "Die Seite erkennt den Chip und wählt die passende Firmware. Folge den Hinweisen; das Schreiben dauert ein bis zwei Minuten.",
        ],
        btnInstall: "Verbinden und flashen",
        unsupported:
          "Dieser Browser unterstützt die Web-Serial-Schnittstelle nicht. Öffne die Seite auf einem Rechner mit einer aktuellen Version von Chrome oder Edge, oder lade unten eine Firmware herunter und flash sie mit esptool.",
        notAllowed: "Web Serial funktioniert nur auf HTTPS-Seiten und auf localhost.",
        notes: [
          "Der Flash-Dialog ist auf Englisch. {i}Erase device{/i} löscht den gesamten Flash: anhaken bei einem neuen Board oder wenn gespeichertes WLAN und die Gateway-Konfiguration weg sollen. Nicht anhaken, wenn du nur aktualisieren und die Einstellungen behalten willst.",
          "Fehlt der Anschluss in der Liste, installiere den Treiber für den USB-Seriell-Chip des Boards (CP210x oder CH34x).",
          "Kommt keine Verbindung zustande, halte {k}BOOT{/k} gedrückt und tippe {k}RESET{/k} (oder stecke das Kabel neu ein), damit der Chip in den Download-Modus geht, und versuche es erneut. Drücke nach dem Schreiben einmal {k}RESET{/k}.",
        ],
        chipsTitle: "Unterstützte Chips und Downloads",
        colChip: "Chip",
        colApp: "Update-Paket (Web-OTA)",
        colFactory: "Komplettabbild (esptool)",
        chipsLoading: "Wird geladen…",
        chipsNote:
          "Die Firmware ist für 4 MB Flash gebaut. Die Varianten für ESP32-S3, C3, C6 und C5 enthalten die Bluetooth-Einrichtung, die für den ursprünglichen ESP32 nicht.",
        setupTitle: "Nach dem Flashen: WLAN einrichten",
        setupSteps: [
          "Nach dem Start öffnet das Board einen Hotspot namens {c}OIH-Gateway-XXXX{/c}. Verbinde das Telefon damit; die Einrichtungsseite sollte von selbst aufgehen. Sonst {c}http://192.168.4.1/{/c} öffnen.",
          "Wähle das WLAN und gib das Passwort ein. Du kannst auch die Geräteeinrichtung in der App 云亿连 / OpenIoTHub verwenden (AirKiss oder Bluetooth).",
          "Sobald das Board mit dem Router verbunden ist, liegt die Verwaltungsseite unter {c}http://<device IP>:34323/{/c}. Scanne den QR-Code dort mit der App, um dieses Gateway hinzuzufügen.",
        ],
        setupHint:
          "Halte {k}BOOT{/k} zwei Sekunden gedrückt und lass los, um die Einrichtung erneut zu starten. Fünf Sekunden gedrückt halten setzt auf die Werkseinstellungen zurück.",
        otaTitle: "Gerät läuft schon: über das Web aktualisieren",
        otaBody:
          "Ist das Gerät bereits online, brauchst du kein USB-Kabel. Lade in der Tabelle oben das {b}Update-Paket{/b} für den Chip herunter, öffne auf dem Gerät {c}http://<device IP>:34323/ota{/c} und lade die Datei hoch. WLAN und Gateway-Einstellungen bleiben erhalten. Startet die neue Firmware nicht, kehrt das Gerät zur vorherigen Version zurück.",
        esptoolTitle: "Mit esptool flashen",
        esptoolBody:
          "Lade das {b}Komplettabbild{/b} des Chips herunter und schreibe es ab Adresse 0. Es reicht vom Bootloader bis zur App-Partition und überschreibt den Konfigurationsbereich dazwischen, sodass gespeichertes WLAN und die Gateway-Einstellungen gelöscht werden.",
        footerSource: "Quelltext:",
        footerTool: "Flash-Komponente:",
        loadError: "Die Firmware-Liste konnte nicht geladen werden ({reason}). Lade die Seite neu und versuche es erneut.",
        langLabel: "Sprache",
        langAuto: "Systemsprache",
      },
    },
  };

  const order = ["en", "zh", "ja", "es", "de"];

  // 语言标签里取我们支持的那一种。zh-TW、zh-HK 也落到简体中文：没有单独的繁体文案。
  function match(tag) {
    if (!tag) return null;
    const primary = String(tag).toLowerCase().replace(/_/g, "-").split("-")[0];
    return order.indexOf(primary) === -1 ? null : primary;
  }

  function resolve(languages) {
    const list = languages && languages.length ? languages : [];
    for (let i = 0; i < list.length; i++) {
      const hit = match(list[i]);
      if (hit) return hit;
    }
    return "en";
  }

  function renderInline(text) {
    const frag = document.createDocumentFragment();
    const re = /\{(\/?)([bcki])\}/g;
    const stack = [frag];
    let i = 0;
    let found;
    while ((found = re.exec(text))) {
      if (found.index > i) stack[stack.length - 1].append(document.createTextNode(text.slice(i, found.index)));
      i = re.lastIndex;
      if (found[1] === "/") {
        if (stack.length > 1) stack.pop();
      } else {
        const node = document.createElement(TAGS[found[2]]);
        stack[stack.length - 1].append(node);
        stack.push(node);
      }
    }
    if (i < text.length) stack[stack.length - 1].append(document.createTextNode(text.slice(i)));
    return frag;
  }

  window.OIH_I18N = { locales: locales, order: order, match: match, resolve: resolve, renderInline: renderInline };
})();
