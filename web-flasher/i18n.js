// 刷机页面的文案。十种语言：英语、简体中文、繁体中文、日语、韩语、西班牙语、葡萄牙语、法语、德语、俄语。
// 浏览器语言按 navigator.languages 的顺序匹配（en-GB、pt-BR 这类地区变体用对应的语言；
// zh-TW、zh-HK、zh-Hant 用繁体，zh-CN、zh-Hans 用简体），十种都对不上时用英语。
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
        chipsNote: "韌體依 4 MB Flash 編譯。ESP32-S3 / C3 / C6 / C5 的韌體含藍牙配網，初代 ESP32 沒有。",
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
          "펌웨어는 4 MB Flash용으로 빌드되어 있습니다. ESP32-S3 / C3 / C6 / C5에는 블루투스 프로비저닝이 들어 있고, 초기의 ESP32에는 없습니다.",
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
          "Le firmware est compilé pour 4 Mo de Flash. Les versions ESP32-S3, C3, C6 et C5 incluent l'appairage Bluetooth ; celle de l'ESP32 d'origine, non.",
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
          "O firmware é compilado para 4 MB de Flash. As versões ESP32-S3, C3, C6 e C5 incluem a configuração por Bluetooth; a do ESP32 original, não.",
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
          "Прошивка собрана под Flash на 4 МБ. Сборки ESP32-S3, C3, C6 и C5 включают настройку по Bluetooth, сборка исходного ESP32 — нет.",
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
  };

  const order = ["en", "zh", "zh-Hant", "ja", "ko", "es", "pt", "fr", "de", "ru"];

  // 语言标签里取我们支持的那一种。中文先看文字和地区：繁体（Hant、TW、HK、MO）与简体分开，
  // 只有「zh」或简体标记时用简体。其余语言只看主标签，所以 pt-BR 与 pt-PT 都是葡萄牙语。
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
