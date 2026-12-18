// 刷机页面的文案。三十五种语言：英语、简体中文、繁体中文、日语、韩语、西班牙语、葡萄牙语、
// 法语、德语、意大利语、荷兰语、波兰语、捷克语、斯洛伐克语、匈牙利语、罗马尼亚语、克罗地亚语、
// 瑞典语、丹麦语、书面挪威语、芬兰语、冰岛语、爱沙尼亚语、希腊语、俄语、乌克兰语、保加利亚语、
// 阿拉伯语、印地语、孟加拉语、印尼语、马来语、越南语、泰语、土耳其语。
// 浏览器语言按 navigator.languages 的顺序匹配（en-GB、is-IS 这类地区变体用对应的语言；
// zh-TW、zh-HK、zh-Hant 用繁体，zh-CN、zh-Hans 用简体；挪威语的 no、nn 用书面挪威语），
// 三十五种都对不上时用英语。
// 阿拉伯语的 dir 是 rtl，页面据此从右向左排。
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
          "Each chip is built for the flash capacities supported by its hardware (4/8/16 MB for ESP32/S2/C3/C6/C61; up to 32 MB for S3/C5; up to 128 MB for P4/S31). 4 MB builds use a single app partition without web OTA (USB flashing only); 8 MB and above support dual-partition web OTA. The ESP32-S3, S31, C3, C6, C61 and C5 builds include Bluetooth provisioning. The original ESP32 and the ESP32-S2 do not. The ESP32-P4 has no radio of its own: Wi-Fi comes from an ESP32-C6 coprocessor, and that build has no Bluetooth.",
        flashLabel: "Flash size",
        flashHint:
          "{flash}: {slot} dual OTA partition ({count} supported chips). Supports web OTA updates.",
        flashHintNoOta:
          "4 MB uses a single {slot} app partition for maximum firmware space; web OTA is disabled (USB / Web Serial flashing only).",
        flashHintStorage:
          "{flash}: {slot} dual OTA + {storage} MB storage partition ({count} supported chips). Supports web OTA updates.",
        otaDisabledCell: "USB flash only (no OTA)",
        flashLoading: "Loading {flash} firmware…",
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
        chipsNote: "各芯片按实际硬件支持提供对应 Flash 容量固件（ESP32 / S2 / C3 / C6 / C61 支持 4/8/16 MB；S3 / C5 支持至 32 MB；P4 / S31 支持至 128 MB）。4 MB 版本采用单分区且不支持网页 OTA（仅支持 USB / 网页串口线刷）；8 MB 及以上支持双分区网页 OTA。ESP32-S3 / S31 / C3 / C6 / C61 / C5 带蓝牙配网，初代 ESP32 和 ESP32-S2 没有；ESP32-P4 的 Wi-Fi 由 ESP32-C6 协处理器提供，不带蓝牙。",
        flashLabel: "Flash 容量",
        flashHint: "{flash}：双 OTA 分区（{slot}，支持 {count} 款芯片），支持网页 OTA 升级。",
        flashHintNoOta: "4 MB 采用单分区（{slot}）以留出最大固件空间，不支持网页 OTA，仅支持 USB / 网页串口线刷。",
        flashHintStorage: "{flash}：双 OTA 分区（{slot}）+ {storage} MB 数据分区（支持 {count} 款芯片），支持网页 OTA 升级。",
        otaDisabledCell: "仅支持线刷（无 OTA）",
        flashLoading: "正在切换 {flash} 固件…",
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
          "各チップのハードウェア対応に応じて Flash 容量別ビルドを提供しています（ESP32/S2/C3/C6/C61 は 4/8/16 MB、S3/C5 は最大 32 MB、P4/S31 は最大 128 MB）。4 MB 版は単一パーティションのため Web OTA 非対応（USB 書き込み専用）、8 MB 以上はデュアル OTA 対応です。ESP32-S3 / S31 / C3 / C6 / C61 / C5 には Bluetooth での初期設定が含まれ、初代 ESP32 と ESP32-S2 にはありません。ESP32-P4 自体に無線はなく、Wi-Fi は ESP32-C6 コプロセッサが提供し、このビルドに Bluetooth はありません。",
        flashLabel: "Flash 容量",
        flashHint: "{flash}：デュアル OTA（{slot}、対応チップ {count} 種）。Web OTA 更新に対応。",
        flashHintNoOta: "4 MB は単一パーティション（{slot}）で最大容量を確保します。Web OTA 非対応（USB / Web Serial 書き込み専用）。",
        flashHintStorage: "{flash}：デュアル OTA（{slot}）+ {storage} MB ストレージ領域（対応チップ {count} 種）。",
        otaDisabledCell: "USB 書き込み専用（OTA 非対応）",
        flashLoading: "{flash} ファームウェアを読み込み中…",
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
          "El firmware está compilado para 4 MB de Flash. Las compilaciones de ESP32-S3, S31, C3, C6, C61 y C5 incluyen el aprovisionamiento por Bluetooth; las del ESP32 original y del ESP32-S2, no. El ESP32-P4 no tiene radio propia: el Wi-Fi lo aporta un coprocesador ESP32-C6 y esa compilación no tiene Bluetooth.",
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
          "Die Firmware ist für 4 MB Flash gebaut. Die Varianten für ESP32-S3, S31, C3, C6, C61 und C5 enthalten die Bluetooth-Einrichtung, die für den ursprünglichen ESP32 und den ESP32-S2 nicht. Der ESP32-P4 hat kein eigenes Funkteil: WLAN kommt von einem ESP32-C6-Koprozessor, und diese Variante hat kein Bluetooth.",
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
    "zh-Hant": {
      name: "繁體中文",
      htmlLang: "zh-Hant",
      messages: {
        docTitle: "OpenIoTHub 閘道韌體 · 用瀏覽器燒錄 ESP32",
        docDescription: "在瀏覽器裡把 OpenIoTHub 閘道韌體（gateway-c）燒錄到 ESP32 開發板，不必安裝任何工具。",
        title: "OpenIoTHub 閘道韌體",
        lead: "把 ESP32 開發板變成 OpenIoTHub（云亿连）內網穿透閘道。用 USB 線接到電腦，直接在這個頁面燒錄，不必安裝工具。",
        metaLoading: "正在讀取韌體資訊…",
        metaVersion: "韌體版本 {version}",
        metaBuilt: "建置於 {when}",
        metaCommit: "提交",
        metaFail: "韌體資訊讀取失敗",
        installTitle: "燒錄韌體",
        installSteps: [
          "用{b}能傳輸資料{/b}的 USB 線把開發板接到電腦。",
          "點下面的按鈕，在彈出的清單裡選取開發板的序列埠。",
          "頁面會辨識晶片型號並選用對應的韌體，依照提示操作，大約一兩分鐘寫完。",
        ],
        btnInstall: "連接開發板並燒錄",
        unsupported:
          "這個瀏覽器不支援網頁序列埠。請在電腦上用新版 Chrome 或 Edge 開啟本頁，或下載下面的韌體檔案用 esptool 燒錄。",
        notAllowed: "網頁序列埠只能在 HTTPS 頁面或 localhost 上使用。",
        notes: [
          "燒錄對話框是英文的。{i}Erase device{/i} 表示先清除整片 Flash：新板子或想清掉已儲存的 Wi-Fi 和閘道設定時勾選；只想更新並保留設定就不要勾。",
          "清單裡看不到序列埠時，先裝好板上 USB 轉序列埠晶片（CP210x、CH34x）的驅動程式。",
          "連不上時，按住板上的 {k}BOOT{/k} 鍵再按一下 {k}RESET{/k}（或重新插線），讓晶片進入下載模式後重試。寫完之後按一下 {k}RESET{/k}。",
        ],
        chipsTitle: "支援的晶片與韌體下載",
        colChip: "晶片",
        colApp: "更新套件（網頁 OTA 用）",
        colFactory: "完整映像（esptool 用）",
        chipsLoading: "正在讀取…",
        chipsNote: "各晶片依實際硬體支援提供對應 Flash 容量韌體（ESP32 / S2 / C3 / C6 / C61 支援 4/8/16 MB；S3 / C5 支援至 32 MB；P4 / S31 支援至 128 MB）。4 MB 版本採用單分割區且不支援網頁 OTA（僅支援 USB / 網頁序列埠線刷）；8 MB 以上支援雙分割區網頁 OTA。ESP32-S3 / S31 / C3 / C6 / C61 / C5 含藍牙配網，初代 ESP32 和 ESP32-S2 沒有；ESP32-P4 的 Wi-Fi 由 ESP32-C6 協同處理器提供，不含藍牙。",
        flashLabel: "Flash 容量",
        flashHint: "{flash}：雙 OTA 分割區（{slot}，支援 {count} 款晶片），支援網頁 OTA 更新。",
        flashHintNoOta: "4 MB 採用單分割區（{slot}）以保留最大韌體空間，不支援網頁 OTA，僅支援 USB / 網頁序列埠線刷。",
        flashHintStorage: "{flash}：雙 OTA 分割區（{slot}）+ {storage} MB 資料分割區（支援 {count} 款晶片），支援網頁 OTA 更新。",
        otaDisabledCell: "僅支援線刷（無 OTA）",
        flashLoading: "正在切換 {flash} 韌體…",
        setupTitle: "燒錄之後：配網",
        setupSteps: [
          "開發板啟動後會開啟名為 {c}OIH-Gateway-XXXX{/c} 的熱點。手機連上它，配網頁面會自動跳出；沒跳出就開啟 {c}http://192.168.4.1/{/c}。",
          "選擇要加入的 Wi-Fi 並填寫密碼。也可以用云亿连 / OpenIoTHub App 裡的「裝置配網」（AirKiss、藍牙）。",
          "連上路由器之後，管理頁在 {c}http://<device IP>:34323/{/c}，用 App 掃描頁面上的 QR code 就能新增這個閘道。",
        ],
        setupHint: "按住 {k}BOOT{/k} 鍵 2 秒放開會重新進入配網，按住 5 秒恢復原廠設定。",
        otaTitle: "已經在運作的裝置：網頁 OTA 更新",
        otaBody:
          "裝置已經連上網路時不必接 USB 線：在上表下載對應晶片的{b}更新套件{/b}，開啟裝置管理頁的 {c}http://<device IP>:34323/ota{/c}，選取這個檔案上傳即可。Wi-Fi 和閘道設定都會保留；新韌體啟動失敗會自動回到更新前的版本。",
        esptoolTitle: "用 esptool 燒錄",
        esptoolBody:
          "下載對應晶片的{b}完整映像{/b}，從位址 0 寫入。它從開機程式一直寫到應用程式分割區，中間的設定區也會被覆蓋：已儲存的 Wi-Fi 和閘道設定會被清掉。",
        footerSource: "原始碼：",
        footerTool: "燒錄元件：",
        loadError: "沒有讀到韌體清單（{reason}）。請稍後重新整理再試。",
        langLabel: "語言",
        langAuto: "跟隨系統",
      },
    },
    ko: {
      name: "한국어",
      htmlLang: "ko",
      messages: {
        docTitle: "OpenIoTHub 게이트웨이 펌웨어 · 브라우저에서 ESP32 굽기",
        docDescription:
          "브라우저에서 OpenIoTHub 게이트웨이 펌웨어(gateway-c)를 ESP32 보드에 굽습니다. 따로 설치할 도구는 없습니다.",
        title: "OpenIoTHub 게이트웨이 펌웨어",
        lead:
          "ESP32 보드를 로컬 네트워크의 기기에 외부에서 닿는 OpenIoTHub(云亿连) 게이트웨이로 만듭니다. USB로 컴퓨터에 연결하고 이 페이지에서 바로 굽습니다. 설치할 것은 없습니다.",
        metaLoading: "펌웨어 정보를 읽는 중…",
        metaVersion: "펌웨어 {version}",
        metaBuilt: "빌드 {when}",
        metaCommit: "커밋",
        metaFail: "펌웨어 정보를 읽지 못했습니다",
        installTitle: "펌웨어 굽기",
        installSteps: [
          "{b}데이터를 전송할 수 있는{/b} USB 케이블로 보드를 컴퓨터에 연결합니다.",
          "아래 버튼을 누르고 목록에서 보드의 시리얼 포트를 선택합니다.",
          "페이지가 칩을 알아내고 맞는 펌웨어를 고릅니다. 안내를 따르면 되며, 쓰는 데 1~2분 정도 걸립니다.",
        ],
        btnInstall: "연결하고 굽기",
        unsupported:
          "이 브라우저는 웹 시리얼을 지원하지 않습니다. 컴퓨터의 최신 Chrome 또는 Edge로 이 페이지를 열거나, 아래 펌웨어 파일을 받아 esptool로 굽으세요.",
        notAllowed: "웹 시리얼은 HTTPS 페이지와 localhost에서만 사용할 수 있습니다.",
        notes: [
          "굽기 대화상자는 영어입니다. {i}Erase device{/i}는 Flash 전체를 지웁니다. 새 보드이거나 저장된 Wi-Fi와 게이트웨이 설정을 지울 때 선택하세요. 설정은 남기고 업데이트만 하려면 선택하지 마세요.",
          "목록에 포트가 없으면 보드의 USB-시리얼 칩(CP210x, CH34x) 드라이버를 먼저 설치하세요.",
          "연결되지 않으면 {k}BOOT{/k}을 누른 채 {k}RESET{/k}을 한 번 누르거나 케이블을 다시 꽂아 칩을 다운로드 모드로 넣은 뒤 다시 시도하세요. 쓰기가 끝나면 {k}RESET{/k}을 한 번 누르세요.",
        ],
        chipsTitle: "지원 칩과 다운로드",
        colChip: "칩",
        colApp: "업데이트 패키지 (웹 OTA)",
        colFactory: "전체 이미지 (esptool)",
        chipsLoading: "읽는 중…",
        chipsNote:
          "각 칩의 실제 하드웨어 지원에 맞춰 Flash 용량별 펌웨어를 제공합니다(ESP32/S2/C3/C6/C61: 4/8/16 MB, S3/C5: 최대 32 MB, P4/S31: 최대 128 MB). 4 MB 버전은 단일 파티션으로 웹 OTA를 지원하지 않으며(USB 플래시 전용), 8 MB 이상은 듀얼 OTA를 지원합니다. ESP32-S3 / S31 / C3 / C6 / C61 / C5에는 블루투스 프로비저닝이 들어 있고, 초기의 ESP32와 ESP32-S2에는 없습니다. ESP32-P4에는 자체 무선이 없고 Wi-Fi는 ESP32-C6 코프로세서가 제공하며, 이 빌드에는 블루투스가 없습니다.",
        flashLabel: "Flash 용량",
        flashHint: "{flash}: 듀얼 OTA({slot}, 지원 칩 {count}종). 웹 OTA 업데이트 지원.",
        flashHintNoOta: "4 MB는 단일 파티션({slot})으로 최대 펌웨어 공간을 확보합니다. 웹 OTA 미지원(USB / 웹 시리얼 전용).",
        flashHintStorage: "{flash}: 듀얼 OTA({slot}) + {storage} MB 저장 파티션(지원 칩 {count}종).",
        otaDisabledCell: "USB 플래시 전용(OTA 미지원)",
        flashLoading: "{flash} 펌웨어 불러오는 중…",
        setupTitle: "굽은 다음: Wi-Fi 설정",
        setupSteps: [
          "보드가 켜지면 {c}OIH-Gateway-XXXX{/c}라는 핫스팟이 열립니다. 휴대폰으로 연결하면 설정 페이지가 저절로 열립니다. 열리지 않으면 {c}http://192.168.4.1/{/c}을 여세요.",
          "연결할 Wi-Fi를 고르고 비밀번호를 입력합니다. 云亿连 / OpenIoTHub 앱의 장치 설정(AirKiss, 블루투스)도 사용할 수 있습니다.",
          "라우터에 연결되면 관리 페이지는 {c}http://<device IP>:34323/{/c}입니다. 그 페이지의 QR 코드를 앱으로 스캔하면 이 게이트웨이를 추가할 수 있습니다.",
        ],
        setupHint: "{k}BOOT{/k}을 2초 누르고 떼면 다시 설정 모드로 들어갑니다. 5초 누르면 공장 초기화됩니다.",
        otaTitle: "이미 동작 중인 장치: 웹으로 업데이트",
        otaBody:
          "장치가 이미 인터넷에 연결되어 있으면 USB 케이블이 필요 없습니다. 위 표에서 그 칩의 {b}업데이트 패키지{/b}를 받아 장치의 {c}http://<device IP>:34323/ota{/c}를 열고 파일을 올리세요. Wi-Fi와 게이트웨이 설정은 그대로 남습니다. 새 펌웨어가 시작에 실패하면 장치는 이전 버전으로 돌아갑니다.",
        esptoolTitle: "esptool로 굽기",
        esptoolBody:
          "그 칩의 {b}전체 이미지{/b}를 받아 주소 0부터 씁니다. 부트로더부터 앱 파티션까지 쓰므로 그 사이의 설정 영역도 덮어써지고, 저장된 Wi-Fi와 게이트웨이 설정은 지워집니다.",
        footerSource: "소스:",
        footerTool: "굽기 구성 요소:",
        loadError: "펌웨어 목록을 읽지 못했습니다({reason}). 페이지를 새로고침한 뒤 다시 시도하세요.",
        langLabel: "언어",
        langAuto: "시스템 언어",
      },
    },
    fr: {
      name: "Français",
      htmlLang: "fr",
      messages: {
        docTitle: "Firmware de la passerelle OpenIoTHub · flasher un ESP32 dans le navigateur",
        docDescription:
          "Flashe le firmware de la passerelle OpenIoTHub (gateway-c) sur une carte ESP32 depuis le navigateur. Rien à installer.",
        title: "Firmware de la passerelle OpenIoTHub",
        lead:
          "Transforme une carte ESP32 en passerelle OpenIoTHub (云亿连) pour atteindre les appareils de ton réseau local. Branche-la en USB à un ordinateur et flashe-la depuis cette page. Rien à installer.",
        metaLoading: "Chargement des informations du firmware…",
        metaVersion: "Firmware {version}",
        metaBuilt: "compilé le {when}",
        metaCommit: "commit",
        metaFail: "Impossible de charger les informations du firmware",
        installTitle: "Flasher le firmware",
        installSteps: [
          "Relie la carte à l'ordinateur avec un câble USB qui {b}transporte des données{/b}.",
          "Clique sur le bouton ci-dessous et choisis le port série de la carte dans la liste.",
          "La page reconnaît la puce et sélectionne le firmware correspondant. Suis les indications ; l'écriture prend une ou deux minutes.",
        ],
        btnInstall: "Connecter et flasher",
        unsupported:
          "Ce navigateur ne prend pas en charge le port série web. Ouvre cette page sur un ordinateur avec une version récente de Chrome ou Edge, ou télécharge un firmware ci-dessous et flashe-le avec esptool.",
        notAllowed: "Le port série web ne fonctionne que sur les pages HTTPS et sur localhost.",
        notes: [
          "La fenêtre de flash est en anglais. {i}Erase device{/i} efface toute la Flash : coche-la pour une carte neuve, ou pour effacer le Wi-Fi et la configuration de la passerelle enregistrés. Laisse-la décochée pour mettre à jour en gardant ces réglages.",
          "Si le port n'apparaît pas, installe le pilote de la puce USB-série de la carte (CP210x ou CH34x).",
          "Si la connexion échoue, maintiens {k}BOOT{/k} et appuie sur {k}RESET{/k} (ou rebranche le câble) pour passer en mode téléchargement, puis réessaie. Appuie sur {k}RESET{/k} une fois l'écriture terminée.",
        ],
        chipsTitle: "Puces prises en charge et téléchargements",
        colChip: "Puce",
        colApp: "Paquet de mise à jour (OTA web)",
        colFactory: "Image complète (esptool)",
        chipsLoading: "Chargement…",
        chipsNote:
          "Le firmware est compilé pour 4 Mo de Flash. Les versions ESP32-S3, S31, C3, C6, C61 et C5 incluent l'appairage Bluetooth ; celles de l'ESP32 d'origine et de l'ESP32-S2, non. L'ESP32-P4 n'a pas de radio propre : le Wi-Fi vient d'un coprocesseur ESP32-C6, et cette version n'a pas de Bluetooth.",
        setupTitle: "Après le flash : rejoindre le Wi-Fi",
        setupSteps: [
          "Au démarrage, la carte ouvre un point d'accès nommé {c}OIH-Gateway-XXXX{/c}. Connecte-toi avec un téléphone et la page de configuration devrait s'ouvrir seule. Sinon, ouvre {c}http://192.168.4.1/{/c}.",
          "Choisis le réseau Wi-Fi et saisis son mot de passe. Tu peux aussi utiliser la configuration d'appareil dans l'application 云亿连 / OpenIoTHub (AirKiss ou Bluetooth).",
          "Une fois la carte sur le routeur, sa page d'administration est sur {c}http://<device IP>:34323/{/c}. Scanne le QR code de cette page avec l'application pour ajouter cette passerelle.",
        ],
        setupHint:
          "Maintiens {k}BOOT{/k} deux secondes puis relâche pour revenir à la configuration. Maintiens-le cinq secondes pour rétablir les réglages d'usine.",
        otaTitle: "Déjà en service : mettre à jour par le web",
        otaBody:
          "Si l'appareil est déjà en ligne, le câble USB n'est pas nécessaire. Télécharge le {b}paquet de mise à jour{/b} de sa puce dans le tableau ci-dessus, ouvre {c}http://<device IP>:34323/ota{/c} sur l'appareil et envoie le fichier. Le Wi-Fi et la configuration de la passerelle sont conservés. Si le nouveau firmware ne démarre pas, l'appareil revient à la version précédente.",
        esptoolTitle: "Flasher avec esptool",
        esptoolBody:
          "Télécharge l'{b}image complète{/b} de la puce et écris-la à l'adresse 0. Elle va du bootloader à la partition de l'application et écrase la zone de configuration qui se trouve entre les deux : le Wi-Fi et la configuration de la passerelle enregistrés sont effacés.",
        footerSource: "Code source :",
        footerTool: "Composant de flash :",
        loadError: "Impossible de lire la liste des firmwares ({reason}). Actualise la page et réessaie.",
        langLabel: "Langue",
        langAuto: "Langue du système",
      },
    },
    pt: {
      name: "Português",
      htmlLang: "pt-BR",
      messages: {
        docTitle: "Firmware do gateway OpenIoTHub · gravar um ESP32 no navegador",
        docDescription:
          "Grave o firmware do gateway OpenIoTHub (gateway-c) numa placa ESP32 pelo navegador. Não há nada para instalar.",
        title: "Firmware do gateway OpenIoTHub",
        lead:
          "Transforme uma placa ESP32 num gateway OpenIoTHub (云亿连) para alcançar os aparelhos da sua rede local. Ligue-a por USB a um computador e grave o firmware nesta página. Não há nada para instalar.",
        metaLoading: "Carregando as informações do firmware…",
        metaVersion: "Firmware {version}",
        metaBuilt: "compilado em {when}",
        metaCommit: "commit",
        metaFail: "Não foi possível carregar as informações do firmware",
        installTitle: "Gravar o firmware",
        installSteps: [
          "Ligue a placa ao computador com um cabo USB que {b}transmita dados{/b}.",
          "Clique no botão abaixo e escolha a porta serial da placa na lista.",
          "A página reconhece o chip e seleciona o firmware correspondente. Siga as instruções; a gravação leva um ou dois minutos.",
        ],
        btnInstall: "Conectar e gravar",
        unsupported:
          "Este navegador não oferece a porta serial da web. Abra esta página num computador com uma versão recente do Chrome ou do Edge, ou baixe um firmware abaixo e grave-o com o esptool.",
        notAllowed: "A porta serial da web só funciona em páginas HTTPS e em localhost.",
        notes: [
          "A janela de gravação está em inglês. {i}Erase device{/i} apaga toda a Flash: marque numa placa nova ou quando quiser limpar o Wi-Fi e a configuração do gateway salvos. Deixe desmarcado para atualizar e manter essas configurações.",
          "Se a porta não aparecer, instale o driver do chip USB-serial da placa (CP210x ou CH34x).",
          "Se não conectar, segure {k}BOOT{/k} e toque em {k}RESET{/k} (ou reconecte o cabo) para entrar no modo de download e tente de novo. Pressione {k}RESET{/k} quando a gravação terminar.",
        ],
        chipsTitle: "Chips compatíveis e downloads",
        colChip: "Chip",
        colApp: "Pacote de atualização (OTA pela web)",
        colFactory: "Imagem completa (esptool)",
        chipsLoading: "Carregando…",
        chipsNote:
          "O firmware é compilado para 4 MB de Flash. As versões ESP32-S3, S31, C3, C6, C61 e C5 incluem a configuração por Bluetooth; as do ESP32 original e do ESP32-S2, não. O ESP32-P4 não tem rádio próprio: o Wi-Fi vem de um coprocessador ESP32-C6, e essa versão não tem Bluetooth.",
        setupTitle: "Depois de gravar: entrar no Wi-Fi",
        setupSteps: [
          "Ao ligar, a placa abre um ponto de acesso chamado {c}OIH-Gateway-XXXX{/c}. Conecte o celular a ele e a página de configuração deve abrir sozinha. Se não abrir, acesse {c}http://192.168.4.1/{/c}.",
          "Escolha a rede Wi-Fi e digite a senha. Você também pode usar a configuração de dispositivo no app 云亿连 / OpenIoTHub (AirKiss ou Bluetooth).",
          "Quando a placa estiver no roteador, a página de administração fica em {c}http://<device IP>:34323/{/c}. Escaneie o QR code dessa página com o app para adicionar este gateway.",
        ],
        setupHint: "Segure {k}BOOT{/k} por 2 segundos e solte para entrar de novo na configuração. Segure por 5 segundos para restaurar de fábrica.",
        otaTitle: "Já em funcionamento: atualizar pela web",
        otaBody:
          "Se o dispositivo já estiver online, o cabo USB não é necessário. Baixe na tabela acima o {b}pacote de atualização{/b} do chip dele, abra {c}http://<device IP>:34323/ota{/c} no dispositivo e envie o arquivo. O Wi-Fi e a configuração do gateway são mantidos. Se o firmware novo não iniciar, o dispositivo volta sozinho à versão anterior.",
        esptoolTitle: "Gravar com o esptool",
        esptoolBody:
          "Baixe a {b}imagem completa{/b} do chip e grave-a no endereço 0. Ela vai do bootloader até a partição do aplicativo e sobrescreve a área de configuração que fica no meio, então o Wi-Fi e a configuração do gateway salvos são apagados.",
        footerSource: "Código:",
        footerTool: "Componente de gravação:",
        loadError: "Não foi possível ler a lista de firmware ({reason}). Atualize a página e tente de novo.",
        langLabel: "Idioma",
        langAuto: "Idioma do sistema",
      },
    },
    ru: {
      name: "Русский",
      htmlLang: "ru",
      messages: {
        docTitle: "Прошивка шлюза OpenIoTHub · записать ESP32 в браузере",
        docDescription:
          "Запишите прошивку шлюза OpenIoTHub (gateway-c) на плату ESP32 в браузере. Ничего устанавливать не нужно.",
        title: "Прошивка шлюза OpenIoTHub",
        lead:
          "Превратите плату ESP32 в шлюз OpenIoTHub (云亿连), через который можно достучаться до устройств в локальной сети. Подключите её по USB к компьютеру и запишите прошивку на этой странице. Ничего устанавливать не нужно.",
        metaLoading: "Загрузка сведений о прошивке…",
        metaVersion: "Прошивка {version}",
        metaBuilt: "сборка {when}",
        metaCommit: "коммит",
        metaFail: "Не удалось загрузить сведения о прошивке",
        installTitle: "Записать прошивку",
        installSteps: [
          "Подключите плату к компьютеру кабелем USB, который {b}передаёт данные{/b}.",
          "Нажмите кнопку ниже и выберите последовательный порт платы в списке.",
          "Страница определит чип и подберёт прошивку. Следуйте подсказкам; запись занимает одну-две минуты.",
        ],
        btnInstall: "Подключить и записать",
        unsupported:
          "Этот браузер не поддерживает Web Serial. Откройте страницу на компьютере в свежей версии Chrome или Edge либо скачайте прошивку ниже и запишите её через esptool.",
        notAllowed: "Web Serial работает только на страницах HTTPS и на localhost.",
        notes: [
          "Окно записи на английском. {i}Erase device{/i} стирает всю Flash: отметьте его на новой плате или если нужно удалить сохранённые Wi-Fi и настройки шлюза. Не отмечайте, если хотите обновиться и сохранить настройки.",
          "Если порта нет в списке, установите драйвер USB-UART чипа платы (CP210x или CH34x).",
          "Если соединение не устанавливается, удерживайте {k}BOOT{/k} и нажмите {k}RESET{/k} (или переподключите кабель), чтобы чип вошёл в режим загрузки, и повторите попытку. После записи нажмите {k}RESET{/k}.",
        ],
        chipsTitle: "Поддерживаемые чипы и загрузки",
        colChip: "Чип",
        colApp: "Пакет обновления (веб-OTA)",
        colFactory: "Полный образ (esptool)",
        chipsLoading: "Загрузка…",
        chipsNote:
          "Прошивка собрана под Flash на 4 МБ. Сборки ESP32-S3, S31, C3, C6, C61 и C5 включают настройку по Bluetooth, сборки исходного ESP32 и ESP32-S2 — нет. У ESP32-P4 нет своего радио: Wi-Fi даёт сопроцессор ESP32-C6, и в этой сборке нет Bluetooth.",
        setupTitle: "После записи: подключение к Wi-Fi",
        setupSteps: [
          "При запуске плата открывает точку доступа {c}OIH-Gateway-XXXX{/c}. Подключитесь к ней с телефона — страница настройки должна открыться сама. Если нет, откройте {c}http://192.168.4.1/{/c}.",
          "Выберите сеть Wi-Fi и введите пароль. Можно также использовать настройку устройства в приложении 云亿连 / OpenIoTHub (AirKiss или Bluetooth).",
          "Когда плата подключится к роутеру, страница управления будет по адресу {c}http://<device IP>:34323/{/c}. Отсканируйте QR-код на ней приложением, чтобы добавить этот шлюз.",
        ],
        setupHint:
          "Удерживайте {k}BOOT{/k} 2 секунды и отпустите, чтобы снова войти в настройку. Удерживайте 5 секунд для сброса к заводским настройкам.",
        otaTitle: "Устройство уже работает: обновить через веб",
        otaBody:
          "Если устройство уже в сети, кабель USB не нужен. Скачайте в таблице выше {b}пакет обновления{/b} для его чипа, откройте на устройстве {c}http://<device IP>:34323/ota{/c} и загрузите файл. Wi-Fi и настройки шлюза сохранятся. Если новая прошивка не запустится, устройство вернётся к предыдущей версии.",
        esptoolTitle: "Запись через esptool",
        esptoolBody:
          "Скачайте {b}полный образ{/b} для чипа и запишите его с адреса 0. Он занимает область от загрузчика до раздела приложения и затирает настройки между ними, поэтому сохранённые Wi-Fi и настройки шлюза будут удалены.",
        footerSource: "Исходный код:",
        footerTool: "Компонент записи:",
        loadError: "Не удалось прочитать список прошивок ({reason}). Обновите страницу и попробуйте снова.",
        langLabel: "Язык",
        langAuto: "Язык системы",
      },
    },
    ar: {
      name: "العربية",
      htmlLang: "ar",
      dir: "rtl",
      messages: {
        docTitle: "البرنامج الثابت لبوابة OpenIoTHub · تثبيت ESP32 من المتصفح",
        docDescription:
          "ثبّت البرنامج الثابت لبوابة OpenIoTHub‏ (gateway-c) على لوحة ESP32 من المتصفح. لا حاجة لتثبيت أي أداة.",
        title: "البرنامج الثابت لبوابة OpenIoTHub",
        lead:
          "حوّل لوحة ESP32 إلى بوابة OpenIoTHub‏ (云亿连) تصل إلى الأجهزة في شبكتك المحلية. صِلها بالحاسوب عبر USB وثبّت البرنامج من هذه الصفحة. لا حاجة لتثبيت أي أداة.",
        metaLoading: "جارٍ تحميل معلومات البرنامج الثابت…",
        metaVersion: "البرنامج الثابت {version}",
        metaBuilt: "بُني في {when}",
        metaCommit: "الإيداع",
        metaFail: "تعذر تحميل معلومات البرنامج الثابت",
        installTitle: "تثبيت البرنامج الثابت",
        installSteps: [
          "صِل اللوحة بالحاسوب بكبل USB {b}ينقل البيانات{/b}.",
          "انقر الزر أدناه واختر المنفذ التسلسلي للوحة من القائمة.",
          "تتعرّف الصفحة على الشريحة وتختار البرنامج المناسب. اتبع التعليمات؛ تستغرق الكتابة دقيقة أو دقيقتين.",
        ],
        btnInstall: "توصيل وتثبيت",
        unsupported:
          "هذا المتصفح لا يدعم المنفذ التسلسلي في الويب. افتح الصفحة على حاسوب بإصدار حديث من Chrome أو Edge، أو نزّل ملف البرنامج أدناه وثبّته باستخدام esptool.",
        notAllowed: "المنفذ التسلسلي في الويب يعمل فقط على صفحات HTTPS وعلى localhost.",
        notes: [
          "مربع التثبيت بالإنجليزية. {i}Erase device{/i} يمسح ذاكرة Flash كلها: فعّله للوحة جديدة، أو عندما تريد حذف شبكة Wi-Fi وإعدادات البوابة المحفوظة. اتركه دون تحديد للتحديث مع الإبقاء على الإعدادات.",
          "إذا لم يظهر المنفذ في القائمة، ثبّت تعريف شريحة USB إلى تسلسلي في اللوحة (CP210x أو CH34x).",
          "إذا لم يتم الاتصال، استمر في الضغط على {k}BOOT{/k} وانقر {k}RESET{/k} (أو أعد توصيل الكبل) لدخول وضع التنزيل، ثم أعد المحاولة. اضغط {k}RESET{/k} بعد انتهاء الكتابة.",
        ],
        chipsTitle: "الشريحات المدعومة والتنزيلات",
        colChip: "الشريحة",
        colApp: "حزمة التحديث (OTA عبر الويب)",
        colFactory: "الصورة الكاملة (esptool)",
        chipsLoading: "جارٍ التحميل…",
        chipsNote:
          "البرنامج مبني لذاكرة Flash بحجم 4 ميغابايت. إصدارات ESP32-S3 وS31 وC3 وC6 وC61 وC5 تتضمن التهيئة عبر Bluetooth، أما ESP32 الأصلي وESP32-S2 فلا. ESP32-P4 بلا راديو خاص: تأتي Wi-Fi من معالج مساعد ESP32-C6، وهذا الإصدار بلا Bluetooth.",
        setupTitle: "بعد التثبيت: الاتصال بشبكة Wi-Fi",
        setupSteps: [
          "عند التشغيل تفتح اللوحة نقطة اتصال باسم {c}OIH-Gateway-XXXX{/c}. اتصل بها من الهاتف ويُفترض أن تُفتح صفحة الإعداد وحدها. إن لم تُفتح، افتح {c}http://192.168.4.1/{/c}.",
          "اختر شبكة Wi-Fi وأدخل كلمة المرور. يمكنك أيضًا استخدام تهيئة الجهاز في تطبيق 云亿连 / OpenIoTHub‏ (AirKiss أو Bluetooth).",
          "بعد اتصال اللوحة بالموجّه، صفحة الإدارة على {c}http://<device IP>:34323/{/c}. امسح رمز QR فيها بالتطبيق لإضافة هذه البوابة.",
        ],
        setupHint: "استمر في الضغط على {k}BOOT{/k} لثانيتين ثم ارفع إصبعك للعودة إلى الإعداد. استمر خمس ثوانٍ لاستعادة ضبط المصنع.",
        otaTitle: "الجهاز يعمل بالفعل: التحديث عبر الويب",
        otaBody:
          "إذا كان الجهاز متصلًا بالشبكة فلا حاجة لكبل USB. نزّل {b}حزمة التحديث{/b} لشريحته من الجدول أعلاه، وافتح {c}http://<device IP>:34323/ota{/c} على الجهاز وارفع الملف. تبقى شبكة Wi-Fi وإعدادات البوابة. إذا فشل البرنامج الجديد في الإقلاع، يعود الجهاز إلى الإصدار السابق.",
        esptoolTitle: "التثبيت باستخدام esptool",
        esptoolBody:
          "نزّل {b}الصورة الكاملة{/b} للشريحة واكتبها عند العنوان 0. تمتد من محمّل الإقلاع حتى قسم التطبيق وتكتب فوق منطقة الإعدادات بينهما، فتُمسح شبكة Wi-Fi وإعدادات البوابة المحفوظة.",
        footerSource: "المصدر:",
        footerTool: "مكوّن التثبيت:",
        loadError: "تعذر تحميل قائمة البرامج ({reason}). أعِد تحميل الصفحة وحاول مرة أخرى.",
        langLabel: "اللغة",
        langAuto: "لغة النظام",
      },
    },
    hi: {
      name: "हिन्दी",
      htmlLang: "hi",
      messages: {
        docTitle: "OpenIoTHub गेटवे फ़र्मवेयर · ब्राउज़र में ESP32 फ़्लैश करें",
        docDescription:
          "ब्राउज़र में OpenIoTHub गेटवे फ़र्मवेयर (gateway-c) को ESP32 बोर्ड पर फ़्लैश करें। कुछ भी इंस्टॉल नहीं करना।",
        title: "OpenIoTHub गेटवे फ़र्मवेयर",
        lead:
          "ESP32 बोर्ड को OpenIoTHub (云亿连) गेटवे बनाएँ, जिससे आपके स्थानीय नेटवर्क के डिवाइस तक पहुँचा जा सके। इसे USB से कंप्यूटर से जोड़ें और इस पेज से फ़्लैश करें। कुछ भी इंस्टॉल नहीं करना।",
        metaLoading: "फ़र्मवेयर की जानकारी लोड हो रही है…",
        metaVersion: "फ़र्मवेयर {version}",
        metaBuilt: "बनाया गया {when}",
        metaCommit: "कमिट",
        metaFail: "फ़र्मवेयर की जानकारी लोड नहीं हो सकी",
        installTitle: "फ़र्मवेयर फ़्लैश करें",
        installSteps: [
          "बोर्ड को ऐसे USB केबल से कंप्यूटर से जोड़ें जो {b}डेटा भेज सके{/b}।",
          "नीचे दिए बटन पर क्लिक करें और सूची में बोर्ड का सीरियल पोर्ट चुनें।",
          "पेज चिप पहचानकर सही फ़र्मवेयर चुनता है। निर्देशों का पालन करें; लिखने में एक-दो मिनट लगते हैं।",
        ],
        btnInstall: "जोड़ें और फ़्लैश करें",
        unsupported:
          "यह ब्राउज़र वेब सीरियल पोर्ट नहीं चला सकता। इस पेज को कंप्यूटर पर Chrome या Edge के नए संस्करण में खोलें, या नीचे की फ़र्मवेयर फ़ाइल डाउनलोड करके esptool से फ़्लैश करें।",
        notAllowed: "वेब सीरियल केवल HTTPS पेजों और localhost पर काम करता है।",
        notes: [
          "फ़्लैश करने का संवाद अंग्रेज़ी में है। {i}Erase device{/i} पूरी Flash मिटा देता है: नए बोर्ड पर चुनें, या जब सहेजा Wi-Fi और गेटवे सेटिंग हटानी हो। केवल अपडेट करके सेटिंग रखनी हो तो इसे न चुनें।",
          "यदि सूची में पोर्ट न दिखे, तो बोर्ड की USB-सीरियल चिप (CP210x या CH34x) का ड्राइवर इंस्टॉल करें।",
          "यदि कनेक्शन न बने, तो {k}BOOT{/k} दबाए रखें और {k}RESET{/k} दबाएँ (या केबल फिर लगाएँ) ताकि चिप डाउनलोड मोड में जाए, फिर दोबारा कोशिश करें। लिखना पूरा होने पर {k}RESET{/k} दबाएँ।",
        ],
        chipsTitle: "समर्थित चिप और डाउनलोड",
        colChip: "चिप",
        colApp: "अपडेट पैकेज (वेब OTA)",
        colFactory: "पूरी इमेज (esptool)",
        chipsLoading: "लोड हो रहा है…",
        chipsNote:
          "फ़र्मवेयर 4 MB Flash के लिए बना है। ESP32-S3, S31, C3, C6, C61 और C5 वाले बिल्ड में Bluetooth सेटिंग है; मूल ESP32 और ESP32-S2 वाले में नहीं। ESP32-P4 का अपना रेडियो नहीं है: Wi-Fi ESP32-C6 कोप्रोसेसर से आता है, और इस बिल्ड में Bluetooth नहीं है।",
        setupTitle: "फ़्लैश के बाद: Wi-Fi से जुड़ें",
        setupSteps: [
          "चालू होने पर बोर्ड {c}OIH-Gateway-XXXX{/c} नाम का हॉटस्पॉट खोलता है। फ़ोन से जुड़ें, सेटअप पेज अपने आप खुल जाना चाहिए। न खुले तो {c}http://192.168.4.1/{/c} खोलें।",
          "Wi-Fi नेटवर्क चुनें और पासवर्ड भरें। 云亿连 / OpenIoTHub ऐप में डिवाइस सेटअप (AirKiss या Bluetooth) भी इस्तेमाल कर सकते हैं।",
          "बोर्ड राउटर से जुड़ने के बाद उसका प्रबंधन पेज {c}http://<device IP>:34323/{/c} पर है। इस गेटवे को जोड़ने के लिए ऐप से उस QR कोड को स्कैन करें।",
        ],
        setupHint: "फिर से सेटअप में जाने के लिए {k}BOOT{/k} को 2 सेकंड दबाकर छोड़ें। फ़ैक्टरी रीसेट के लिए 5 सेकंड दबाए रखें।",
        otaTitle: "पहले से चल रहा है: वेब से अपडेट",
        otaBody:
          "यदि डिवाइस पहले से ऑनलाइन है तो USB केबल की ज़रूरत नहीं। ऊपर की तालिका से उसकी चिप का {b}अपडेट पैकेज{/b} डाउनलोड करें, डिवाइस पर {c}http://<device IP>:34323/ota{/c} खोलें और फ़ाइल अपलोड करें। Wi-Fi और गेटवे सेटिंग बनी रहती हैं। नया फ़र्मवेयर शुरू न हो तो डिवाइस पिछले संस्करण पर लौट जाता है।",
        esptoolTitle: "esptool से फ़्लैश करें",
        esptoolBody:
          "चिप की {b}पूरी इमेज{/b} डाउनलोड करें और पते 0 से लिखें। यह बूटलोडर से ऐप पार्टीशन तक जाती है और बीच का सेटिंग क्षेत्र भी लिख देती है, इसलिए सहेजा Wi-Fi और गेटवे सेटिंग मिट जाते हैं।",
        footerSource: "स्रोत:",
        footerTool: "फ़्लैश घटक:",
        loadError: "फ़र्मवेयर सूची लोड नहीं हो सकी ({reason})। पेज रीफ़्रेश करके फिर कोशिश करें।",
        langLabel: "भाषा",
        langAuto: "सिस्टम की भाषा",
      },
    },
    id: {
      name: "Bahasa Indonesia",
      htmlLang: "id",
      messages: {
        docTitle: "Firmware gateway OpenIoTHub · flash ESP32 di peramban",
        docDescription:
          "Flash firmware gateway OpenIoTHub (gateway-c) ke papan ESP32 dari peramban. Tidak ada yang perlu dipasang.",
        title: "Firmware gateway OpenIoTHub",
        lead:
          "Ubah papan ESP32 menjadi gateway OpenIoTHub (云亿连) yang menjangkau perangkat di jaringan lokal Anda. Hubungkan lewat USB ke komputer dan flash dari halaman ini. Tidak ada yang perlu dipasang.",
        metaLoading: "Memuat informasi firmware…",
        metaVersion: "Firmware {version}",
        metaBuilt: "dibangun {when}",
        metaCommit: "commit",
        metaFail: "Informasi firmware tidak dapat dimuat",
        installTitle: "Flash firmware",
        installSteps: [
          "Hubungkan papan ke komputer dengan kabel USB yang {b}dapat mengirim data{/b}.",
          "Klik tombol di bawah dan pilih port serial papan dari daftar.",
          "Halaman mengenali chip dan memilih firmware yang sesuai. Ikuti petunjuknya; penulisan memakan waktu satu atau dua menit.",
        ],
        btnInstall: "Hubungkan dan flash",
        unsupported:
          "Peramban ini tidak mendukung port serial web. Buka halaman ini di komputer dengan Chrome atau Edge versi terbaru, atau unduh berkas firmware di bawah dan flash dengan esptool.",
        notAllowed: "Port serial web hanya berfungsi di halaman HTTPS dan di localhost.",
        notes: [
          "Jendela flashing berbahasa Inggris. {i}Erase device{/i} menghapus seluruh Flash: centang pada papan baru, atau bila Anda ingin menghapus Wi-Fi dan pengaturan gateway yang tersimpan. Biarkan tidak dicentang untuk memperbarui sambil menyimpan pengaturan.",
          "Jika port tidak muncul, pasang driver chip USB-ke-serial papan (CP210x atau CH34x).",
          "Jika tidak tersambung, tahan {k}BOOT{/k} dan tekan {k}RESET{/k} (atau cabut-pasang kabel) agar chip masuk mode unduh, lalu coba lagi. Tekan {k}RESET{/k} setelah penulisan selesai.",
        ],
        chipsTitle: "Chip yang didukung dan unduhan",
        colChip: "Chip",
        colApp: "Paket pembaruan (OTA web)",
        colFactory: "Citra lengkap (esptool)",
        chipsLoading: "Memuat…",
        chipsNote:
          "Firmware dibuat untuk Flash 4 MB. Build ESP32-S3, S31, C3, C6, C61, dan C5 menyertakan penyediaan lewat Bluetooth; build ESP32 generasi pertama dan ESP32-S2 tidak. ESP32-P4 tidak punya radio sendiri: Wi-Fi datang dari koprosesor ESP32-C6, dan build ini tidak punya Bluetooth.",
        setupTitle: "Setelah flash: sambungkan ke Wi-Fi",
        setupSteps: [
          "Saat menyala, papan membuka hotspot bernama {c}OIH-Gateway-XXXX{/c}. Sambungkan ponsel ke hotspot itu dan halaman pengaturan seharusnya terbuka sendiri. Jika tidak, buka {c}http://192.168.4.1/{/c}.",
          "Pilih jaringan Wi-Fi dan masukkan kata sandinya. Anda juga dapat memakai penyediaan perangkat di aplikasi 云亿连 / OpenIoTHub (AirKiss atau Bluetooth).",
          "Setelah papan tersambung ke router, halaman admin ada di {c}http://<device IP>:34323/{/c}. Pindai kode QR di sana dengan aplikasi untuk menambahkan gateway ini.",
        ],
        setupHint: "Tahan {k}BOOT{/k} selama 2 detik lalu lepas untuk masuk pengaturan lagi. Tahan 5 detik untuk mengembalikan ke setelan pabrik.",
        otaTitle: "Sudah berjalan: perbarui lewat web",
        otaBody:
          "Jika perangkat sudah online, kabel USB tidak diperlukan. Unduh {b}paket pembaruan{/b} untuk chip-nya dari tabel di atas, buka {c}http://<device IP>:34323/ota{/c} pada perangkat, lalu unggah berkas itu. Wi-Fi dan pengaturan gateway tetap ada. Jika firmware baru gagal mulai, perangkat kembali ke versi sebelumnya.",
        esptoolTitle: "Flash dengan esptool",
        esptoolBody:
          "Unduh {b}citra lengkap{/b} untuk chip tersebut dan tulis pada alamat 0. Citra ini mencakup bootloader sampai partisi aplikasi dan menimpa area pengaturan di antaranya, jadi Wi-Fi serta pengaturan gateway yang tersimpan terhapus.",
        footerSource: "Sumber:",
        footerTool: "Komponen flash:",
        loadError: "Daftar firmware tidak dapat dimuat ({reason}). Muat ulang halaman dan coba lagi.",
        langLabel: "Bahasa",
        langAuto: "Bahasa sistem",
      },
    },
    vi: {
      name: "Tiếng Việt",
      htmlLang: "vi",
      messages: {
        docTitle: "Firmware cổng OpenIoTHub · nạp ESP32 trên trình duyệt",
        docDescription:
          "Nạp firmware cổng OpenIoTHub (gateway-c) vào mạch ESP32 ngay trên trình duyệt. Không cần cài thêm công cụ.",
        title: "Firmware cổng OpenIoTHub",
        lead:
          "Biến mạch ESP32 thành cổng OpenIoTHub (云亿连) để truy cập thiết bị trong mạng nội bộ. Cắm USB vào máy tính và nạp firmware ngay trên trang này. Không cần cài thêm công cụ.",
        metaLoading: "Đang tải thông tin firmware…",
        metaVersion: "Firmware {version}",
        metaBuilt: "biên dịch {when}",
        metaCommit: "commit",
        metaFail: "Không tải được thông tin firmware",
        installTitle: "Nạp firmware",
        installSteps: [
          "Nối mạch với máy tính bằng cáp USB {b}truyền được dữ liệu{/b}.",
          "Bấm nút bên dưới và chọn cổng nối tiếp của mạch trong danh sách.",
          "Trang nhận ra chip và chọn firmware tương ứng. Làm theo hướng dẫn; việc ghi mất khoảng một đến hai phút.",
        ],
        btnInstall: "Kết nối và nạp",
        unsupported:
          "Trình duyệt này không hỗ trợ cổng nối tiếp trên web. Hãy mở trang bằng Chrome hoặc Edge bản mới trên máy tính, hoặc tải tệp firmware bên dưới và nạp bằng esptool.",
        notAllowed: "Cổng nối tiếp trên web chỉ hoạt động ở trang HTTPS và localhost.",
        notes: [
          "Hộp thoại nạp bằng tiếng Anh. {i}Erase device{/i} xóa toàn bộ Flash: chọn khi mạch mới, hoặc khi muốn xóa Wi-Fi và cấu hình cổng đã lưu. Bỏ chọn nếu chỉ nâng cấp và giữ cấu hình.",
          "Nếu không thấy cổng trong danh sách, hãy cài trình điều khiển chip USB-nối tiếp của mạch (CP210x hoặc CH34x).",
          "Nếu không kết nối được, giữ {k}BOOT{/k} rồi bấm {k}RESET{/k} (hoặc cắm lại cáp) để chip vào chế độ tải xuống, rồi thử lại. Bấm {k}RESET{/k} sau khi ghi xong.",
        ],
        chipsTitle: "Chip được hỗ trợ và tệp tải về",
        colChip: "Chip",
        colApp: "Gói cập nhật (OTA trên web)",
        colFactory: "Ảnh đầy đủ (esptool)",
        chipsLoading: "Đang tải…",
        chipsNote:
          "Firmware được biên dịch cho Flash 4 MB. Bản ESP32-S3, S31, C3, C6, C61 và C5 có cấu hình qua Bluetooth; bản ESP32 đời đầu và ESP32-S2 thì không. ESP32-P4 không có sóng riêng: Wi-Fi do bộ xử lý phụ ESP32-C6 cung cấp, và bản này không có Bluetooth.",
        setupTitle: "Sau khi nạp: vào Wi-Fi",
        setupSteps: [
          "Khi khởi động, mạch mở một điểm truy cập tên {c}OIH-Gateway-XXXX{/c}. Điện thoại kết nối vào đó thì trang cấu hình sẽ tự mở. Nếu không, hãy mở {c}http://192.168.4.1/{/c}.",
          "Chọn mạng Wi-Fi và nhập mật khẩu. Bạn cũng có thể dùng cấu hình thiết bị trong ứng dụng 云亿连 / OpenIoTHub (AirKiss hoặc Bluetooth).",
          "Khi mạch đã vào router, trang quản trị ở {c}http://<device IP>:34323/{/c}. Quét mã QR trên trang đó bằng ứng dụng để thêm cổng này.",
        ],
        setupHint: "Giữ {k}BOOT{/k} trong 2 giây rồi thả để vào lại cấu hình. Giữ 5 giây để khôi phục cài đặt gốc.",
        otaTitle: "Thiết bị đang chạy: cập nhật qua web",
        otaBody:
          "Nếu thiết bị đã online thì không cần cáp USB. Tải {b}gói cập nhật{/b} đúng chip của nó ở bảng trên, mở {c}http://<device IP>:34323/ota{/c} trên thiết bị và tải tệp lên. Wi-Fi và cấu hình cổng được giữ lại. Nếu firmware mới không khởi động được, thiết bị tự quay về bản trước.",
        esptoolTitle: "Nạp bằng esptool",
        esptoolBody:
          "Tải {b}ảnh đầy đủ{/b} của chip và ghi từ địa chỉ 0. Ảnh này trải từ bootloader đến phân vùng ứng dụng và ghi đè vùng cấu hình ở giữa, nên Wi-Fi cùng cấu hình cổng đã lưu sẽ bị xóa.",
        footerSource: "Mã nguồn:",
        footerTool: "Thành phần nạp:",
        loadError: "Không đọc được danh sách firmware ({reason}). Hãy tải lại trang và thử lại.",
        langLabel: "Ngôn ngữ",
        langAuto: "Ngôn ngữ hệ thống",
      },
    },
    tr: {
      name: "Türkçe",
      htmlLang: "tr",
      messages: {
        docTitle: "OpenIoTHub ağ geçidi yazılımı · ESP32'yi tarayıcıda yazın",
        docDescription:
          "OpenIoTHub ağ geçidi yazılımını (gateway-c) tarayıcıdan bir ESP32 kartına yazın. Kurulacak bir şey yok.",
        title: "OpenIoTHub ağ geçidi yazılımı",
        lead:
          "Bir ESP32 kartını, yerel ağınızdaki cihazlara ulaşan bir OpenIoTHub (云亿连) ağ geçidine dönüştürün. USB ile bilgisayara takın ve bu sayfadan yazın. Kurulacak bir şey yok.",
        metaLoading: "Yazılım bilgisi yükleniyor…",
        metaVersion: "Yazılım {version}",
        metaBuilt: "derlendi {when}",
        metaCommit: "commit",
        metaFail: "Yazılım bilgisi yüklenemedi",
        installTitle: "Yazılımı yazın",
        installSteps: [
          "Kartı, {b}veri taşıyan{/b} bir USB kablosuyla bilgisayara bağlayın.",
          "Aşağıdaki düğmeye tıklayın ve listeden kartın seri bağlantı noktasını seçin.",
          "Sayfa yongayı tanır ve uygun yazılımı seçer. Yönergeleri izleyin; yazma bir veya iki dakika sürer.",
        ],
        btnInstall: "Bağlanın ve yazın",
        unsupported:
          "Bu tarayıcı web seri bağlantı noktasını desteklemiyor. Sayfayı bir bilgisayarda güncel Chrome veya Edge ile açın ya da aşağıdaki yazılım dosyasını indirip esptool ile yazın.",
        notAllowed: "Web seri bağlantı noktası yalnızca HTTPS sayfalarında ve localhost üzerinde çalışır.",
        notes: [
          "Yazma penceresi İngilizcedir. {i}Erase device{/i} tüm Flash'i siler: yeni bir kartta ya da kayıtlı Wi-Fi ve ağ geçidi ayarlarını temizlemek istediğinizde işaretleyin. Yalnızca yükseltip ayarları tutmak için işaretlemeyin.",
          "Bağlantı noktası listede yoksa kartın USB-seri yongasının (CP210x veya CH34x) sürücüsünü kurun.",
          "Bağlantı kurulamazsa {k}BOOT{/k} basılı tutup {k}RESET{/k} düğmesine basın (veya kabloyu yeniden takın) ki yonga indirme kipine girsin, sonra yeniden deneyin. Yazma bitince {k}RESET{/k} düğmesine basın.",
        ],
        chipsTitle: "Desteklenen yongalar ve indirmeler",
        colChip: "Yonga",
        colApp: "Güncelleme paketi (web OTA)",
        colFactory: "Tam imaj (esptool)",
        chipsLoading: "Yükleniyor…",
        chipsNote:
          "Yazılım 4 MB Flash için derlenmiştir. ESP32-S3, S31, C3, C6, C61 ve C5 derlemeleri Bluetooth ile kurulumu içerir; ilk ESP32 ve ESP32-S2 derlemeleri içermez. ESP32-P4'ün kendi radyosu yoktur: Wi-Fi bir ESP32-C6 yardımcı işlemcisinden gelir ve bu derlemede Bluetooth yoktur.",
        setupTitle: "Yazdıktan sonra: Wi-Fi'ye bağlanın",
        setupSteps: [
          "Açılınca kart {c}OIH-Gateway-XXXX{/c} adlı bir erişim noktası açar. Telefonla bağlanın; kurulum sayfası kendiliğinden açılmalıdır. Açılmazsa {c}http://192.168.4.1/{/c} adresini açın.",
          "Wi-Fi ağını seçip parolasını girin. 云亿连 / OpenIoTHub uygulamasındaki cihaz kurulumunu da kullanabilirsiniz (AirKiss veya Bluetooth).",
          "Kart yönlendiriciye bağlandıktan sonra yönetim sayfası {c}http://<device IP>:34323/{/c} adresindedir. Bu ağ geçidini eklemek için sayfadaki QR kodu uygulamayla tarayın.",
        ],
        setupHint:
          "Kuruluma yeniden girmek için {k}BOOT{/k} düğmesini 2 saniye basılı tutup bırakın. Fabrika ayarlarına dönmek için 5 saniye basılı tutun.",
        otaTitle: "Zaten çalışıyor: web üzerinden güncelleyin",
        otaBody:
          "Cihaz zaten çevrimiçiyse USB kablosu gerekmez. Yukarıdaki tablodan yongasına ait {b}güncelleme paketini{/b} indirin, cihazda {c}http://<device IP>:34323/ota{/c} adresini açıp dosyayı yükleyin. Wi-Fi ve ağ geçidi ayarları korunur. Yeni yazılım başlamazsa cihaz önceki sürüme döner.",
        esptoolTitle: "esptool ile yazın",
        esptoolBody:
          "Yonga için {b}tam imajı{/b} indirip 0 adresinden yazın. Önyükleyiciden uygulama bölümüne kadar uzanır ve aradaki ayar alanının üzerine yazar; kayıtlı Wi-Fi ve ağ geçidi ayarları silinir.",
        footerSource: "Kaynak:",
        footerTool: "Yazma bileşeni:",
        loadError: "Yazılım listesi yüklenemedi ({reason}). Sayfayı yenileyip yeniden deneyin.",
        langLabel: "Dil",
        langAuto: "Sistem dili",
      },
    },
    it: {
      name: "Italiano",
      htmlLang: "it",
      messages: {
        docTitle: "Firmware del gateway OpenIoTHub · flash di un ESP32 nel browser",
        docDescription:
          "Flasha il firmware del gateway OpenIoTHub (gateway-c) su una scheda ESP32 dal browser. Niente da installare.",
        title: "Firmware del gateway OpenIoTHub",
        lead:
          "Trasforma una scheda ESP32 in un gateway OpenIoTHub (云亿连) per raggiungere i dispositivi della rete locale. Collegalo via USB a un computer e flashalo da questa pagina. Niente da installare.",
        metaLoading: "Caricamento delle informazioni sul firmware…",
        metaVersion: "Firmware {version}",
        metaBuilt: "compilato il {when}",
        metaCommit: "commit",
        metaFail: "Impossibile caricare le informazioni sul firmware",
        installTitle: "Flash del firmware",
        installSteps: [
          "Collega la scheda al computer con un cavo USB che {b}trasmetta dati{/b}.",
          "Fai clic sul pulsante qui sotto e scegli la porta seriale della scheda dall'elenco.",
          "La pagina riconosce il chip e seleziona il firmware corrispondente. Segui le istruzioni; la scrittura richiede uno o due minuti.",
        ],
        btnInstall: "Connetti e flasha",
        unsupported:
          "Questo browser non supporta la porta seriale web. Apri la pagina su un computer con una versione recente di Chrome o Edge, oppure scarica un firmware qui sotto e flashalo con esptool.",
        notAllowed: "La porta seriale web funziona solo sulle pagine HTTPS e su localhost.",
        notes: [
          "La finestra di flash è in inglese. {i}Erase device{/i} cancella tutta la Flash: selezionala su una scheda nuova, o se vuoi eliminare il Wi-Fi e la configurazione del gateway salvati. Lasciala deselezionata per aggiornare mantenendo le impostazioni.",
          "Se la porta non compare, installa il driver del chip USB-seriale della scheda (CP210x o CH34x).",
          "Se non si connette, tieni premuto {k}BOOT{/k} e premi {k}RESET{/k} (oppure ricollega il cavo) per entrare in modalità download, poi riprova. Premi {k}RESET{/k} al termine della scrittura.",
        ],
        chipsTitle: "Chip supportati e download",
        colChip: "Chip",
        colApp: "Pacchetto di aggiornamento (OTA web)",
        colFactory: "Immagine completa (esptool)",
        chipsLoading: "Caricamento…",
        chipsNote:
          "Il firmware è compilato per 4 MB di Flash. Le build ESP32-S3, S31, C3, C6, C61 e C5 includono la configurazione Bluetooth; quelle dell'ESP32 originale e dell'ESP32-S2 no. L'ESP32-P4 non ha una radio propria: il Wi-Fi arriva da un coprocessore ESP32-C6 e questa build non ha il Bluetooth.",
        setupTitle: "Dopo il flash: collegati al Wi-Fi",
        setupSteps: [
          "All'avvio la scheda apre un hotspot chiamato {c}OIH-Gateway-XXXX{/c}. Collegati con il telefono e la pagina di configurazione dovrebbe aprirsi da sola. Altrimenti apri {c}http://192.168.4.1/{/c}.",
          "Scegli la rete Wi-Fi e inserisci la password. Puoi anche usare la configurazione dispositivo nell'app 云亿连 / OpenIoTHub (AirKiss o Bluetooth).",
          "Quando la scheda è sul router, la pagina di amministrazione è su {c}http://<device IP>:34323/{/c}. Scansiona il codice QR con l'app per aggiungere questo gateway.",
        ],
        setupHint: "Tieni premuto {k}BOOT{/k} per 2 secondi e rilascia per tornare alla configurazione. Tienilo premuto 5 secondi per il ripristino di fabbrica.",
        otaTitle: "Già in funzione: aggiorna dal web",
        otaBody:
          "Se il dispositivo è già online, il cavo USB non serve. Scarica dalla tabella sopra il {b}pacchetto di aggiornamento{/b} del suo chip, apri {c}http://<device IP>:34323/ota{/c} sul dispositivo e carica il file. Wi-Fi e configurazione del gateway restano. Se il nuovo firmware non si avvia, il dispositivo torna alla versione precedente.",
        esptoolTitle: "Flash con esptool",
        esptoolBody:
          "Scarica l'{b}immagine completa{/b} del chip e scrivila all'indirizzo 0. Va dal bootloader alla partizione dell'app e sovrascrive l'area delle impostazioni in mezzo, quindi il Wi-Fi e la configurazione del gateway salvati vengono cancellati.",
        footerSource: "Sorgente:",
        footerTool: "Componente di flash:",
        loadError: "Impossibile caricare l'elenco dei firmware ({reason}). Aggiorna la pagina e riprova.",
        langLabel: "Lingua",
        langAuto: "Lingua di sistema",
      },
    },
    pl: {
      name: "Polski",
      htmlLang: "pl",
      messages: {
        docTitle: "Oprogramowanie bramy OpenIoTHub · wgraj ESP32 w przeglądarce",
        docDescription:
          "Wgraj oprogramowanie bramy OpenIoTHub (gateway-c) na płytkę ESP32 w przeglądarce. Nic nie trzeba instalować.",
        title: "Oprogramowanie bramy OpenIoTHub",
        lead:
          "Zrób z płytki ESP32 bramę OpenIoTHub (云亿连), przez którą dosięgniesz urządzeń w sieci lokalnej. Podłącz ją przez USB do komputera i wgraj oprogramowanie na tej stronie. Nic nie trzeba instalować.",
        metaLoading: "Wczytywanie informacji o oprogramowaniu…",
        metaVersion: "Oprogramowanie {version}",
        metaBuilt: "zbudowano {when}",
        metaCommit: "commit",
        metaFail: "Nie udało się wczytać informacji o oprogramowaniu",
        installTitle: "Wgraj oprogramowanie",
        installSteps: [
          "Podłącz płytkę do komputera kablem USB, który {b}przesyła dane{/b}.",
          "Kliknij przycisk poniżej i wybierz z listy port szeregowy płytki.",
          "Strona rozpozna układ i wybierze odpowiednie oprogramowanie. Postępuj zgodnie z podpowiedziami; zapis trwa minutę lub dwie.",
        ],
        btnInstall: "Połącz i wgraj",
        unsupported:
          "Ta przeglądarka nie obsługuje portu szeregowego w internecie. Otwórz stronę na komputerze w aktualnym Chrome lub Edge albo pobierz plik poniżej i wgraj go przez esptool.",
        notAllowed: "Port szeregowy w internecie działa tylko na stronach HTTPS i na localhost.",
        notes: [
          "Okno wgrywania jest po angielsku. {i}Erase device{/i} kasuje całą pamięć Flash: zaznacz na nowej płytce albo gdy chcesz usunąć zapisane Wi-Fi i ustawienia bramy. Nie zaznaczaj, jeśli tylko aktualizujesz i chcesz zachować ustawienia.",
          "Jeśli portu nie ma na liście, zainstaluj sterownik układu USB-szeregowego płytki (CP210x lub CH34x).",
          "Jeśli nie łączy, przytrzymaj {k}BOOT{/k} i naciśnij {k}RESET{/k} (albo włóż kabel ponownie), aby układ wszedł w tryb pobierania, i spróbuj jeszcze raz. Po zakończeniu zapisu naciśnij {k}RESET{/k}.",
        ],
        chipsTitle: "Obsługiwane układy i pliki",
        colChip: "Układ",
        colApp: "Pakiet aktualizacji (OTA przez WWW)",
        colFactory: "Pełny obraz (esptool)",
        chipsLoading: "Wczytywanie…",
        chipsNote:
          "Oprogramowanie jest zbudowane pod 4 MB Flash. Wersje ESP32-S3, S31, C3, C6, C61 i C5 zawierają konfigurację przez Bluetooth; wersje pierwotnego ESP32 i ESP32-S2 jej nie mają. ESP32-P4 nie ma własnego radia: Wi-Fi zapewnia koprocesor ESP32-C6, a ta wersja nie ma Bluetooth.",
        setupTitle: "Po wgraniu: połącz z Wi-Fi",
        setupSteps: [
          "Po starcie płytka otwiera hotspot o nazwie {c}OIH-Gateway-XXXX{/c}. Połącz się z niego telefonem, a strona konfiguracji powinna otworzyć się sama. Jeśli nie, otwórz {c}http://192.168.4.1/{/c}.",
          "Wybierz sieć Wi-Fi i wpisz hasło. Możesz też użyć konfiguracji urządzenia w aplikacji 云亿连 / OpenIoTHub (AirKiss lub Bluetooth).",
          "Gdy płytka połączy się z routerem, strona zarządzania jest pod {c}http://<device IP>:34323/{/c}. Zeskanuj znajdujący się tam kod QR aplikacją, aby dodać tę bramę.",
        ],
        setupHint: "Przytrzymaj {k}BOOT{/k} przez 2 sekundy i puść, aby wrócić do konfiguracji. Przytrzymaj 5 sekund, aby przywrócić ustawienia fabryczne.",
        otaTitle: "Już działa: aktualizacja przez WWW",
        otaBody:
          "Jeśli urządzenie jest już online, kabel USB nie jest potrzebny. Pobierz z tabeli powyżej {b}pakiet aktualizacji{/b} dla jego układu, otwórz na urządzeniu {c}http://<device IP>:34323/ota{/c} i wgraj plik. Wi-Fi i ustawienia bramy zostają. Jeśli nowe oprogramowanie się nie uruchomi, urządzenie wraca do poprzedniej wersji.",
        esptoolTitle: "Wgrywanie przez esptool",
        esptoolBody:
          "Pobierz {b}pełny obraz{/b} układu i zapisz go od adresu 0. Sięga od bootloadera do partycji aplikacji i nadpisuje obszar ustawień pomiędzy nimi, więc zapisane Wi-Fi i ustawienia bramy zostaną usunięte.",
        footerSource: "Źródło:",
        footerTool: "Składnik wgrywania:",
        loadError: "Nie udało się wczytać listy oprogramowania ({reason}). Odśwież stronę i spróbuj ponownie.",
        langLabel: "Język",
        langAuto: "Język systemu",
      },
    },
    nl: {
      name: "Nederlands",
      htmlLang: "nl",
      messages: {
        docTitle: "OpenIoTHub-gatewayfirmware · een ESP32 flashen in de browser",
        docDescription:
          "Flash de OpenIoTHub-gatewayfirmware (gateway-c) vanuit de browser op een ESP32-board. Niets te installeren.",
        title: "OpenIoTHub-gatewayfirmware",
        lead:
          "Maak van een ESP32-board een OpenIoTHub-gateway (云亿连) waarmee je apparaten in je lokale netwerk bereikt. Sluit hem via USB op een computer aan en flash hem vanaf deze pagina. Niets te installeren.",
        metaLoading: "Firmwaregegevens laden…",
        metaVersion: "Firmware {version}",
        metaBuilt: "gebouwd op {when}",
        metaCommit: "commit",
        metaFail: "Firmwaregegevens konden niet worden geladen",
        installTitle: "Firmware flashen",
        installSteps: [
          "Sluit het board met een USB-kabel die {b}gegevens doorgeeft{/b} op de computer aan.",
          "Klik op de knop hieronder en kies de seriële poort van het board uit de lijst.",
          "De pagina herkent de chip en kiest de bijbehorende firmware. Volg de aanwijzingen; het schrijven duurt een à twee minuten.",
        ],
        btnInstall: "Verbinden en flashen",
        unsupported:
          "Deze browser ondersteunt de web-seriële poort niet. Open deze pagina op een computer in een actuele versie van Chrome of Edge, of download hieronder een firmwarebestand en flash het met esptool.",
        notAllowed: "De web-seriële poort werkt alleen op HTTPS-pagina's en op localhost.",
        notes: [
          "Het flashvenster is Engels. {i}Erase device{/i} wist de hele Flash: aanvinken bij een nieuw board, of als je opgeslagen wifi en gateway-instellingen wilt wissen. Niet aanvinken als je alleen wilt bijwerken en de instellingen wilt houden.",
          "Staat de poort niet in de lijst, installeer dan het stuurprogramma van de USB-naar-serieel-chip van het board (CP210x of CH34x).",
          "Lukt de verbinding niet, houd {k}BOOT{/k} ingedrukt en tik op {k}RESET{/k} (of steek de kabel opnieuw in) zodat de chip in de downloadmodus komt, en probeer het opnieuw. Druk na het schrijven eenmaal op {k}RESET{/k}.",
        ],
        chipsTitle: "Ondersteunde chips en downloads",
        colChip: "Chip",
        colApp: "Updatepakket (web-OTA)",
        colFactory: "Volledige image (esptool)",
        chipsLoading: "Laden…",
        chipsNote:
          "De firmware is gebouwd voor 4 MB Flash. De builds voor ESP32-S3, S31, C3, C6, C61 en C5 bevatten Bluetooth-configuratie; die voor de oorspronkelijke ESP32 en de ESP32-S2 niet. De ESP32-P4 heeft geen eigen radio: wifi komt van een ESP32-C6-coprocessor, en deze build heeft geen Bluetooth.",
        setupTitle: "Na het flashen: verbind met wifi",
        setupSteps: [
          "Bij het opstarten opent het board een hotspot met de naam {c}OIH-Gateway-XXXX{/c}. Verbind je telefoon ermee; de instelpagina hoort vanzelf te openen. Doet hij dat niet, open dan {c}http://192.168.4.1/{/c}.",
          "Kies het wifinetwerk en vul het wachtwoord in. Je kunt ook apparaatconfiguratie in de app 云亿连 / OpenIoTHub gebruiken (AirKiss of Bluetooth).",
          "Zodra het board op de router zit, staat de beheerpagina op {c}http://<device IP>:34323/{/c}. Scan de QR-code daar met de app om deze gateway toe te voegen.",
        ],
        setupHint: "Houd {k}BOOT{/k} 2 seconden ingedrukt en laat los om opnieuw in te stellen. Houd hem 5 seconden ingedrukt voor een fabrieksreset.",
        otaTitle: "Draait al: bijwerken via het web",
        otaBody:
          "Is het apparaat al online, dan is geen USB-kabel nodig. Download in de tabel hierboven het {b}updatepakket{/b} voor zijn chip, open op het apparaat {c}http://<device IP>:34323/ota{/c} en upload het bestand. Wifi en gateway-instellingen blijven behouden. Start de nieuwe firmware niet, dan gaat het apparaat terug naar de vorige versie.",
        esptoolTitle: "Flashen met esptool",
        esptoolBody:
          "Download de {b}volledige image{/b} voor de chip en schrijf die vanaf adres 0. Hij loopt van de bootloader tot de app-partitie en overschrijft het instellingengebied daartussen, dus opgeslagen wifi en gateway-instellingen worden gewist.",
        footerSource: "Bron:",
        footerTool: "Flashonderdeel:",
        loadError: "De firmwarelijst kon niet worden geladen ({reason}). Vernieuw de pagina en probeer het opnieuw.",
        langLabel: "Taal",
        langAuto: "Systeemtaal",
      },
    },
    th: {
      name: "ไทย",
      htmlLang: "th",
      messages: {
        docTitle: "เฟิร์มแวร์เกตเวย์ OpenIoTHub · เขียน ESP32 ในเบราว์เซอร์",
        docDescription:
          "เขียนเฟิร์มแวร์เกตเวย์ OpenIoTHub (gateway-c) ลงบอร์ด ESP32 จากเบราว์เซอร์ ไม่ต้องติดตั้งเครื่องมือ",
        title: "เฟิร์มแวร์เกตเวย์ OpenIoTHub",
        lead:
          "เปลี่ยนบอร์ด ESP32 ให้เป็นเกตเวย์ OpenIoTHub (云亿连) ที่เข้าถึงอุปกรณ์ในเครือข่ายภายในได้ เสียบ USB เข้าคอมพิวเตอร์แล้วเขียนเฟิร์มแวร์จากหน้านี้ ไม่ต้องติดตั้งอะไร",
        metaLoading: "กำลังโหลดข้อมูลเฟิร์มแวร์…",
        metaVersion: "เฟิร์มแวร์ {version}",
        metaBuilt: "สร้างเมื่อ {when}",
        metaCommit: "คอมมิต",
        metaFail: "โหลดข้อมูลเฟิร์มแวร์ไม่สำเร็จ",
        installTitle: "เขียนเฟิร์มแวร์",
        installSteps: [
          "ต่อบอร์ดเข้ากับคอมพิวเตอร์ด้วยสาย USB ที่{b}ส่งข้อมูลได้{/b}",
          "คลิกปุ่มด้านล่าง แล้วเลือกพอร์ตอนุกรมของบอร์ดจากรายการ",
          "หน้านี้จะรู้จำชิปและเลือกเฟิร์มแวร์ที่ตรงกัน ทำตามคำแนะนำ การเขียนใช้เวลาประมาณหนึ่งถึงสองนาที",
        ],
        btnInstall: "เชื่อมต่อและเขียน",
        unsupported:
          "เบราว์เซอร์นี้ไม่รองรับพอร์ตอนุกรมบนเว็บ เปิดหน้านี้บนคอมพิวเตอร์ด้วย Chrome หรือ Edge รุ่นใหม่ หรือดาวน์โหลดไฟล์เฟิร์มแวร์ด้านล่างแล้วเขียนด้วย esptool",
        notAllowed: "พอร์ตอนุกรมบนเว็บใช้ได้เฉพาะหน้า HTTPS และ localhost",
        notes: [
          "หน้าต่างเขียนเฟิร์มแวร์เป็นภาษาอังกฤษ {i}Erase device{/i} จะลบ Flash ทั้งก้อน: เลือกเมื่อเป็นบอร์ดใหม่ หรือเมื่อต้องการล้าง Wi-Fi และการตั้งค่าเกตเวย์ที่บันทึกไว้ ไม่ต้องเลือกถ้าต้องการอัปเดตโดยคงการตั้งค่าไว้",
          "ถ้าไม่เห็นพอร์ตในรายการ ให้ติดตั้งไดรเวอร์ชิป USB เป็นอนุกรมของบอร์ด (CP210x หรือ CH34x)",
          "ถ้าเชื่อมต่อไม่ได้ ให้กด {k}BOOT{/k} ค้างแล้วกด {k}RESET{/k} (หรือถอดสายแล้วเสียบใหม่) เพื่อให้ชิปเข้าโหมดดาวน์โหลด แล้วลองอีกครั้ง เมื่อเขียนเสร็จให้กด {k}RESET{/k} หนึ่งครั้ง",
        ],
        chipsTitle: "ชิปที่รองรับและไฟล์ดาวน์โหลด",
        colChip: "ชิป",
        colApp: "แพ็กเกจอัปเดต (OTA ผ่านเว็บ)",
        colFactory: "อิมเมจทั้งก้อน (esptool)",
        chipsLoading: "กำลังโหลด…",
        chipsNote:
          "เฟิร์มแวร์สร้างสำหรับ Flash ขนาด 4 MB รุ่น ESP32-S3, S31, C3, C6, C61 และ C5 มีการตั้งค่าผ่านบลูทูธ ส่วน ESP32 รุ่นแรกและ ESP32-S2 ไม่มี ESP32-P4 ไม่มีวิทยุในตัว Wi-Fi มาจากโคโปรเซสเซอร์ ESP32-C6 และรุ่นนี้ไม่มีบลูทูธ",
        setupTitle: "หลังเขียนเสร็จ: เชื่อม Wi-Fi",
        setupSteps: [
          "เมื่อเปิดเครื่อง บอร์ดจะเปิดฮอตสปอตชื่อ {c}OIH-Gateway-XXXX{/c} เชื่อมจากโทรศัพท์แล้วหน้าตั้งค่าควรเปิดขึ้นเอง ถ้าไม่เปิด ให้เปิด {c}http://192.168.4.1/{/c}",
          "เลือกเครือข่าย Wi-Fi แล้วใส่รหัสผ่าน หรือใช้การตั้งค่าอุปกรณ์ในแอป 云亿连 / OpenIoTHub (AirKiss หรือบลูทูธ) ก็ได้",
          "เมื่อบอร์ดเชื่อมกับเราเตอร์แล้ว หน้าจัดการอยู่ที่ {c}http://<device IP>:34323/{/c} สแกนคิวอาร์โค้ดบนหน้านั้นด้วยแอปเพื่อเพิ่มเกตเวย์นี้",
        ],
        setupHint: "กด {k}BOOT{/k} ค้าง 2 วินาทีแล้วปล่อยเพื่อเข้าการตั้งค่าอีกครั้ง กดค้าง 5 วินาทีเพื่อคืนค่าจากโรงงาน",
        otaTitle: "อุปกรณ์ทำงานอยู่แล้ว: อัปเดตผ่านเว็บ",
        otaBody:
          "ถ้าอุปกรณ์ออนไลน์อยู่แล้ว ไม่ต้องใช้สาย USB ดาวน์โหลด{b}แพ็กเกจอัปเดต{/b}ของชิปนั้นจากตารางด้านบน เปิด {c}http://<device IP>:34323/ota{/c} บนอุปกรณ์แล้วอัปโหลดไฟล์ Wi-Fi และการตั้งค่าเกตเวย์ยังอยู่ ถ้าเฟิร์มแวร์ใหม่เริ่มทำงานไม่สำเร็จ อุปกรณ์จะกลับไปรุ่นก่อนหน้า",
        esptoolTitle: "เขียนด้วย esptool",
        esptoolBody:
          "ดาวน์โหลด{b}อิมเมจทั้งก้อน{/b}ของชิปแล้วเขียนตั้งแต่ที่อยู่ 0 อิมเมจนี้ครอบคลุมตั้งแต่บูตโหลดเดอร์ถึงพาร์ติชันแอป และเขียนทับบริเวณการตั้งค่าที่อยู่ตรงกลาง ดังนั้น Wi-Fi และการตั้งค่าเกตเวย์ที่บันทึกไว้จะถูกลบ",
        footerSource: "ซอร์ส:",
        footerTool: "ส่วนเขียนเฟิร์มแวร์:",
        loadError: "โหลดรายการเฟิร์มแวร์ไม่สำเร็จ ({reason}) รีเฟรชหน้าแล้วลองอีกครั้ง",
        langLabel: "ภาษา",
        langAuto: "ภาษาของระบบ",
      },
    },
    uk: {
      name: "Українська",
      htmlLang: "uk",
      messages: {
        docTitle: "Прошивка шлюзу OpenIoTHub · записати ESP32 у браузері",
        docDescription:
          "Запишіть прошивку шлюзу OpenIoTHub (gateway-c) на плату ESP32 у браузері. Нічого встановлювати не потрібно.",
        title: "Прошивка шлюзу OpenIoTHub",
        lead:
          "Перетворіть плату ESP32 на шлюз OpenIoTHub (云亿连), через який можна дістатися до пристроїв у локальній мережі. Підключіть її через USB до комп’ютера і запишіть прошивку на цій сторінці. Нічого встановлювати не потрібно.",
        metaLoading: "Завантаження відомостей про прошивку…",
        metaVersion: "Прошивка {version}",
        metaBuilt: "зібрано {when}",
        metaCommit: "коміт",
        metaFail: "Не вдалося завантажити відомості про прошивку",
        installTitle: "Записати прошивку",
        installSteps: [
          "Підключіть плату до комп’ютера кабелем USB, який {b}передає дані{/b}.",
          "Натисніть кнопку нижче і виберіть послідовний порт плати зі списку.",
          "Сторінка визначить чип і підбере прошивку. Дотримуйтесь підказок; запис триває одну-дві хвилини.",
        ],
        btnInstall: "Підключити і записати",
        unsupported:
          "Цей браузер не підтримує Web Serial. Відкрийте сторінку на комп’ютері в свіжій версії Chrome або Edge або завантажте прошивку нижче і запишіть її через esptool.",
        notAllowed: "Web Serial працює лише на сторінках HTTPS і на localhost.",
        notes: [
          "Вікно запису англійською. {i}Erase device{/i} стирає всю Flash: позначте його на новій платі або якщо потрібно видалити збережені Wi-Fi і налаштування шлюзу. Не позначайте, якщо хочете оновитися і зберегти налаштування.",
          "Якщо порту немає в списку, установіть драйвер USB-UART чипа плати (CP210x або CH34x).",
          "Якщо з’єднання не встановлюється, утримуйте {k}BOOT{/k} і натисніть {k}RESET{/k} (або перепідключіть кабель), щоб чип увійшов у режим завантаження, і спробуйте знову. Після запису натисніть {k}RESET{/k}.",
        ],
        chipsTitle: "Підтримувані чипи і завантаження",
        colChip: "Чип",
        colApp: "Пакет оновлення (веб-OTA)",
        colFactory: "Повний образ (esptool)",
        chipsLoading: "Завантаження…",
        chipsNote:
          "Прошивку зібрано під Flash на 4 МБ. Збірки ESP32-S3, S31, C3, C6, C61 і C5 містять налаштування через Bluetooth, збірки початкового ESP32 і ESP32-S2 — ні. ESP32-P4 не має власного радіо: Wi-Fi дає співпроцесор ESP32-C6, і в цій збірці немає Bluetooth.",
        setupTitle: "Після запису: підключення до Wi-Fi",
        setupSteps: [
          "Під час запуску плата відкриває точку доступу {c}OIH-Gateway-XXXX{/c}. Підключіться до неї з телефона — сторінка налаштування має відкритися сама. Якщо ні, відкрийте {c}http://192.168.4.1/{/c}.",
          "Виберіть мережу Wi-Fi і введіть пароль. Можна також скористатися налаштуванням пристрою в застосунку 云亿连 / OpenIoTHub (AirKiss або Bluetooth).",
          "Коли плата підключиться до маршрутизатора, сторінка керування буде за адресою {c}http://<device IP>:34323/{/c}. Відскануйте QR-код на ній застосунком, щоб додати цей шлюз.",
        ],
        setupHint: "Утримуйте {k}BOOT{/k} 2 секунди і відпустіть, щоб знову увійти в налаштування. Утримуйте 5 секунд для скидання до заводських налаштувань.",
        otaTitle: "Пристрій уже працює: оновити через веб",
        otaBody:
          "Якщо пристрій уже в мережі, кабель USB не потрібен. Завантажте в таблиці вище {b}пакет оновлення{/b} для його чипа, відкрийте на пристрої {c}http://<device IP>:34323/ota{/c} і вивантажте файл. Wi-Fi і налаштування шлюзу збережуться. Якщо нова прошивка не запуститься, пристрій повернеться до попередньої версії.",
        esptoolTitle: "Запис через esptool",
        esptoolBody:
          "Завантажте {b}повний образ{/b} для чипа і запишіть його з адреси 0. Він охоплює ділянку від завантажувача до розділу застосунку і затирає налаштування між ними, тож збережені Wi-Fi і налаштування шлюзу буде видалено.",
        footerSource: "Вихідний код:",
        footerTool: "Компонент запису:",
        loadError: "Не вдалося прочитати список прошивок ({reason}). Оновіть сторінку і спробуйте знову.",
        langLabel: "Мова",
        langAuto: "Мова системи",
      },
    },
    sv: {
      name: "Svenska",
      htmlLang: "sv",
      messages: {
        docTitle: "OpenIoTHub-gatewayens firmware · flasha en ESP32 i webbläsaren",
        docDescription:
          "Flasha OpenIoTHub-gatewayens firmware (gateway-c) till ett ESP32-kort i webbläsaren. Inget att installera.",
        title: "OpenIoTHub-gatewayens firmware",
        lead:
          "Gör ett ESP32-kort till en OpenIoTHub-gateway (云亿连) som når enheter i ditt lokala nätverk. Anslut det med USB till en dator och flasha från den här sidan. Inget att installera.",
        metaLoading: "Läser in firmwareinformation…",
        metaVersion: "Firmware {version}",
        metaBuilt: "byggd {when}",
        metaCommit: "commit",
        metaFail: "Det gick inte att läsa in firmwareinformationen",
        installTitle: "Flasha firmware",
        installSteps: [
          "Anslut kortet till datorn med en USB-kabel som {b}överför data{/b}.",
          "Klicka på knappen nedan och välj kortets serieport i listan.",
          "Sidan känner igen kretsen och väljer motsvarande firmware. Följ anvisningarna; skrivningen tar en eller två minuter.",
        ],
        btnInstall: "Anslut och flasha",
        unsupported:
          "Den här webbläsaren stöder inte webbens serieport. Öppna sidan på en dator i en aktuell version av Chrome eller Edge, eller hämta en firmwarefil nedan och flasha den med esptool.",
        notAllowed: "Webbens serieport fungerar bara på HTTPS-sidor och på localhost.",
        notes: [
          "Flash-fönstret är på engelska. {i}Erase device{/i} raderar hela Flash-minnet: markera det på ett nytt kort, eller när du vill ta bort sparat wifi och gateway-inställningar. Lämna det omarkerat om du bara vill uppdatera och behålla inställningarna.",
          "Om porten saknas i listan installerar du drivrutinen för kortets USB-till-serie-krets (CP210x eller CH34x).",
          "Om det inte går att ansluta, håll {k}BOOT{/k} intryckt och tryck på {k}RESET{/k} (eller sätt i kabeln igen) så att kretsen går in i hämtningsläge, och försök igen. Tryck på {k}RESET{/k} när skrivningen är klar.",
        ],
        chipsTitle: "Kretsar som stöds och hämtningar",
        colChip: "Krets",
        colApp: "Uppdateringspaket (webb-OTA)",
        colFactory: "Fullständig avbildning (esptool)",
        chipsLoading: "Läser in…",
        chipsNote:
          "Firmwaren är byggd för 4 MB Flash. Byggena för ESP32-S3, S31, C3, C6, C61 och C5 innehåller Bluetooth-konfiguration; byggena för den ursprungliga ESP32 och ESP32-S2 gör det inte. ESP32-P4 har ingen egen radio: wifi kommer från en ESP32-C6-coprocessor, och det bygget har ingen Bluetooth.",
        setupTitle: "Efter flashningen: anslut till wifi",
        setupSteps: [
          "Vid start öppnar kortet en surfzon som heter {c}OIH-Gateway-XXXX{/c}. Anslut med telefonen så bör inställningssidan öppnas av sig själv. Annars öppnar du {c}http://192.168.4.1/{/c}.",
          "Välj wifi-nätet och ange lösenordet. Du kan också använda enhetskonfigurationen i appen 云亿连 / OpenIoTHub (AirKiss eller Bluetooth).",
          "När kortet är på routern finns administratörssidan på {c}http://<device IP>:34323/{/c}. Skanna QR-koden där med appen för att lägga till den här gatewayen.",
        ],
        setupHint: "Håll {k}BOOT{/k} intryckt i 2 sekunder och släpp för att komma till inställningarna igen. Håll i 5 sekunder för att återställa till fabriksinställningarna.",
        otaTitle: "Redan igång: uppdatera via webben",
        otaBody:
          "Om enheten redan är online behövs ingen USB-kabel. Hämta {b}uppdateringspaketet{/b} för dess krets i tabellen ovan, öppna {c}http://<device IP>:34323/ota{/c} på enheten och ladda upp filen. Wifi och gateway-inställningar behålls. Om den nya firmwaren inte startar går enheten tillbaka till den föregående versionen.",
        esptoolTitle: "Flasha med esptool",
        esptoolBody:
          "Hämta den {b}fullständiga avbildningen{/b} för kretsen och skriv den från adress 0. Den sträcker sig från bootloadern till apppartitionen och skriver över inställningsområdet däremellan, så sparat wifi och gateway-inställningar raderas.",
        footerSource: "Källa:",
        footerTool: "Flashkomponent:",
        loadError: "Det gick inte att läsa in firmwarelistan ({reason}). Uppdatera sidan och försök igen.",
        langLabel: "Språk",
        langAuto: "Systemspråk",
      },
    },
    ro: {
      name: "Română",
      htmlLang: "ro",
      messages: {
        docTitle: "Firmware-ul gateway-ului OpenIoTHub · scrie un ESP32 în browser",
        docDescription:
          "Scrie firmware-ul gateway-ului OpenIoTHub (gateway-c) pe o placă ESP32 din browser. Nu ai nimic de instalat.",
        title: "Firmware-ul gateway-ului OpenIoTHub",
        lead:
          "Transformă o placă ESP32 într-un gateway OpenIoTHub (云亿连) care ajunge la dispozitivele din rețeaua locală. Leag-o prin USB la un calculator și scrie firmware-ul din această pagină. Nu ai nimic de instalat.",
        metaLoading: "Se încarcă informațiile despre firmware…",
        metaVersion: "Firmware {version}",
        metaBuilt: "compilat la {when}",
        metaCommit: "commit",
        metaFail: "Informațiile despre firmware nu au putut fi încărcate",
        installTitle: "Scrie firmware-ul",
        installSteps: [
          "Conectează placa la calculator cu un cablu USB care {b}transmite date{/b}.",
          "Apasă butonul de mai jos și alege din listă portul serial al plăcii.",
          "Pagina recunoaște cipul și alege firmware-ul potrivit. Urmează indicațiile; scrierea durează un minut sau două.",
        ],
        btnInstall: "Conectează și scrie",
        unsupported:
          "Acest browser nu acceptă portul serial web. Deschide pagina pe un calculator, într-o versiune recentă de Chrome sau Edge, sau descarcă un fișier de firmware de mai jos și scrie-l cu esptool.",
        notAllowed: "Portul serial web funcționează doar pe pagini HTTPS și pe localhost.",
        notes: [
          "Fereastra de scriere este în engleză. {i}Erase device{/i} șterge tot Flash-ul: bifeaz-o pe o placă nouă sau când vrei să ștergi Wi-Fi-ul și configurarea gateway-ului salvate. Las-o nebifată dacă vrei doar să actualizezi și să păstrezi setările.",
          "Dacă portul nu apare, instalează driverul cipului USB-serial al plăcii (CP210x sau CH34x).",
          "Dacă nu se conectează, ține apăsat {k}BOOT{/k} și apasă {k}RESET{/k} (sau reconectează cablul) ca cipul să intre în modul de descărcare, apoi încearcă din nou. Apasă {k}RESET{/k} după ce scrierea s-a terminat.",
        ],
        chipsTitle: "Cipuri acceptate și descărcări",
        colChip: "Cip",
        colApp: "Pachet de actualizare (OTA web)",
        colFactory: "Imagine completă (esptool)",
        chipsLoading: "Se încarcă…",
        chipsNote:
          "Firmware-ul este compilat pentru 4 MB de Flash. Variantelor ESP32-S3, S31, C3, C6, C61 și C5 le este inclusă configurarea prin Bluetooth; variantelor ESP32 originală și ESP32-S2, nu. ESP32-P4 nu are radio propriu: Wi-Fi vine de la un coprocesor ESP32-C6, iar această variantă nu are Bluetooth.",
        setupTitle: "După scriere: conectează-te la Wi-Fi",
        setupSteps: [
          "La pornire, placa deschide un hotspot numit {c}OIH-Gateway-XXXX{/c}. Conectează-te de pe telefon și pagina de configurare ar trebui să se deschidă singură. Dacă nu, deschide {c}http://192.168.4.1/{/c}.",
          "Alege rețeaua Wi-Fi și introdu parola. Poți folosi și configurarea dispozitivului din aplicația 云亿连 / OpenIoTHub (AirKiss sau Bluetooth).",
          "După ce placa este pe router, pagina de administrare este la {c}http://<device IP>:34323/{/c}. Scanează codul QR de acolo cu aplicația ca să adaugi acest gateway.",
        ],
        setupHint: "Ține {k}BOOT{/k} apăsat 2 secunde și eliberează-l ca să intri din nou în configurare. Ține-l 5 secunde pentru revenirea la setările din fabrică.",
        otaTitle: "Rulează deja: actualizează prin web",
        otaBody:
          "Dacă dispozitivul este deja online, nu ai nevoie de cablul USB. Descarcă din tabelul de mai sus {b}pachetul de actualizare{/b} pentru cipul lui, deschide {c}http://<device IP>:34323/ota{/c} pe dispozitiv și încarcă fișierul. Wi-Fi-ul și configurarea gateway-ului rămân. Dacă firmware-ul nou nu pornește, dispozitivul revine la versiunea anterioară.",
        esptoolTitle: "Scriere cu esptool",
        esptoolBody:
          "Descarcă {b}imaginea completă{/b} a cipului și scrie-o de la adresa 0. Ea se întinde de la bootloader până la partiția aplicației și suprascrie zona de setări dintre ele, așa că Wi-Fi-ul și configurarea gateway-ului salvate sunt șterse.",
        footerSource: "Sursă:",
        footerTool: "Componenta de scriere:",
        loadError: "Lista de firmware nu a putut fi citită ({reason}). Reîncarcă pagina și încearcă din nou.",
        langLabel: "Limbă",
        langAuto: "Limba sistemului",
      },
    },
    cs: {
      name: "Čeština",
      htmlLang: "cs",
      messages: {
        docTitle: "Firmware brány OpenIoTHub · zápis ESP32 v prohlížeči",
        docDescription:
          "Nahrajte firmware brány OpenIoTHub (gateway-c) na desku ESP32 v prohlížeči. Nic se nemusí instalovat.",
        title: "Firmware brány OpenIoTHub",
        lead:
          "Udělejte z desky ESP32 bránu OpenIoTHub (云亿连), přes kterou se dostanete k zařízením v místní síti. Připojte ji přes USB k počítači a nahrajte firmware z této stránky. Nic se nemusí instalovat.",
        metaLoading: "Načítání informací o firmwaru…",
        metaVersion: "Firmware {version}",
        metaBuilt: "sestaveno {when}",
        metaCommit: "commit",
        metaFail: "Informace o firmwaru se nepodařilo načíst",
        installTitle: "Nahrát firmware",
        installSteps: [
          "Připojte desku k počítači kabelem USB, který {b}přenáší data{/b}.",
          "Klikněte na tlačítko níže a ze seznamu vyberte sériový port desky.",
          "Stránka rozpozná čip a vybere odpovídající firmware. Postupujte podle pokynů; zápis trvá minutu nebo dvě.",
        ],
        btnInstall: "Připojit a nahrát",
        unsupported:
          "Tento prohlížeč nepodporuje webový sériový port. Otevřete stránku na počítači v aktuální verzi Chrome nebo Edge, nebo si stáhněte soubor firmwaru níže a nahrajte ho pomocí esptool.",
        notAllowed: "Webový sériový port funguje jen na stránkách HTTPS a na localhost.",
        notes: [
          "Okno zápisu je anglicky. {i}Erase device{/i} smaže celou paměť Flash: zaškrtněte ho u nové desky, nebo když chcete smazat uloženou Wi-Fi a nastavení brány. Nezaškrtávejte ho, pokud chcete jen aktualizovat a nastavení ponechat.",
          "Pokud port v seznamu není, nainstalujte ovladač USB-sériového čipu desky (CP210x nebo CH34x).",
          "Pokud se nepřipojí, podržte {k}BOOT{/k} a stiskněte {k}RESET{/k} (nebo kabel znovu zapojte), aby čip přešel do režimu stahování, a zkuste to znovu. Po dokončení zápisu stiskněte {k}RESET{/k}.",
        ],
        chipsTitle: "Podporované čipy a soubory",
        colChip: "Čip",
        colApp: "Aktualizační balíček (webové OTA)",
        colFactory: "Úplný obraz (esptool)",
        chipsLoading: "Načítání…",
        chipsNote:
          "Firmware je sestaven pro 4 MB Flash. Sestavení ESP32-S3, S31, C3, C6, C61 a C5 obsahují nastavení přes Bluetooth; sestavení původního ESP32 a ESP32-S2 ne. ESP32-P4 nemá vlastní rádio: Wi-Fi zajišťuje koprocesor ESP32-C6 a toto sestavení nemá Bluetooth.",
        setupTitle: "Po nahrání: připojení k Wi-Fi",
        setupSteps: [
          "Po spuštění deska otevře hotspot s názvem {c}OIH-Gateway-XXXX{/c}. Připojte se k němu telefonem a stránka nastavení by se měla otevřít sama. Pokud ne, otevřete {c}http://192.168.4.1/{/c}.",
          "Vyberte síť Wi-Fi a zadejte heslo. Můžete také použít nastavení zařízení v aplikaci 云亿连 / OpenIoTHub (AirKiss nebo Bluetooth).",
          "Až bude deska na směrovači, stránka správy je na {c}http://<device IP>:34323/{/c}. Naskenujte tam QR kód aplikací a přidejte tuto bránu.",
        ],
        setupHint: "Podržte {k}BOOT{/k} 2 sekundy a pusťte, abyste znovu vstoupili do nastavení. Podržením na 5 sekund obnovíte tovární nastavení.",
        otaTitle: "Už běží: aktualizace přes web",
        otaBody:
          "Pokud je zařízení už online, USB kabel není potřeba. Stáhněte v tabulce výše {b}aktualizační balíček{/b} pro jeho čip, na zařízení otevřete {c}http://<device IP>:34323/ota{/c} a nahrajte soubor. Wi-Fi a nastavení brány zůstanou. Když se nový firmware nespustí, zařízení se vrátí k předchozí verzi.",
        esptoolTitle: "Zápis pomocí esptool",
        esptoolBody:
          "Stáhněte {b}úplný obraz{/b} čipu a zapište ho od adresy 0. Sahá od zavaděče po oddíl aplikace a přepíše oblast nastavení mezi nimi, takže uložená Wi-Fi a nastavení brány se smažou.",
        footerSource: "Zdroj:",
        footerTool: "Součást pro zápis:",
        loadError: "Seznam firmwaru se nepodařilo načíst ({reason}). Obnovte stránku a zkuste to znovu.",
        langLabel: "Jazyk",
        langAuto: "Jazyk systému",
      },
    },
    el: {
      name: "Ελληνικά",
      htmlLang: "el",
      messages: {
        docTitle: "Υλικολογισμικό πύλης OpenIoTHub · εγγραφή ESP32 στο πρόγραμμα περιήγησης",
        docDescription:
          "Εγγράψτε το υλικολογισμικό της πύλης OpenIoTHub (gateway-c) σε μια πλακέτα ESP32 από το πρόγραμμα περιήγησης. Δεν χρειάζεται εγκατάσταση.",
        title: "Υλικολογισμικό πύλης OpenIoTHub",
        lead:
          "Μετατρέψτε μια πλακέτα ESP32 σε πύλη OpenIoTHub (云亿连) που φτάνει στις συσκευές του τοπικού σας δικτύου. Συνδέστε την με USB σε υπολογιστή και εγγράψτε την από αυτή τη σελίδα. Δεν χρειάζεται εγκατάσταση.",
        metaLoading: "Φόρτωση πληροφοριών υλικολογισμικού…",
        metaVersion: "Υλικολογισμικό {version}",
        metaBuilt: "χτίστηκε {when}",
        metaCommit: "commit",
        metaFail: "Δεν ήταν δυνατή η φόρτωση των πληροφοριών υλικολογισμικού",
        installTitle: "Εγγραφή υλικολογισμικού",
        installSteps: [
          "Συνδέστε την πλακέτα στον υπολογιστή με καλώδιο USB που {b}μεταφέρει δεδομένα{/b}.",
          "Πατήστε το κουμπί παρακάτω και επιλέξτε από τη λίστα τη σειριακή θύρα της πλακέτας.",
          "Η σελίδα αναγνωρίζει το τσιπ και επιλέγει το αντίστοιχο υλικολογισμικό. Ακολουθήστε τις οδηγίες· η εγγραφή διαρκεί ένα με δύο λεπτά.",
        ],
        btnInstall: "Σύνδεση και εγγραφή",
        unsupported:
          "Αυτό το πρόγραμμα περιήγησης δεν υποστηρίζει τη σειριακή θύρα ιστού. Ανοίξτε τη σελίδα σε υπολογιστή με πρόσφατη έκδοση Chrome ή Edge, ή κατεβάστε ένα αρχείο υλικολογισμικού παρακάτω και εγγράψτε το με το esptool.",
        notAllowed: "Η σειριακή θύρα ιστού λειτουργεί μόνο σε σελίδες HTTPS και στο localhost.",
        notes: [
          "Το παράθυρο εγγραφής είναι στα αγγλικά. Το {i}Erase device{/i} σβήνει όλη τη Flash: επιλέξτε το σε νέα πλακέτα ή όταν θέλετε να διαγράψετε το αποθηκευμένο Wi-Fi και τις ρυθμίσεις της πύλης. Αφήστε το ξετσεκαρισμένο αν θέλετε μόνο ενημέρωση κρατώντας τις ρυθμίσεις.",
          "Αν η θύρα δεν εμφανίζεται, εγκαταστήστε το πρόγραμμα οδήγησης του τσιπ USB-σειριακής της πλακέτας (CP210x ή CH34x).",
          "Αν δεν συνδέεται, κρατήστε πατημένο το {k}BOOT{/k} και πατήστε {k}RESET{/k} (ή ξαναβάλτε το καλώδιο) ώστε το τσιπ να μπει σε λειτουργία λήψης, και δοκιμάστε ξανά. Πατήστε {k}RESET{/k} μόλις τελειώσει η εγγραφή.",
        ],
        chipsTitle: "Υποστηριζόμενα τσιπ και λήψεις",
        colChip: "Τσιπ",
        colApp: "Πακέτο ενημέρωσης (OTA μέσω ιστού)",
        colFactory: "Πλήρης εικόνα (esptool)",
        chipsLoading: "Φόρτωση…",
        chipsNote:
          "Το υλικολογισμικό είναι χτισμένο για Flash 4 MB. Οι εκδόσεις ESP32-S3, S31, C3, C6, C61 και C5 περιλαμβάνουν ρύθμιση μέσω Bluetooth· οι εκδόσεις του αρχικού ESP32 και του ESP32-S2 όχι. Το ESP32-P4 δεν έχει δικό του ραδιόφωνο: το Wi-Fi έρχεται από συνεπεξεργαστή ESP32-C6 και αυτή η έκδοση δεν έχει Bluetooth.",
        setupTitle: "Μετά την εγγραφή: σύνδεση στο Wi-Fi",
        setupSteps: [
          "Κατά την εκκίνηση η πλακέτα ανοίγει ένα hotspot με όνομα {c}OIH-Gateway-XXXX{/c}. Συνδεθείτε από το τηλέφωνο και η σελίδα ρύθμισης θα πρέπει να ανοίξει μόνη της. Αν όχι, ανοίξτε το {c}http://192.168.4.1/{/c}.",
          "Επιλέξτε το δίκτυο Wi-Fi και πληκτρολογήστε τον κωδικό. Μπορείτε επίσης να χρησιμοποιήσετε τη ρύθμιση συσκευής στην εφαρμογή 云亿连 / OpenIoTHub (AirKiss ή Bluetooth).",
          "Μόλις η πλακέτα συνδεθεί στον δρομολογητή, η σελίδα διαχείρισης είναι στο {c}http://<device IP>:34323/{/c}. Σαρώστε τον κωδικό QR εκεί με την εφαρμογή για να προσθέσετε αυτή την πύλη.",
        ],
        setupHint: "Κρατήστε πατημένο το {k}BOOT{/k} για 2 δευτερόλεπτα και αφήστε το για να μπείτε ξανά στη ρύθμιση. Κρατήστε το 5 δευτερόλεπτα για επαναφορά εργοστασιακών ρυθμίσεων.",
        otaTitle: "Λειτουργεί ήδη: ενημέρωση μέσω ιστού",
        otaBody:
          "Αν η συσκευή είναι ήδη online, δεν χρειάζεται καλώδιο USB. Κατεβάστε από τον πίνακα πάνω το {b}πακέτο ενημέρωσης{/b} για το τσιπ της, ανοίξτε στη συσκευή το {c}http://<device IP>:34323/ota{/c} και ανεβάστε το αρχείο. Το Wi-Fi και οι ρυθμίσεις της πύλης μένουν. Αν το νέο υλικολογισμικό δεν ξεκινήσει, η συσκευή επιστρέφει στην προηγούμενη έκδοση.",
        esptoolTitle: "Εγγραφή με το esptool",
        esptoolBody:
          "Κατεβάστε την {b}πλήρη εικόνα{/b} του τσιπ και γράψτε την από τη διεύθυνση 0. Εκτείνεται από τον bootloader ως το διαμέρισμα της εφαρμογής και αντικαθιστά την περιοχή ρυθμίσεων ανάμεσά τους, οπότε το αποθηκευμένο Wi-Fi και οι ρυθμίσεις της πύλης διαγράφονται.",
        footerSource: "Πηγή:",
        footerTool: "Στοιχείο εγγραφής:",
        loadError: "Η λίστα υλικολογισμικού δεν φορτώθηκε ({reason}). Ανανεώστε τη σελίδα και δοκιμάστε ξανά.",
        langLabel: "Γλώσσα",
        langAuto: "Γλώσσα συστήματος",
      },
    },
    bn: {
      name: "বাংলা",
      htmlLang: "bn",
      messages: {
        docTitle: "OpenIoTHub গেটওয়ে ফার্মওয়্যার · ব্রাউজারে ESP32 ফ্ল্যাশ করুন",
        docDescription:
          "ব্রাউজার থেকে OpenIoTHub গেটওয়ে ফার্মওয়্যার (gateway-c) একটি ESP32 বোর্ডে ফ্ল্যাশ করুন। কিছু ইনস্টল করতে হবে না।",
        title: "OpenIoTHub গেটওয়ে ফার্মওয়্যার",
        lead:
          "একটি ESP32 বোর্ডকে OpenIoTHub (云亿连) গেটওয়ে বানান, যা আপনার স্থানীয় নেটওয়ার্কের ডিভাইসে পৌঁছাতে পারে। USB দিয়ে কম্পিউটারে লাগিয়ে এই পাতা থেকে ফ্ল্যাশ করুন। কিছু ইনস্টল করতে হবে না।",
        metaLoading: "ফার্মওয়্যারের তথ্য লোড হচ্ছে…",
        metaVersion: "ফার্মওয়্যার {version}",
        metaBuilt: "তৈরি {when}",
        metaCommit: "কমিট",
        metaFail: "ফার্মওয়্যারের তথ্য লোড করা যায়নি",
        installTitle: "ফার্মওয়্যার ফ্ল্যাশ করুন",
        installSteps: [
          "বোর্ডটিকে এমন USB কেবল দিয়ে কম্পিউটারে যুক্ত করুন যা {b}ডেটা পাঠাতে পারে{/b}।",
          "নিচের বোতামে ক্লিক করে তালিকা থেকে বোর্ডের সিরিয়াল পোর্ট বেছে নিন।",
          "পাতাটি চিপ চিনে মিল থাকা ফার্মওয়্যার বেছে নেয়। নির্দেশ অনুসরণ করুন; লিখতে এক-দুই মিনিট লাগে।",
        ],
        btnInstall: "যুক্ত করে ফ্ল্যাশ করুন",
        unsupported:
          "এই ব্রাউজার ওয়েব সিরিয়াল পোর্ট সমর্থন করে না। কম্পিউটারে Chrome বা Edge-এর সাম্প্রতিক সংস্করণে এই পাতা খুলুন, অথবা নিচের ফার্মওয়্যার ফাইল ডাউনলোড করে esptool দিয়ে ফ্ল্যাশ করুন।",
        notAllowed: "ওয়েব সিরিয়াল শুধু HTTPS পাতায় এবং localhost-এ কাজ করে।",
        notes: [
          "ফ্ল্যাশের জানালা ইংরেজিতে। {i}Erase device{/i} পুরো Flash মুছে দেয়: নতুন বোর্ডে বেছে নিন, অথবা সেভ করা Wi-Fi ও গেটওয়ে সেটিং মুছতে চাইলে। শুধু আপডেট করে সেটিং রাখতে চাইলে এটি বেছে নেবেন না।",
          "তালিকায় পোর্ট না দেখালে বোর্ডের USB-টু-সিরিয়াল চিপের (CP210x বা CH34x) ড্রাইভার ইনস্টল করুন।",
          "সংযোগ না হলে {k}BOOT{/k} চেপে ধরে {k}RESET{/k} চাপুন (অথবা কেবল আবার লাগান), যাতে চিপ ডাউনলোড মোডে যায়, তারপর আবার চেষ্টা করুন। লেখা শেষ হলে {k}RESET{/k} চাপুন।",
        ],
        chipsTitle: "সমর্থিত চিপ ও ডাউনলোড",
        colChip: "চিপ",
        colApp: "আপডেট প্যাকেজ (ওয়েব OTA)",
        colFactory: "সম্পূর্ণ ইমেজ (esptool)",
        chipsLoading: "লোড হচ্ছে…",
        chipsNote:
          "ফার্মওয়্যার 4 MB Flash-এর জন্য তৈরি। ESP32-S3, S31, C3, C6, C61 ও C5 বিল্ডে ব্লুটুথ সেটআপ আছে; আসল ESP32 এবং ESP32-S2 বিল্ডে নেই। ESP32-P4-এর নিজস্ব রেডিও নেই: Wi-Fi আসে ESP32-C6 কোপ্রসেসর থেকে, এবং এই বিল্ডে Bluetooth নেই।",
        setupTitle: "ফ্ল্যাশের পর: Wi-Fi-তে যুক্ত হোন",
        setupSteps: [
          "চালু হলে বোর্ড {c}OIH-Gateway-XXXX{/c} নামের একটি হটস্পট খোলে। ফোন থেকে যুক্ত হোন, সেটআপ পাতা নিজে থেকে খুলবে। না খুললে {c}http://192.168.4.1/{/c} খুলুন।",
          "Wi-Fi নেটওয়ার্ক বেছে পাসওয়ার্ড দিন। 云亿连 / OpenIoTHub অ্যাপে ডিভাইস সেটআপ (AirKiss বা ব্লুটুথ)ও ব্যবহার করতে পারেন।",
          "বোর্ড রাউটারে যুক্ত হলে ব্যবস্থাপনা পাতা {c}http://<device IP>:34323/{/c}-এ। এই গেটওয়ে যোগ করতে সেই QR কোড অ্যাপ দিয়ে স্ক্যান করুন।",
        ],
        setupHint: "আবার সেটআপে যেতে {k}BOOT{/k} দুই সেকেন্ড চেপে ছেড়ে দিন। ফ্যাক্টরি রিসেটের জন্য পাঁচ সেকেন্ড চেপে রাখুন।",
        otaTitle: "ইতিমধ্যে চলছে: ওয়েব থেকে আপডেট",
        otaBody:
          "ডিভাইস আগে থেকে অনলাইনে থাকলে USB কেবল লাগবে না। উপরের ছক থেকে তার চিপের {b}আপডেট প্যাকেজ{/b} ডাউনলোড করুন, ডিভাইসে {c}http://<device IP>:34323/ota{/c} খুলে ফাইল আপলোড করুন। Wi-Fi ও গেটওয়ে সেটিং থাকে। নতুন ফার্মওয়্যার চালু না হলে ডিভাইস আগের সংস্করণে ফিরে যায়।",
        esptoolTitle: "esptool দিয়ে ফ্ল্যাশ",
        esptoolBody:
          "চিপের {b}সম্পূর্ণ ইমেজ{/b} ডাউনলোড করে ঠিকানা 0 থেকে লিখুন। এটি বুটলোডার থেকে অ্যাপ পার্টিশন পর্যন্ত যায় এবং মাঝের সেটিং এলাকাও লিখে ফেলে, তাই সেভ করা Wi-Fi ও গেটওয়ে সেটিং মুছে যায়।",
        footerSource: "সোর্স:",
        footerTool: "ফ্ল্যাশের অংশ:",
        loadError: "ফার্মওয়্যারের তালিকা লোড হয়নি ({reason})। পাতা রিফ্রেশ করে আবার চেষ্টা করুন।",
        langLabel: "ভাষা",
        langAuto: "সিস্টেমের ভাষা",
      },
    },
    da: {
      name: "Dansk",
      htmlLang: "da",
      messages: {
        docTitle: "OpenIoTHub-gatewayens firmware · flash en ESP32 i browseren",
        docDescription:
          "Flash OpenIoTHub-gatewayens firmware (gateway-c) til et ESP32-board i browseren. Intet at installere.",
        title: "OpenIoTHub-gatewayens firmware",
        lead:
          "Gør et ESP32-board til en OpenIoTHub-gateway (云亿连), der kan nå enheder på dit lokale netværk. Sæt det til en computer med USB, og flash det fra denne side. Intet at installere.",
        metaLoading: "Indlæser firmwareoplysninger…",
        metaVersion: "Firmware {version}",
        metaBuilt: "bygget {when}",
        metaCommit: "commit",
        metaFail: "Firmwareoplysningerne kunne ikke indlæses",
        installTitle: "Flash firmware",
        installSteps: [
          "Forbind boardet til computeren med et USB-kabel, der {b}kan overføre data{/b}.",
          "Klik på knappen nedenfor, og vælg boardets serielle port på listen.",
          "Siden genkender chippen og vælger den passende firmware. Følg vejledningen; det tager et minut eller to at skrive.",
        ],
        btnInstall: "Forbind og flash",
        unsupported:
          "Denne browser understøtter ikke web-serieporten. Åbn siden på en computer i en aktuel udgave af Chrome eller Edge, eller hent en firmwarefil nedenfor og flash den med esptool.",
        notAllowed: "Web-serieporten virker kun på HTTPS-sider og på localhost.",
        notes: [
          "Flash-vinduet er på engelsk. {i}Erase device{/i} sletter hele Flash: markér det på et nyt board, eller når du vil slette gemt wi-fi og gateway-indstillinger. Lad det være umarkeret, hvis du kun vil opdatere og beholde indstillingerne.",
          "Hvis porten ikke er på listen, skal du installere driveren til boardets USB-til-serie-chip (CP210x eller CH34x).",
          "Hvis der ikke kan oprettes forbindelse, skal du holde {k}BOOT{/k} nede og trykke på {k}RESET{/k} (eller sætte kablet i igen), så chippen går i downloadtilstand, og prøve igen. Tryk på {k}RESET{/k}, når skrivningen er færdig.",
        ],
        chipsTitle: "Understøttede chips og hentninger",
        colChip: "Chip",
        colApp: "Opdateringspakke (web-OTA)",
        colFactory: "Fuldt aftryk (esptool)",
        chipsLoading: "Indlæser…",
        chipsNote:
          "Firmwaren er bygget til 4 MB Flash. Byggene til ESP32-S3, S31, C3, C6, C61 og C5 indeholder Bluetooth-klargøring; byggene til den oprindelige ESP32 og ESP32-S2 gør ikke. ESP32-P4 har ingen egen radio: wi-fi kommer fra en ESP32-C6-coprocessor, og dette byg har ikke Bluetooth.",
        setupTitle: "Efter flash: opret forbindelse til wi-fi",
        setupSteps: [
          "Ved start åbner boardet et hotspot ved navn {c}OIH-Gateway-XXXX{/c}. Forbind telefonen til det, så bør opsætningssiden åbne af sig selv. Ellers åbn {c}http://192.168.4.1/{/c}.",
          "Vælg wi-fi-netværket, og indtast adgangskoden. Du kan også bruge enhedsklargøring i appen 云亿连 / OpenIoTHub (AirKiss eller Bluetooth).",
          "Når boardet er på routeren, ligger administrationssiden på {c}http://<device IP>:34323/{/c}. Scan QR-koden der med appen for at tilføje denne gateway.",
        ],
        setupHint: "Hold {k}BOOT{/k} nede i 2 sekunder, og slip for at gå til opsætning igen. Hold den nede i 5 sekunder for at nulstille til fabriksindstillinger.",
        otaTitle: "Kører allerede: opdater via nettet",
        otaBody:
          "Hvis enheden allerede er online, behøver du ikke et USB-kabel. Hent {b}opdateringspakken{/b} til dens chip i tabellen ovenfor, åbn {c}http://<device IP>:34323/ota{/c} på enheden, og upload filen. Wi-fi og gateway-indstillinger beholdes. Hvis den nye firmware ikke starter, går enheden tilbage til den forrige version.",
        esptoolTitle: "Flash med esptool",
        esptoolBody:
          "Hent det {b}fulde aftryk{/b} til chippen, og skriv det fra adresse 0. Det går fra bootloaderen til app-partitionen og overskriver indstillingsområdet imellem, så gemt wi-fi og gateway-indstillinger slettes.",
        footerSource: "Kilde:",
        footerTool: "Flash-komponent:",
        loadError: "Firmwarelisten kunne ikke indlæses ({reason}). Genindlæs siden, og prøv igen.",
        langLabel: "Sprog",
        langAuto: "Systemsprog",
      },
    },
    nb: {
      name: "Norsk bokmål",
      htmlLang: "nb",
      messages: {
        docTitle: "Fastvaren til OpenIoTHub-gatewayen · flash en ESP32 i nettleseren",
        docDescription:
          "Flash fastvaren til OpenIoTHub-gatewayen (gateway-c) til et ESP32-kort i nettleseren. Ingenting å installere.",
        title: "Fastvaren til OpenIoTHub-gatewayen",
        lead:
          "Gjør et ESP32-kort til en OpenIoTHub-gateway (云亿连) som når enheter i det lokale nettverket. Koble det til en datamaskin med USB, og flash det fra denne siden. Ingenting å installere.",
        metaLoading: "Laster informasjon om fastvaren…",
        metaVersion: "Fastvare {version}",
        metaBuilt: "bygd {when}",
        metaCommit: "commit",
        metaFail: "Kunne ikke laste informasjonen om fastvaren",
        installTitle: "Flash fastvaren",
        installSteps: [
          "Koble kortet til datamaskinen med en USB-kabel som {b}overfører data{/b}.",
          "Klikk på knappen nedenfor, og velg kortets serieport fra listen.",
          "Siden gjenkjenner brikken og velger riktig fastvare. Følg veiledningen; skrivingen tar et minutt eller to.",
        ],
        btnInstall: "Koble til og flash",
        unsupported:
          "Denne nettleseren støtter ikke web-serieporten. Åpne siden på en datamaskin i en oppdatert versjon av Chrome eller Edge, eller last ned en fastvarefil nedenfor og flash den med esptool.",
        notAllowed: "Web-serieporten virker bare på HTTPS-sider og på localhost.",
        notes: [
          "Flash-vinduet er på engelsk. {i}Erase device{/i} sletter hele Flash: huk av på et nytt kort, eller når du vil slette lagret wifi og gateway-innstillinger. La det stå uhuket av hvis du bare vil oppdatere og beholde innstillingene.",
          "Hvis porten ikke står i listen, installer driveren for kortets USB-til-serie-brikke (CP210x eller CH34x).",
          "Hvis det ikke kobler til, hold {k}BOOT{/k} inne og trykk {k}RESET{/k} (eller sett inn kabelen på nytt) slik at brikken går i nedlastingsmodus, og prøv igjen. Trykk {k}RESET{/k} når skrivingen er ferdig.",
        ],
        chipsTitle: "Støttede brikker og nedlastinger",
        colChip: "Brikke",
        colApp: "Oppdateringspakke (web-OTA)",
        colFactory: "Fullt avtrykk (esptool)",
        chipsLoading: "Laster…",
        chipsNote:
          "Fastvaren er bygd for 4 MB Flash. Byggene for ESP32-S3, S31, C3, C6, C61 og C5 har Bluetooth-klargjøring; byggene for den opprinnelige ESP32 og ESP32-S2 har det ikke. ESP32-P4 har ingen egen radio: wifi kommer fra en ESP32-C6-koprosessor, og dette bygget har ikke Bluetooth.",
        setupTitle: "Etter flashing: koble til wifi",
        setupSteps: [
          "Ved oppstart åpner kortet et tilgangspunkt som heter {c}OIH-Gateway-XXXX{/c}. Koble til med telefonen, så skal oppsettsiden åpne seg selv. Hvis ikke, åpne {c}http://192.168.4.1/{/c}.",
          "Velg wifi-nettet og skriv inn passordet. Du kan også bruke enhetsoppsett i appen 云亿连 / OpenIoTHub (AirKiss eller Bluetooth).",
          "Når kortet er på ruteren, ligger administrasjonssiden på {c}http://<device IP>:34323/{/c}. Skann QR-koden der med appen for å legge til denne gatewayen.",
        ],
        setupHint: "Hold {k}BOOT{/k} inne i 2 sekunder og slipp for å gå til oppsett igjen. Hold i 5 sekunder for å tilbakestille til fabrikkinnstillinger.",
        otaTitle: "Kjører allerede: oppdater via nettet",
        otaBody:
          "Hvis enheten allerede er på nettet, trengs ingen USB-kabel. Last ned {b}oppdateringspakken{/b} for brikken dens i tabellen over, åpne {c}http://<device IP>:34323/ota{/c} på enheten og last opp filen. Wifi og gateway-innstillinger beholdes. Hvis den nye fastvaren ikke starter, går enheten tilbake til forrige versjon.",
        esptoolTitle: "Flash med esptool",
        esptoolBody:
          "Last ned det {b}fulle avtrykket{/b} for brikken og skriv det fra adresse 0. Det går fra oppstartslasteren til app-partisjonen og overskriver innstillingsområdet imellom, så lagret wifi og gateway-innstillinger slettes.",
        footerSource: "Kilde:",
        footerTool: "Flash-komponent:",
        loadError: "Fastvarelisten kunne ikke lastes ({reason}). Last siden på nytt og prøv igjen.",
        langLabel: "Språk",
        langAuto: "Systemspråk",
      },
    },
    fi: {
      name: "Suomi",
      htmlLang: "fi",
      messages: {
        docTitle: "OpenIoTHub-yhdyskäytävän laiteohjelmisto · flashaa ESP32 selaimessa",
        docDescription:
          "Flashaa OpenIoTHub-yhdyskäytävän laiteohjelmisto (gateway-c) ESP32-levylle selaimessa. Mitään ei tarvitse asentaa.",
        title: "OpenIoTHub-yhdyskäytävän laiteohjelmisto",
        lead:
          "Tee ESP32-levystä OpenIoTHub-yhdyskäytävä (云亿连), jolla pääset lähiverkon laitteisiin. Liitä se USB:llä tietokoneeseen ja flashaa se tältä sivulta. Mitään ei tarvitse asentaa.",
        metaLoading: "Ladataan laiteohjelmiston tietoja…",
        metaVersion: "Laiteohjelmisto {version}",
        metaBuilt: "koottu {when}",
        metaCommit: "commit",
        metaFail: "Laiteohjelmiston tietoja ei voitu ladata",
        installTitle: "Flashaa laiteohjelmisto",
        installSteps: [
          "Liitä levy tietokoneeseen USB-kaapelilla, joka {b}siirtää dataa{/b}.",
          "Napsauta alla olevaa painiketta ja valitse luettelosta levyn sarjaportti.",
          "Sivu tunnistaa piirin ja valitsee sitä vastaavan laiteohjelmiston. Seuraa ohjeita; kirjoittaminen kestää minuutin tai kaksi.",
        ],
        btnInstall: "Yhdistä ja flashaa",
        unsupported:
          "Tämä selain ei tue webin sarjaporttia. Avaa sivu tietokoneella Chromen tai Edgen tuoreella versiolla, tai lataa alta laiteohjelmistotiedosto ja flashaa se esptoolilla.",
        notAllowed: "Webin sarjaportti toimii vain HTTPS-sivuilla ja localhostissa.",
        notes: [
          "Flashausikkuna on englanniksi. {i}Erase device{/i} tyhjentää koko Flash-muistin: valitse se uudella levyllä tai kun haluat poistaa tallennetun Wi-Fin ja yhdyskäytävän asetukset. Jätä se valitsematta, jos haluat vain päivittää ja säilyttää asetukset.",
          "Jos porttia ei näy luettelossa, asenna levyn USB-sarja-piirin (CP210x tai CH34x) ohjain.",
          "Jos yhteys ei muodostu, pidä {k}BOOT{/k} painettuna ja paina {k}RESET{/k} (tai kytke kaapeli uudelleen), jotta piiri siirtyy lataustilaan, ja yritä uudelleen. Paina {k}RESET{/k}, kun kirjoitus on valmis.",
        ],
        chipsTitle: "Tuetut piirit ja lataukset",
        colChip: "Piiri",
        colApp: "Päivityspaketti (verkko-OTA)",
        colFactory: "Täydellinen näköistiedosto (esptool)",
        chipsLoading: "Ladataan…",
        chipsNote:
          "Laiteohjelmisto on koottu 4 MB:n Flashille. ESP32-S3-, S31-, C3-, C6-, C61- ja C5-koonnokset sisältävät Bluetooth-käyttöönoton; alkuperäisen ESP32:n ja ESP32-S2:n koonnokset eivät. ESP32-P4:llä ei ole omaa radiota: Wi-Fi tulee ESP32-C6-apuprosessorilta, eikä tässä koonnoksessa ole Bluetoothia.",
        setupTitle: "Flashauksen jälkeen: yhdistä Wi-Fiin",
        setupSteps: [
          "Käynnistyessään levy avaa tukiaseman nimeltä {c}OIH-Gateway-XXXX{/c}. Yhdistä siihen puhelimella, niin asetussivun pitäisi avautua itsestään. Jos ei, avaa {c}http://192.168.4.1/{/c}.",
          "Valitse Wi-Fi-verkko ja kirjoita salasana. Voit käyttää myös laitteen käyttöönottoa 云亿连 / OpenIoTHub -sovelluksessa (AirKiss tai Bluetooth).",
          "Kun levy on reitittimessä, hallintasivu on osoitteessa {c}http://<device IP>:34323/{/c}. Skannaa sivun QR-koodi sovelluksella lisätäksesi tämän yhdyskäytävän.",
        ],
        setupHint: "Pidä {k}BOOT{/k} painettuna 2 sekuntia ja vapauta palataksesi asetuksiin. Pidä sitä 5 sekuntia palauttaaksesi tehdasasetukset.",
        otaTitle: "Jo käynnissä: päivitä verkon kautta",
        otaBody:
          "Jos laite on jo verkossa, USB-kaapelia ei tarvita. Lataa yllä olevasta taulukosta sen piirin {b}päivityspaketti{/b}, avaa laitteessa {c}http://<device IP>:34323/ota{/c} ja lähetä tiedosto. Wi-Fi ja yhdyskäytävän asetukset säilyvät. Jos uusi laiteohjelmisto ei käynnisty, laite palaa edelliseen versioon.",
        esptoolTitle: "Flashaa esptoolilla",
        esptoolBody:
          "Lataa piirin {b}täydellinen näköistiedosto{/b} ja kirjoita se osoitteesta 0. Se ulottuu käynnistyslataimesta sovellusosioon ja kirjoittaa niiden välisen asetalueen päälle, joten tallennettu Wi-Fi ja yhdyskäytävän asetukset poistuvat.",
        footerSource: "Lähde:",
        footerTool: "Flashausosa:",
        loadError: "Laiteohjelmistoluetteloa ei voitu ladata ({reason}). Päivitä sivu ja yritä uudelleen.",
        langLabel: "Kieli",
        langAuto: "Järjestelmän kieli",
      },
    },
    hu: {
      name: "Magyar",
      htmlLang: "hu",
      messages: {
        docTitle: "OpenIoTHub-átjáró firmware · ESP32 írása a böngészőben",
        docDescription:
          "Írja az OpenIoTHub-átjáró firmware-jét (gateway-c) egy ESP32 lapkára a böngészőből. Semmit sem kell telepíteni.",
        title: "OpenIoTHub-átjáró firmware",
        lead:
          "Változtasson egy ESP32 lapkát OpenIoTHub-átjáróvá (云亿连), amellyel eléri a helyi hálózat eszközeit. Csatlakoztassa USB-n egy számítógéphez, és írja fel erről az oldalról. Semmit sem kell telepíteni.",
        metaLoading: "A firmware adatainak betöltése…",
        metaVersion: "Firmware {version}",
        metaBuilt: "készült {when}",
        metaCommit: "commit",
        metaFail: "A firmware adatait nem sikerült betölteni",
        installTitle: "Firmware írása",
        installSteps: [
          "Csatlakoztassa a lapkát a számítógéphez olyan USB-kábellel, amely {b}adatot visz át{/b}.",
          "Kattintson az alábbi gombra, és válassza ki a listából a lapka soros portját.",
          "Az oldal felismeri a chipet, és kiválasztja a hozzá illő firmware-t. Kövesse az utasításokat; az írás egy-két percig tart.",
        ],
        btnInstall: "Csatlakozás és írás",
        unsupported:
          "Ez a böngésző nem támogatja a webes soros portot. Nyissa meg az oldalt számítógépen a Chrome vagy az Edge friss változatában, vagy töltse le alább a firmware-fájlt, és írja fel az esptool programmal.",
        notAllowed: "A webes soros port csak HTTPS-oldalakon és a localhoston működik.",
        notes: [
          "Az írási ablak angol nyelvű. Az {i}Erase device{/i} a teljes Flash-t törli: jelölje be új lapkán, vagy ha törölni szeretné a mentett Wi-Fit és az átjáró beállításait. Ne jelölje be, ha csak frissíteni akar, és meg szeretné tartani a beállításokat.",
          "Ha a port nincs a listában, telepítse a lapka USB–soros chipjének (CP210x vagy CH34x) illesztőprogramját.",
          "Ha nem kapcsolódik, tartsa lenyomva a {k}BOOT{/k} gombot, és nyomja meg a {k}RESET{/k} gombot (vagy dugja vissza a kábelt), hogy a chip letöltési módba lépjen, majd próbálja újra. Az írás végén nyomja meg a {k}RESET{/k} gombot.",
        ],
        chipsTitle: "Támogatott chipek és letöltések",
        colChip: "Chip",
        colApp: "Frissítőcsomag (webes OTA)",
        colFactory: "Teljes kép (esptool)",
        chipsLoading: "Betöltés…",
        chipsNote:
          "A firmware 4 MB-os Flash-re készült. Az ESP32-S3, S31, C3, C6, C61 és C5 változat tartalmaz Bluetooth-beállítást; az eredeti ESP32 és az ESP32-S2 változat nem. Az ESP32-P4-nek nincs saját rádiója: a Wi-Fi egy ESP32-C6 társprocesszortól jön, és ebben a változatban nincs Bluetooth.",
        setupTitle: "Írás után: csatlakozás a Wi-Fi-hez",
        setupSteps: [
          "Induláskor a lapka egy {c}OIH-Gateway-XXXX{/c} nevű hotspotot nyit. Csatlakozzon rá a telefonnal, és a beállítóoldal magától megnyílik. Ha nem, nyissa meg a {c}http://192.168.4.1/{/c} címet.",
          "Válassza ki a Wi-Fi-hálózatot, és írja be a jelszót. Használhatja az eszközbeállítást is a 云亿连 / OpenIoTHub alkalmazásban (AirKiss vagy Bluetooth).",
          "Ha a lapka a routeren van, a kezelőoldal a {c}http://<device IP>:34323/{/c} címen érhető el. Olvassa be az ottani QR-kódot az alkalmazással az átjáró hozzáadásához.",
        ],
        setupHint: "Tartsa lenyomva a {k}BOOT{/k} gombot 2 másodpercig, majd engedje el, hogy újra a beállításba lépjen. 5 másodpercig lenyomva tartva visszaállítja a gyári állapotot.",
        otaTitle: "Már fut: frissítés a weben",
        otaBody:
          "Ha az eszköz már online, nincs szükség USB-kábelre. Töltse le a fenti táblázatból a chipjéhez tartozó {b}frissítőcsomagot{/b}, nyissa meg az eszközön a {c}http://<device IP>:34323/ota{/c} címet, és töltse fel a fájlt. A Wi-Fi és az átjáró beállításai megmaradnak. Ha az új firmware nem indul el, az eszköz visszaáll az előző verzióra.",
        esptoolTitle: "Írás az esptool programmal",
        esptoolBody:
          "Töltse le a chip {b}teljes képét{/b}, és írja fel a 0 címtől. A rendszerbetöltőtől az alkalmazáspartícióig tart, és felülírja a köztes beállítási területet, ezért a mentett Wi-Fi és az átjáró beállításai törlődnek.",
        footerSource: "Forrás:",
        footerTool: "Íróösszetevő:",
        loadError: "A firmware-lista nem tölthető be ({reason}). Frissítse az oldalt, és próbálja újra.",
        langLabel: "Nyelv",
        langAuto: "A rendszer nyelve",
      },
    },
    ms: {
      name: "Bahasa Melayu",
      htmlLang: "ms",
      messages: {
        docTitle: "Perisian tegar get laluan OpenIoTHub · flash ESP32 dalam pelayar",
        docDescription:
          "Flash perisian tegar get laluan OpenIoTHub (gateway-c) ke papan ESP32 daripada pelayar. Tiada apa yang perlu dipasang.",
        title: "Perisian tegar get laluan OpenIoTHub",
        lead:
          "Jadikan papan ESP32 sebagai get laluan OpenIoTHub (云亿连) yang mencapai peranti dalam rangkaian tempatan anda. Sambungkan melalui USB ke komputer dan flash daripada halaman ini. Tiada apa yang perlu dipasang.",
        metaLoading: "Memuatkan maklumat perisian tegar…",
        metaVersion: "Perisian tegar {version}",
        metaBuilt: "dibina {when}",
        metaCommit: "commit",
        metaFail: "Maklumat perisian tegar tidak dapat dimuatkan",
        installTitle: "Flash perisian tegar",
        installSteps: [
          "Sambungkan papan ke komputer dengan kabel USB yang {b}boleh menghantar data{/b}.",
          "Klik butang di bawah dan pilih port bersiri papan daripada senarai.",
          "Halaman ini mengenali cip dan memilih perisian tegar yang sepadan. Ikut arahan; penulisan mengambil masa satu atau dua minit.",
        ],
        btnInstall: "Sambung dan flash",
        unsupported:
          "Pelayar ini tidak menyokong port bersiri web. Buka halaman ini pada komputer dengan Chrome atau Edge versi terkini, atau muat turun fail perisian tegar di bawah dan flash dengan esptool.",
        notAllowed: "Port bersiri web hanya berfungsi pada halaman HTTPS dan pada localhost.",
        notes: [
          "Tetingkap flash dalam bahasa Inggeris. {i}Erase device{/i} memadamkan seluruh Flash: tandakan pada papan baharu, atau apabila anda mahu memadamkan Wi-Fi dan tetapan get laluan yang disimpan. Biarkan tidak ditandakan jika anda hanya mahu mengemas kini dan mengekalkan tetapan.",
          "Jika port tidak muncul, pasang pemacu cip USB-ke-bersiri papan (CP210x atau CH34x).",
          "Jika tidak dapat bersambung, tahan {k}BOOT{/k} dan tekan {k}RESET{/k} (atau cabut dan pasang semula kabel) supaya cip masuk ke mod muat turun, kemudian cuba lagi. Tekan {k}RESET{/k} selepas penulisan selesai.",
        ],
        chipsTitle: "Cip yang disokong dan muat turun",
        colChip: "Cip",
        colApp: "Pakej kemas kini (OTA web)",
        colFactory: "Imej penuh (esptool)",
        chipsLoading: "Memuatkan…",
        chipsNote:
          "Perisian tegar dibina untuk Flash 4 MB. Binaan ESP32-S3, S31, C3, C6, C61 dan C5 mengandungi penyediaan Bluetooth; binaan ESP32 asal dan ESP32-S2 tidak. ESP32-P4 tiada radio sendiri: Wi-Fi datang daripada koprosesor ESP32-C6, dan binaan ini tiada Bluetooth.",
        setupTitle: "Selepas flash: sambung ke Wi-Fi",
        setupSteps: [
          "Apabila dihidupkan, papan membuka hotspot bernama {c}OIH-Gateway-XXXX{/c}. Sambungkan telefon kepadanya dan halaman persediaan sepatutnya terbuka sendiri. Jika tidak, buka {c}http://192.168.4.1/{/c}.",
          "Pilih rangkaian Wi-Fi dan masukkan kata laluannya. Anda juga boleh menggunakan persediaan peranti dalam apl 云亿连 / OpenIoTHub (AirKiss atau Bluetooth).",
          "Setelah papan bersambung ke penghala, halaman pentadbiran ada di {c}http://<device IP>:34323/{/c}. Imbas kod QR di situ dengan apl untuk menambah get laluan ini.",
        ],
        setupHint: "Tahan {k}BOOT{/k} selama 2 saat lalu lepaskan untuk masuk ke persediaan semula. Tahan 5 saat untuk tetapan semula kilang.",
        otaTitle: "Sudah berjalan: kemas kini melalui web",
        otaBody:
          "Jika peranti sudah dalam talian, kabel USB tidak diperlukan. Muat turun {b}pakej kemas kini{/b} untuk cipnya daripada jadual di atas, buka {c}http://<device IP>:34323/ota{/c} pada peranti dan muat naik fail itu. Wi-Fi dan tetapan get laluan dikekalkan. Jika perisian tegar baharu gagal dimulakan, peranti kembali ke versi sebelumnya.",
        esptoolTitle: "Flash dengan esptool",
        esptoolBody:
          "Muat turun {b}imej penuh{/b} untuk cip itu dan tulis pada alamat 0. Ia merangkumi pemuat but hingga partition aplikasi dan menulis ganti kawasan tetapan di antaranya, jadi Wi-Fi serta tetapan get laluan yang disimpan dipadamkan.",
        footerSource: "Sumber:",
        footerTool: "Komponen flash:",
        loadError: "Senarai perisian tegar tidak dapat dimuatkan ({reason}). Muat semula halaman dan cuba lagi.",
        langLabel: "Bahasa",
        langAuto: "Bahasa sistem",
      },
    },
    is: {
      name: "Íslenska",
      htmlLang: "is",
      messages: {
        docTitle: "Fastbúnaður OpenIoTHub-gáttar · flasha ESP32 í vafranum",
        docDescription:
          "Flashaðu fastbúnað OpenIoTHub-gáttarinnar (gateway-c) á ESP32-borð í vafranum. Ekkert þarf að setja upp.",
        title: "Fastbúnaður OpenIoTHub-gáttar",
        lead:
          "Breyttu ESP32-borði í OpenIoTHub-gátt (云亿连) sem nær í tæki á staðarnetinu þínu. Tengdu það með USB við tölvu og flashaðu af þessari síðu. Ekkert þarf að setja upp.",
        metaLoading: "Hleð upplýsingum um fastbúnað…",
        metaVersion: "Fastbúnaður {version}",
        metaBuilt: "smíðað {when}",
        metaCommit: "commit",
        metaFail: "Ekki tókst að hlaða upplýsingum um fastbúnaðinn",
        installTitle: "Flasha fastbúnað",
        installSteps: [
          "Tengdu borðið við tölvuna með USB-snúru sem {b}flytur gögn{/b}.",
          "Smelltu á hnappinn hér að neðan og veldu raðtengi borðsins af listanum.",
          "Síðan þekkir flöguna og velur samsvarandi fastbúnað. Fylgdu leiðbeiningunum; skrifunin tekur eina til tvær mínútur.",
        ],
        btnInstall: "Tengja og flasha",
        unsupported:
          "Þessi vafri styður ekki raðtengi vefsins. Opnaðu síðuna á tölvu í nýlegri útgáfu af Chrome eða Edge, eða sæktu fastbúnaðarskrá hér að neðan og flashaðu henni með esptool.",
        notAllowed: "Raðtengi vefsins virkar aðeins á HTTPS-síðum og á localhost.",
        notes: [
          "Flash-glugginn er á ensku. {i}Erase device{/i} eyðir öllu Flash-minninu: merktu við á nýju borði, eða þegar þú vilt eyða vistuðu Wi-Fi og stillingum gáttarinnar. Láttu það ómerkt ef þú vilt aðeins uppfæra og halda stillingunum.",
          "Ef tengið er ekki á listanum skaltu setja upp rekilinn fyrir USB-í-raðtengi-flögu borðsins (CP210x eða CH34x).",
          "Ef tenging tekst ekki, haltu {k}BOOT{/k} inni og ýttu á {k}RESET{/k} (eða stingdu snúrunni aftur í) svo flagan fari í niðurhalsstillingu, og reyndu aftur. Ýttu á {k}RESET{/k} þegar skrifuninni er lokið.",
        ],
        chipsTitle: "Studdar flögur og niðurhal",
        colChip: "Flaga",
        colApp: "Uppfærslupakki (OTA á vef)",
        colFactory: "Heilmynd (esptool)",
        chipsLoading: "Hleð…",
        chipsNote:
          "Fastbúnaðurinn er smíðaður fyrir 4 MB Flash. Útgáfur fyrir ESP32-S3, S31, C3, C6, C61 og C5 innihalda Bluetooth-uppsetningu; útgáfurnar fyrir upprunalega ESP32 og ESP32-S2 gera það ekki. ESP32-P4 hefur ekki eigin útvarp: Wi-Fi kemur frá ESP32-C6-hjálpargjörva og þessi útgáfa hefur ekki Bluetooth.",
        setupTitle: "Eftir flash: tengjast Wi-Fi",
        setupSteps: [
          "Við ræsingu opnar borðið aðgangsstað sem heitir {c}OIH-Gateway-XXXX{/c}. Tengdu símann við hann og uppsetningarsíðan ætti að opnast af sjálfu sér. Annars opnaðu {c}http://192.168.4.1/{/c}.",
          "Veldu Wi-Fi-netið og sláðu inn lykilorðið. Þú getur líka notað uppsetningu tækis í appinu 云亿连 / OpenIoTHub (AirKiss eða Bluetooth).",
          "Þegar borðið er á beininum er stjórnsíðan á {c}http://<device IP>:34323/{/c}. Skannaðu QR-kóðann þar með appinu til að bæta við þessari gátt.",
        ],
        setupHint: "Haltu {k}BOOT{/k} inni í 2 sekúndur og slepptu til að fara aftur í uppsetningu. Haltu í 5 sekúndur til að endurstilla á verksmiðjustillingar.",
        otaTitle: "Þegar í gangi: uppfæra í gegnum vefinn",
        otaBody:
          "Ef tækið er þegar á netinu þarf ekki USB-snúru. Sæktu {b}uppfærslupakkann{/b} fyrir flöguna úr töflunni hér að ofan, opnaðu {c}http://<device IP>:34323/ota{/c} á tækinu og hladdu skránni upp. Wi-Fi og stillingar gáttarinnar haldast. Ef nýi fastbúnaðurinn fer ekki í gang fer tækið aftur í fyrri útgáfu.",
        esptoolTitle: "Flasha með esptool",
        esptoolBody:
          "Sæktu {b}heilmyndina{/b} fyrir flöguna og skrifaðu hana frá vistfangi 0. Hún nær frá ræsihleðslunni að forritsskiptingunni og skrifar yfir stillingasvæðið á milli, svo vistað Wi-Fi og stillingar gáttarinnar eyðast.",
        footerSource: "Uppruni:",
        footerTool: "Flash-hluti:",
        loadError: "Ekki tókst að hlaða fastbúnaðarlistanum ({reason}). Endurhladdu síðuna og reyndu aftur.",
        langLabel: "Tungumál",
        langAuto: "Tungumál kerfisins",
      },
    },
    et: {
      name: "Eesti",
      htmlLang: "et",
      messages: {
        docTitle: "OpenIoTHubi lüüsi püsivara · kirjuta ESP32 brauseris",
        docDescription:
          "Kirjuta OpenIoTHubi lüüsi püsivara (gateway-c) ESP32-plaadile brauseris. Midagi ei pea paigaldama.",
        title: "OpenIoTHubi lüüsi püsivara",
        lead:
          "Tee ESP32-plaadist OpenIoTHubi lüüs (云亿连), millega pääsed kohaliku võrgu seadmeteni. Ühenda see USB-ga arvutiga ja kirjuta püsivara sellelt lehelt. Midagi ei pea paigaldama.",
        metaLoading: "Püsivara andmete laadimine…",
        metaVersion: "Püsivara {version}",
        metaBuilt: "ehitatud {when}",
        metaCommit: "commit",
        metaFail: "Püsivara andmeid ei õnnestunud laadida",
        installTitle: "Kirjuta püsivara",
        installSteps: [
          "Ühenda plaat arvutiga USB-kaabliga, mis {b}edastab andmeid{/b}.",
          "Klõpsa allolevat nuppu ja vali loendist plaadi jadaport.",
          "Leht tunneb kiibi ära ja valib sobiva püsivara. Järgi juhiseid; kirjutamine võtab minuti või kaks.",
        ],
        btnInstall: "Ühenda ja kirjuta",
        unsupported:
          "See brauser ei toeta veebi jadaporti. Ava leht arvutis Chrome’i või Edge’i värske versiooniga või laadi alt püsivarafail alla ja kirjuta see esptooliga.",
        notAllowed: "Veebi jadaport töötab ainult HTTPS-lehtedel ja localhostis.",
        notes: [
          "Kirjutamisaken on inglise keeles. {i}Erase device{/i} kustutab kogu Flashi: märgi see uuel plaadil või kui tahad kustutada salvestatud Wi-Fi ja lüüsi sätted. Jäta märkimata, kui tahad ainult uuendada ja sätted alles jätta.",
          "Kui porti loendis pole, paigalda plaadi USB-jada-kiibi (CP210x või CH34x) draiver.",
          "Kui ühendust ei teki, hoia {k}BOOT{/k} all ja vajuta {k}RESET{/k} (või ühenda kaabel uuesti), et kiip läheks allalaadimisrežiimi, ja proovi uuesti. Vajuta pärast kirjutamist {k}RESET{/k}.",
        ],
        chipsTitle: "Toetatud kiibid ja allalaadimised",
        colChip: "Kiip",
        colApp: "Uuenduspakett (veebi-OTA)",
        colFactory: "Täispilt (esptool)",
        chipsLoading: "Laadimine…",
        chipsNote:
          "Püsivara on ehitatud 4 MB Flashi jaoks. ESP32-S3, S31, C3, C6, C61 ja C5 järgud sisaldavad Bluetoothi seadistust; algse ESP32 ja ESP32-S2 järgud mitte. ESP32-P4-l ei ole oma raadiot: Wi-Fi tuleb ESP32-C6 kaasprotsessorilt ja selles järgus ei ole Bluetoothi.",
        setupTitle: "Pärast kirjutamist: ühendu Wi-Figa",
        setupSteps: [
          "Käivitumisel avab plaat pääsupunkti nimega {c}OIH-Gateway-XXXX{/c}. Ühenda telefon sellega ja seadistusleht peaks ise avanema. Kui ei, ava {c}http://192.168.4.1/{/c}.",
          "Vali Wi-Fi-võrk ja sisesta parool. Võid kasutada ka seadme seadistust rakenduses 云亿连 / OpenIoTHub (AirKiss või Bluetooth).",
          "Kui plaat on ruuteris, on haldusleht aadressil {c}http://<device IP>:34323/{/c}. Skanni sealne QR-kood rakendusega, et see lüüs lisada.",
        ],
        setupHint: "Hoia {k}BOOT{/k} 2 sekundit all ja vabasta, et seadistusse tagasi minna. Hoia 5 sekundit, et taastada tehasesätted.",
        otaTitle: "Juba töötab: uuenda veebi kaudu",
        otaBody:
          "Kui seade on juba võrgus, pole USB-kaablit vaja. Laadi ülaltoodud tabelist selle kiibi {b}uuenduspakett{/b}, ava seadmes {c}http://<device IP>:34323/ota{/c} ja laadi fail üles. Wi-Fi ja lüüsi sätted jäävad alles. Kui uus püsivara ei käivitu, läheb seade tagasi eelmisele versioonile.",
        esptoolTitle: "Kirjuta esptooliga",
        esptoolBody:
          "Laadi kiibi {b}täispilt{/b} alla ja kirjuta see aadressilt 0. See ulatub alglaadurist rakenduse partitsioonini ja kirjutab nendevahelise sätete ala üle, nii et salvestatud Wi-Fi ja lüüsi sätted kustutatakse.",
        footerSource: "Lähtekood:",
        footerTool: "Kirjutamise komponent:",
        loadError: "Püsivara loendit ei õnnestunud laadida ({reason}). Värskenda lehte ja proovi uuesti.",
        langLabel: "Keel",
        langAuto: "Süsteemi keel",
      },
    },
    sk: {
      name: "Slovenčina",
      htmlLang: "sk",
      messages: {
        docTitle: "Firmware brány OpenIoTHub · zápis ESP32 v prehliadači",
        docDescription:
          "Nahrajte firmware brány OpenIoTHub (gateway-c) na dosku ESP32 v prehliadači. Nič netreba inštalovať.",
        title: "Firmware brány OpenIoTHub",
        lead:
          "Urobte z dosky ESP32 bránu OpenIoTHub (云亿连), cez ktorú sa dostanete k zariadeniam v miestnej sieti. Pripojte ju cez USB k počítaču a nahrajte firmware z tejto stránky. Nič netreba inštalovať.",
        metaLoading: "Načítavajú sa informácie o firmvéri…",
        metaVersion: "Firmware {version}",
        metaBuilt: "zostavené {when}",
        metaCommit: "commit",
        metaFail: "Informácie o firmvéri sa nepodarilo načítať",
        installTitle: "Nahrať firmware",
        installSteps: [
          "Pripojte dosku k počítaču káblom USB, ktorý {b}prenáša dáta{/b}.",
          "Kliknite na tlačidlo nižšie a zo zoznamu vyberte sériový port dosky.",
          "Stránka rozpozná čip a vyberie zodpovedajúci firmware. Postupujte podľa pokynov; zápis trvá minútu alebo dve.",
        ],
        btnInstall: "Pripojiť a nahrať",
        unsupported:
          "Tento prehliadač nepodporuje webový sériový port. Otvorte stránku na počítači v aktuálnej verzii Chrome alebo Edge, alebo si stiahnite súbor firmvéru nižšie a nahrajte ho pomocou esptool.",
        notAllowed: "Webový sériový port funguje len na stránkach HTTPS a na localhost.",
        notes: [
          "Okno zápisu je po anglicky. {i}Erase device{/i} vymaže celú pamäť Flash: zaškrtnite ho pri novej doske, alebo keď chcete vymazať uloženú Wi-Fi a nastavenia brány. Nezaškrtávajte ho, ak chcete len aktualizovať a nastavenia ponechať.",
          "Ak port v zozname nie je, nainštalujte ovládač USB-sériového čipu dosky (CP210x alebo CH34x).",
          "Ak sa nepripojí, podržte {k}BOOT{/k} a stlačte {k}RESET{/k} (alebo kábel znova zapojte), aby čip prešiel do režimu sťahovania, a skúste to znova. Po dokončení zápisu stlačte {k}RESET{/k}.",
        ],
        chipsTitle: "Podporované čipy a súbory",
        colChip: "Čip",
        colApp: "Aktualizačný balík (webové OTA)",
        colFactory: "Úplný obraz (esptool)",
        chipsLoading: "Načítava sa…",
        chipsNote:
          "Firmware je zostavený pre 4 MB Flash. Zostavenia ESP32-S3, S31, C3, C6, C61 a C5 obsahujú nastavenie cez Bluetooth; zostavenia pôvodného ESP32 a ESP32-S2 nie. ESP32-P4 nemá vlastné rádio: Wi-Fi zabezpečuje koprocesor ESP32-C6 a toto zostavenie nemá Bluetooth.",
        setupTitle: "Po nahratí: pripojenie k Wi-Fi",
        setupSteps: [
          "Po spustení doska otvorí hotspot s názvom {c}OIH-Gateway-XXXX{/c}. Pripojte sa k nemu telefónom a stránka nastavenia by sa mala otvoriť sama. Ak nie, otvorte {c}http://192.168.4.1/{/c}.",
          "Vyberte sieť Wi-Fi a zadajte heslo. Môžete použiť aj nastavenie zariadenia v aplikácii 云亿连 / OpenIoTHub (AirKiss alebo Bluetooth).",
          "Keď bude doska na smerovači, stránka správy je na {c}http://<device IP>:34323/{/c}. Naskenujte tam QR kód aplikáciou a pridajte túto bránu.",
        ],
        setupHint: "Podržte {k}BOOT{/k} 2 sekundy a pustite, aby ste znova vstúpili do nastavenia. Podržaním na 5 sekúnd obnovíte výrobné nastavenia.",
        otaTitle: "Už beží: aktualizácia cez web",
        otaBody:
          "Ak je zariadenie už online, USB kábel netreba. Stiahnite v tabuľke vyššie {b}aktualizačný balík{/b} pre jeho čip, na zariadení otvorte {c}http://<device IP>:34323/ota{/c} a nahrajte súbor. Wi-Fi a nastavenia brány ostanú. Keď sa nový firmware nespustí, zariadenie sa vráti k predchádzajúcej verzii.",
        esptoolTitle: "Zápis pomocou esptool",
        esptoolBody:
          "Stiahnite {b}úplný obraz{/b} čipu a zapíšte ho od adresy 0. Siaha od zavádzača po oddiel aplikácie a prepíše oblasť nastavení medzi nimi, takže uložená Wi-Fi a nastavenia brány sa vymažú.",
        footerSource: "Zdroj:",
        footerTool: "Súčasť na zápis:",
        loadError: "Zoznam firmvéru sa nepodarilo načítať ({reason}). Obnovte stránku a skúste to znova.",
        langLabel: "Jazyk",
        langAuto: "Jazyk systému",
      },
    },
    hr: {
      name: "Hrvatski",
      htmlLang: "hr",
      messages: {
        docTitle: "Firmware pristupnika OpenIoTHub · zapis ESP32 u pregledniku",
        docDescription:
          "Zapišite firmware pristupnika OpenIoTHub (gateway-c) na pločicu ESP32 u pregledniku. Ništa ne treba instalirati.",
        title: "Firmware pristupnika OpenIoTHub",
        lead:
          "Pretvorite pločicu ESP32 u pristupnik OpenIoTHub (云亿连) kojim dosežete uređaje u lokalnoj mreži. Priključite je USB-om na računalo i zapišite firmware s ove stranice. Ništa ne treba instalirati.",
        metaLoading: "Učitavanje podataka o firmwareu…",
        metaVersion: "Firmware {version}",
        metaBuilt: "izgrađeno {when}",
        metaCommit: "commit",
        metaFail: "Podatke o firmwareu nije bilo moguće učitati",
        installTitle: "Zapis firmwarea",
        installSteps: [
          "Priključite pločicu na računalo USB kabelom koji {b}prenosi podatke{/b}.",
          "Kliknite gumb ispod i s popisa odaberite serijski priključak pločice.",
          "Stranica prepoznaje čip i bira odgovarajući firmware. Slijedite upute; zapis traje minutu ili dvije.",
        ],
        btnInstall: "Povežite i zapišite",
        unsupported:
          "Ovaj preglednik ne podržava web-serijski priključak. Otvorite stranicu na računalu u novijoj inačici Chromea ili Edgea, ili preuzmite datoteku firmwarea ispod i zapišite je esptoolom.",
        notAllowed: "Web-serijski priključak radi samo na HTTPS stranicama i na localhostu.",
        notes: [
          "Prozor zapisa je na engleskome. {i}Erase device{/i} briše cijeli Flash: označite ga na novoj pločici ili kad želite obrisati spremljeni Wi-Fi i postavke pristupnika. Nemojte ga označiti ako samo ažurirate i želite zadržati postavke.",
          "Ako priključka nema na popisu, instalirajte upravljački program USB-serijskog čipa pločice (CP210x ili CH34x).",
          "Ako se ne poveže, držite {k}BOOT{/k} i pritisnite {k}RESET{/k} (ili ponovno priključite kabel) da čip uđe u način preuzimanja, pa pokušajte opet. Nakon zapisa pritisnite {k}RESET{/k}.",
        ],
        chipsTitle: "Podržani čipovi i preuzimanja",
        colChip: "Čip",
        colApp: "Paket ažuriranja (web OTA)",
        colFactory: "Potpuna slika (esptool)",
        chipsLoading: "Učitavanje…",
        chipsNote:
          "Firmware je izgrađen za 4 MB Flasha. Inačice ESP32-S3, S31, C3, C6, C61 i C5 uključuju postavljanje preko Bluetootha; inačice izvornog ESP32 i ESP32-S2 ne. ESP32-P4 nema vlastiti radio: Wi-Fi dolazi od koprocesora ESP32-C6, a ta inačica nema Bluetooth.",
        setupTitle: "Nakon zapisa: spojite se na Wi-Fi",
        setupSteps: [
          "Pri pokretanju pločica otvara pristupnu točku imena {c}OIH-Gateway-XXXX{/c}. Spojite se telefonom i stranica postavljanja trebala bi se sama otvoriti. Ako ne, otvorite {c}http://192.168.4.1/{/c}.",
          "Odaberite Wi-Fi mrežu i unesite lozinku. Možete upotrijebiti i postavljanje uređaja u aplikaciji 云亿连 / OpenIoTHub (AirKiss ili Bluetooth).",
          "Kad je pločica na usmjerivaču, stranica upravljanja je na {c}http://<device IP>:34323/{/c}. Skenirajte tamošnji QR kôd aplikacijom da biste dodali ovaj pristupnik.",
        ],
        setupHint: "Držite {k}BOOT{/k} 2 sekunde i pustite da biste opet ušli u postavljanje. Držite 5 sekundi za vraćanje na tvorničke postavke.",
        otaTitle: "Već radi: ažuriranje preko weba",
        otaBody:
          "Ako je uređaj već na mreži, USB kabel nije potreban. Preuzmite u tablici iznad {b}paket ažuriranja{/b} za njegov čip, na uređaju otvorite {c}http://<device IP>:34323/ota{/c} i prenesite datoteku. Wi-Fi i postavke pristupnika ostaju. Ako se novi firmware ne pokrene, uređaj se vraća na prethodnu inačicu.",
        esptoolTitle: "Zapis pomoću esptoola",
        esptoolBody:
          "Preuzmite {b}potpunu sliku{/b} čipa i zapišite je od adrese 0. Ona seže od bootloadera do particije aplikacije i prepisuje područje postavki između njih, pa se spremljeni Wi-Fi i postavke pristupnika brišu.",
        footerSource: "Izvor:",
        footerTool: "Sastavnica zapisa:",
        loadError: "Popis firmwarea nije bilo moguće učitati ({reason}). Osvježite stranicu i pokušajte ponovno.",
        langLabel: "Jezik",
        langAuto: "Jezik sustava",
      },
    },
    bg: {
      name: "Български",
      htmlLang: "bg",
      messages: {
        docTitle: "Фърмуер на шлюза OpenIoTHub · запис на ESP32 в браузъра",
        docDescription:
          "Запишете фърмуера на шлюза OpenIoTHub (gateway-c) на платка ESP32 в браузъра. Нищо не трябва да се инсталира.",
        title: "Фърмуер на шлюза OpenIoTHub",
        lead:
          "Превърнете платка ESP32 в шлюз OpenIoTHub (云亿连), чрез който стигате до устройствата в локалната мрежа. Свържете я по USB към компютър и запишете фърмуера от тази страница. Нищо не трябва да се инсталира.",
        metaLoading: "Зареждане на сведения за фърмуера…",
        metaVersion: "Фърмуер {version}",
        metaBuilt: "изграден {when}",
        metaCommit: "къмит",
        metaFail: "Сведенията за фърмуера не можаха да се заредят",
        installTitle: "Запис на фърмуера",
        installSteps: [
          "Свържете платката с компютъра чрез USB кабел, който {b}пренася данни{/b}.",
          "Щракнете бутона по-долу и изберете от списъка серийния порт на платката.",
          "Страницата разпознава чипа и избира съответния фърмуер. Следвайте указанията; записът отнема една-две минути.",
        ],
        btnInstall: "Свързване и запис",
        unsupported:
          "Този браузър не поддържа уеб серийния порт. Отворете страницата на компютър с актуална версия на Chrome или Edge, или изтеглете файл с фърмуер по-долу и го запишете с esptool.",
        notAllowed: "Уеб серийният порт работи само на страници HTTPS и на localhost.",
        notes: [
          "Прозорецът за запис е на английски. {i}Erase device{/i} изтрива цялата Flash: отметнете го при нова платка или когато искате да изтриете запазените Wi-Fi и настройките на шлюза. Не го отмятайте, ако искате само да обновите и да запазите настройките.",
          "Ако портът липсва в списъка, инсталирайте драйвера на USB-серийния чип на платката (CP210x или CH34x).",
          "Ако не се свързва, задръжте {k}BOOT{/k} и натиснете {k}RESET{/k} (или включете кабела отново), за да влезе чипът в режим на изтегляне, и опитайте пак. След записа натиснете {k}RESET{/k}.",
        ],
        chipsTitle: "Поддържани чипове и изтегляния",
        colChip: "Чип",
        colApp: "Пакет за обновяване (уеб OTA)",
        colFactory: "Пълен образ (esptool)",
        chipsLoading: "Зареждане…",
        chipsNote:
          "Фърмуерът е изграден за 4 MB Flash. Изгражданията за ESP32-S3, S31, C3, C6, C61 и C5 включват настройка по Bluetooth; изгражданията за оригиналния ESP32 и ESP32-S2 — не. ESP32-P4 няма собствено радио: Wi-Fi идва от копроцесор ESP32-C6 и това изграждане няма Bluetooth.",
        setupTitle: "След записа: свързване към Wi-Fi",
        setupSteps: [
          "При стартиране платката отваря точка за достъп с име {c}OIH-Gateway-XXXX{/c}. Свържете се с нея от телефона и страницата за настройка би трябвало да се отвори сама. Ако не, отворете {c}http://192.168.4.1/{/c}.",
          "Изберете Wi-Fi мрежата и въведете паролата. Може да използвате и настройката на устройство в приложението 云亿连 / OpenIoTHub (AirKiss или Bluetooth).",
          "Когато платката е на рутера, страницата за управление е на {c}http://<device IP>:34323/{/c}. Сканирайте QR кода там с приложението, за да добавите този шлюз.",
        ],
        setupHint: "Задръжте {k}BOOT{/k} 2 секунди и пуснете, за да влезете отново в настройката. Задръжте 5 секунди за връщане към фабричните настройки.",
        otaTitle: "Вече работи: обновяване през уеб",
        otaBody:
          "Ако устройството вече е онлайн, USB кабел не е нужен. Изтеглете от таблицата по-горе {b}пакета за обновяване{/b} за неговия чип, отворете на устройството {c}http://<device IP>:34323/ota{/c} и качете файла. Wi-Fi и настройките на шлюза се запазват. Ако новият фърмуер не стартира, устройството се връща към предишната версия.",
        esptoolTitle: "Запис с esptool",
        esptoolBody:
          "Изтеглете {b}пълния образ{/b} за чипа и го запишете от адрес 0. Той обхваща от програмата за начално зареждане до дяла на приложението и презаписва зоната с настройки между тях, така че запазените Wi-Fi и настройки на шлюза се изтриват.",
        footerSource: "Изходен код:",
        footerTool: "Компонент за запис:",
        loadError: "Списъкът с фърмуер не можа да се зареди ({reason}). Презаредете страницата и опитайте отново.",
        langLabel: "Език",
        langAuto: "Език на системата",
      },
    },
  };

  const order = ["en", "zh", "zh-Hant", "ja", "ko", "es", "pt", "fr", "it", "de", "nl", "pl", "cs", "sk", "hu", "ro", "hr", "sv", "da", "nb", "fi", "is", "et", "el", "ru", "uk", "bg", "ar", "hi", "bn", "id", "ms", "vi", "th", "tr"];

  // 语言标签里取我们支持的那一种。中文先看文字和地区：繁体（Hant、TW、HK、MO）与简体分开，
  // 只有「zh」或简体标记时用简体。其余语言只看主标签，所以 pt-BR 与 pt-PT 都是葡萄牙语。
  // 挪威语的旧标签 no、以及尼诺斯克语 nn，用书面挪威语 nb。
  function match(tag) {
    if (!tag) return null;
    const parts = String(tag).toLowerCase().replace(/_/g, "-").split("-");
    const primary = parts[0];
    if (primary === "zh") {
      const rest = parts.slice(1);
      const hant = ["hant", "tw", "hk", "mo"].some(function (item) { return rest.indexOf(item) !== -1; });
      if (hant && locales["zh-Hant"]) return "zh-Hant";
      return locales.zh ? "zh" : null;
    }
    if ((primary === "no" || primary === "nn") && locales.nb) return "nb";
    return locales[primary] ? primary : null;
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
