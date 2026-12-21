// 管理页、配网页、固件升级页共用的文案。
// 五种语言：英语、简体中文、繁体中文、日语、韩语。
// 默认读浏览器的 navigator.languages（跟随系统）；都对不上就用英语。
// 右上角的选择记在 localStorage（oih-gw-lang），「跟随系统」是 auto。
// 设备返回的说明是简体中文。简体界面原样显示；其他语言能对上的换成该语言，对不上再用英语。
var OIH_WEB = (function () {
  var KEY = "oih-gw-lang";
  var mode = null;
  var packs = {
    en: {
      name: "English",
      htmlLang: "en",
      langLabel: "Language",
      langAuto: "System language",
      title: "OpenIoTHub gateway",
      docTitle: "OpenIoTHub gateway",
      docTitleOta: "Firmware update · OpenIoTHub gateway",
      docTitlePortal: "Set up the OpenIoTHub gateway",
      qrAlt: "QR code to add this gateway",
      qrWarn: "Keep this QR code private. Do not screenshot or share it with others, or unauthorized users may access your gateway.",
      qrShow: "Show QR code",
      qrHide: "Hide QR code",
      tipLead: "Use ",
      appName: "云亿连",
      tipMid: " (install it from an app store, or open this link on a phone) to scan the QR code above and add this gateway. Then add a host, and add a port under that host, to reach the target.",
      cfgTitle: "Configuration",
      cfgHelp: "Get a new configuration from the server and log in. Switching to another saved configuration logs out of the current one but keeps it in the list.",
      loading: "Loading…",
      cfgEmpty: "No saved configuration yet",
      cfgCloud: "Get a configuration from the server and log in",
      cfgClouding: "Requesting a configuration from the server…",
      tokTitle: "Add a gateway token",
      tokPh: "Paste the gateway token (JWT) issued by the server",
      tokSave: "Save and log in",
      netTitle: "Network",
      wifiManual: "Or type the Wi-Fi name",
      wifiPass: "New Wi-Fi password (leave empty for an open network)",
      wifiScan: "Scan nearby Wi-Fi",
      wifiSave: "Save Wi-Fi and restart",
      wifiForget: "Set up Wi-Fi again",
      otaLink: "Firmware update / factory reset",
      reboot: "Restart",
      noLogin: "Not logged in. Choose a saved configuration above, or get one from the server.",
      badgeCurrent: "Current",
      badgeOnline: "Online",
      badgeOffline: "Offline",
      badgeNotLogged: "Not logged in",
      use: "Use",
      del: "Delete",
      copy: "Copy",
      copied: "Copied",
      copyFail: "Copy failed",
      serverLabel: "Server",
      confirmDel: "Delete this configuration? It cannot be selected again.",
      confirmUse: "Log in with this configuration? The current one logs out but stays in the list.",
      confirmForget: "Open the setup hotspot? The saved Wi-Fi stays, and the device connects to it again after a power cycle.",
      confirmReboot: "Restart the device?",
      infoLine: "gateway-c {version} · {target} · ESP-IDF {idf}",
      infoId: "Gateway ID {id}",
      infoUp: "Up {n} seconds",
      infoHeap: "Free memory {free} bytes (lowest {min})",
      infoPsram: "External PSRAM {size} bytes (free {free})",
      wifiDown: "Not connected",
      chan: "channel {n} {band}",
      radio: "Radio {ghz} GHz",
      provMethods: "Setup: {list}",
      eth: "Ethernet",
      nolink: "No link",
      scanning: "Scanning. The connection may drop briefly…",
      scanCount: "Found {n}",
      scanNone: "No Wi-Fi found",
      scanFail: "Scan failed",
      needSsid: "Choose or type a Wi-Fi name",
      openNet: "open",
      sep: ", ",
      added: "Added {id} (server {host}:{port})",
      updated: "Updated {id} (server {host}:{port})",
      full: "Saved configurations are full ({n}). Delete one first.",
      reqFail: "Request failed: {detail}",
      reprov: "Entering setup. Hotspot {ap}. Power-cycling keeps the previous Wi-Fi.",
      switched: "Now logging in as {id}",
      otaTitle: "Firmware update",
      otaCurrent: "Current version {version} ({target}, partition {part}, built {date} {time})",
      otaPick: "Choose a firmware file (.bin)",
      otaUpload: "Upload and update",
      otaUploading: "Uploading. Do not power off…",
      otaDropped: "Connection lost (if the device restarted, the update usually finished)",
      otaWarn: "Do not power off or unplug the device during an update.",
      otaOr: "Or choose a firmware file on this computer.",
      otaUnsupported: "4 MB flash firmware uses a single app partition and does not support web OTA. Please flash updates via USB.",
      fwTitle: "New firmware",
      fwAvail: "Version {latest} is available. This device is running {current}.",
      fwWarn: "Do not power off or unplug the device until it has restarted.",
      fwBtn: "Download and update",
      fwConfirm: "Download and install {latest}? Do not power off until the device restarts.",
      fwWorking: "Downloading and writing the firmware. Do not power off…",
      fwDownloading: "Downloading the firmware…",
      fwDlPct: "Downloading the firmware… {n}%",
      fwDownloaded: "Firmware download complete.",
      fwWriting: "Updating. Do not power off.",
      fwDone: "Update complete. The device is restarting…",
      fwReconnecting: "Connection lost. Trying to reach the device again…",
      fwSuccess: "Update complete.",
      fwWaitOnline: "Waiting for the device to come online…",
      fwSkipWait: "Don't wait for it to come online",
      fwNowOnline: "The device is online.",
      fwBack: "Back",
      fwLatest: "This device is already running the latest firmware ({version}).",
      fwChecking: "Checking for updates…",
      fwCheckFail: "Could not check for updates.",
      rstTitle: "Factory reset",
      rstHelp: "Clears Wi-Fi, tokens and the gateway ID. After restart, set up the device again.",
      rstBtn: "Factory reset",
      rstConfirm: "Clear all configuration?",
      back: "Back",
      portalTitle: "Set up the OpenIoTHub gateway",
      portalHow: "Checking which setup methods this chip supports…",
      portalScan: "Scanning 2.4 GHz Wi-Fi…",
      portalManual: "Or type the Wi-Fi name",
      portalPass: "Wi-Fi password (leave empty for an open network)",
      portalToken: "Gateway token (optional; you can also enter it on the admin page after the device is online)",
      portalSave: "Save and connect",
      portalWps: "Use the router's WPS",
      portalId: "Gateway ID: {id}",
      portalRadio: "Radio {band} GHz",
      stepAp: '1. Connect the phone to the hotspot "{ap}" and choose the Wi-Fi on this page. The list is 2.4 GHz only; type a 5 GHz name yourself.',
      stepAirkiss: "2. Connect the phone to the target 2.4 GHz Wi-Fi first, then use device setup in 云亿连 or OpenIoTHub (AirKiss), or ESP-Touch. For 5 GHz, use this page.",
      stepWps: "3. Tap the button below, then press the WPS button on the router.",
      stepBle: '4. In 云亿连 or OpenIoTHub, choose Bluetooth setup and find "{ap}".',
      scanChoose: "Choose a Wi-Fi network and enter its password",
      portalScanNone: "No Wi-Fi found. Type the name.",
      portalScanFail: "Scan failed. Type the name.",
      wpsWait: "Press the router's WPS button within two minutes…",
      wpsReqFail: "WPS request failed",
      saving: "Saving…",
      saveFail: "Could not save: {err}",
      savedTitle: 'Saved. The device is restarting and connecting to "{ssid}"',
      savedBody: "Connect the phone back to your Wi-Fi, then open http://{host}.local:{port} (or the device's IP, port {port}).",
      svcTitle: "Built-in services",
      svcHelp: "Enable optional device services on this ESP32. Enabled services are advertised as _iotdevice._tcp for discovery in the OpenIoTHub Smart list.",
      camTitle: "ESPCAM (Built-in camera)",
      camUnsupported: "Not supported on this chip.",
      camRunning: "Running",
      camStopped: "Stopped",
      camEnable: "Enable ESPCAM service",
      camName: "Device name",
      camPort: "HTTP port",
      camPreset: "Board preset",
      camCustom: "Custom GPIO",
      camXclk: "XCLK frequency (Hz)",
      camPinsToggle: "GPIO pin mapping",
      camSave: "Save and apply",
      camSaved: "Saved.",
      camPreview: "Open camera stream",
      nasTitle: "Mini NAS (USB / TFCard)",
      nasUnsupported: "Not enabled in this firmware.",
      nasEnable: "Enable Mini NAS service",
      nasReadOnly: "Read-only mode",
      nasBackend: "Storage mode",
      nasFreq: "Bus frequency (kHz)",
      nasMounted: "Mounted",
      nasWaitingUsb: "Waiting for USB drive",
      nasUnmounted: "Not mounted",
      zbTitle: "ZigBee / Thread Gateway",
      zbUnsupported: "Not enabled in this firmware.",
      zbEnable: "Enable ZigBee / Thread gateway",
      zbPort: "TCP port",
      zbBackend: "Radio mode",
      zbProto: "Protocol role",
      zbRadio: "Coordinator protocol",
      zbChan: "802.15.4 Channel (11–26)",
      zbTxPower: "TX power (dBm, -15..20)",
      zbPanId: "PAN ID (hex)",
      zbScan: "Scan 2.4 GHz channels",
      zbScanning: "Scanning channels 11–26…",
      zbBestChan: "Recommended channel",
      zbBaud: "UART baud rate",
      zbFlow: "Flow control",
      zbReset: "Reset radio",
      zbUri: "Connect URI",
      zbClient: "Client"
    },
    zh: {
      name: "简体中文",
      htmlLang: "zh-CN",
      langLabel: "语言",
      langAuto: "跟随系统",
      title: "OpenIoTHub 网关",
      docTitle: "OpenIoTHub 网关",
      docTitleOta: "固件升级 · OpenIoTHub 网关",
      docTitlePortal: "OpenIoTHub 网关配网",
      qrAlt: "扫码添加本网关的二维码",
      qrWarn: "请勿将此二维码截图或泄露给他人，以免他人添加或访问您的网关。",
      qrShow: "点击显示二维码",
      qrHide: "隐藏二维码",
      tipLead: "使用",
      appName: "云亿连",
      tipMid: "（在应用市场搜索下载，或在手机上打开此链接）扫描上面的二维码添加本网关，然后添加主机，在主机下面添加端口，就可以访问目标端口了。",
      cfgTitle: "配置",
      cfgHelp: "从服务器领取一份新配置并登录。换用其他配置时，原来的退出登录但仍留在列表里。",
      loading: "加载中…",
      cfgEmpty: "还没有保存的配置",
      cfgCloud: "从服务器获取配置并登录",
      cfgClouding: "正在向服务器申请配置…",
      tokTitle: "添加网关 token",
      tokPh: "粘贴服务器签发的网关 token（JWT）",
      tokSave: "保存并登录",
      netTitle: "网络",
      wifiManual: "或手动输入 Wi-Fi 名称",
      wifiPass: "新的 Wi-Fi 密码（开放网络留空）",
      wifiScan: "扫描附近的 Wi-Fi",
      wifiSave: "保存 Wi-Fi 并重启",
      wifiForget: "重新配网",
      otaLink: "固件升级 / 恢复出厂",
      reboot: "重启",
      noLogin: "当前没有登录。用上面的配置列表选择一份，或从服务器获取。",
      badgeCurrent: "当前",
      badgeOnline: "在线",
      badgeOffline: "离线",
      badgeNotLogged: "未登录",
      use: "使用",
      del: "删除",
      copy: "复制",
      copied: "已复制",
      copyFail: "复制失败",
      serverLabel: "服务器",
      confirmDel: "删除后这份配置无法再选，确定删除？",
      confirmUse: "改用这份配置登录？当前登录的配置会退出，但仍保留在列表里。",
      confirmForget: "进入配网热点？已保存的 Wi-Fi 还在，断电再开机会继续连接它。",
      confirmReboot: "重启设备？",
      infoLine: "gateway-c {version} · {target} · ESP-IDF {idf}",
      infoId: "网关 ID {id}",
      infoUp: "已运行 {n} 秒",
      infoHeap: "空闲内存 {free} 字节（最低 {min}）",
      infoPsram: "外置 PSRAM {size} 字节（空闲 {free}）",
      wifiDown: "未连接",
      chan: "信道 {n} {band}",
      radio: "射频 {ghz} GHz",
      provMethods: "配网 {list}",
      eth: "以太网",
      nolink: "无链路",
      scanning: "扫描中，连接可能短暂中断…",
      scanCount: "扫到 {n} 个",
      scanNone: "没有扫到 Wi-Fi",
      scanFail: "扫描失败",
      needSsid: "请选择或输入 Wi-Fi 名称",
      openNet: "开放",
      sep: "、",
      added: "已添加 {id}（服务器 {host}:{port}）",
      updated: "已更新 {id}（服务器 {host}:{port}）",
      full: "已保存的配置已满（{n}），请先删除一个",
      reqFail: "申请失败：{detail}",
      reprov: "正在进入配网，热点 {ap}。断电再开机会继续连接原来的 Wi-Fi。",
      switched: "已改用 {id} 登录",
      otaTitle: "固件升级",
      otaCurrent: "当前版本 {version}（{target}，分区 {part}，编译于 {date} {time}）",
      otaPick: "请选择固件文件（.bin）",
      otaUpload: "上传并升级",
      otaUploading: "上传中，请勿断电…",
      otaDropped: "连接中断（如果设备已重启，升级通常已完成）",
      otaWarn: "升级过程中请勿断电或拔线。",
      otaOr: "或从这台电脑选择固件文件。",
      otaUnsupported: "当前 4 MB Flash 固件为单分区版本，不支持网页 OTA，请通过 USB 线刷或网页串口刷机升级。",
      fwTitle: "有新固件",
      fwAvail: "可更新到 {latest}（当前 {current}）。",
      fwWarn: "更新完成并重新启动之前，请勿断电或拔线。",
      fwBtn: "下载并更新",
      fwConfirm: "下载并安装 {latest}？更新完成并重新启动之前请勿断电。",
      fwWorking: "正在从网络下载并写入固件，请勿断电…",
      fwDownloading: "固件下载中…",
      fwDlPct: "固件下载中… {n}%",
      fwDownloaded: "固件下载完成",
      fwWriting: "正在更新，请勿断电",
      fwDone: "升级成功，设备正在重启…",
      fwReconnecting: "连接中断，正在重新连接…",
      fwSuccess: "更新成功",
      fwWaitOnline: "正在等待设备上线",
      fwSkipWait: "不再等待上线",
      fwNowOnline: "设备已上线",
      fwBack: "返回",
      fwLatest: "已是最新固件（{version}）。",
      fwChecking: "正在检查更新…",
      fwCheckFail: "暂时无法检查更新。",
      rstTitle: "恢复出厂",
      rstHelp: "清除 Wi-Fi、token 与网关 ID，重启后重新配网。",
      rstBtn: "恢复出厂",
      rstConfirm: "确定清除全部配置？",
      back: "返回",
      portalTitle: "OpenIoTHub 网关配网",
      portalHow: "正在确认这颗芯片支持哪些配网方式…",
      portalScan: "正在扫描 2.4GHz Wi-Fi…",
      portalManual: "或手动输入 Wi-Fi 名称",
      portalPass: "Wi-Fi 密码（开放网络留空）",
      portalToken: "网关 token（可选，也可以联网后在管理页填写）",
      portalSave: "保存并连接",
      portalWps: "用路由器 WPS 配网",
      portalId: "网关 ID：{id}",
      portalRadio: "本机射频 {band} GHz",
      stepAp: "1. 手机连上热点「{ap}」，在本页选择 Wi-Fi。列表只含 2.4GHz，5GHz 请手动输入名称。",
      stepAirkiss: "2. 手机先连目标 2.4GHz Wi-Fi，用云亿连或 OpenIoTHub 的「设备配网」（AirKiss），或用 ESP-Touch。5GHz 请用本页。",
      stepWps: "3. 点下方按钮，再按路由器的 WPS 键。",
      stepBle: "4. 在云亿连或 OpenIoTHub 里选「蓝牙配网」，找到「{ap}」。",
      scanChoose: "选择 Wi-Fi 并输入密码",
      portalScanNone: "没有扫描到 Wi-Fi，请手动输入",
      portalScanFail: "扫描失败，请手动输入",
      wpsWait: "请在两分钟内按下路由器的 WPS 按钮…",
      wpsReqFail: "WPS 请求失败",
      saving: "保存中…",
      saveFail: "保存失败：{err}",
      savedTitle: "已保存，设备正在重启并连接「{ssid}」",
      savedBody: "请把手机连回原来的 Wi-Fi，然后访问 http://{host}.local:{port}（或在路由器里查到本设备的 IP，访问它的 {port} 端口）打开管理页。",
      svcTitle: "内置扩展服务",
      svcHelp: "在此开关并配置本机可选设备服务。开启后将声明为 _iotdevice._tcp，在云亿连“智能”列表中自动发现并打开对应小程序。",
      camTitle: "ESPCAM（内置摄像头）",
      camUnsupported: "当前芯片不支持内置摄像头服务。",
      camRunning: "运行中",
      camStopped: "未运行",
      camEnable: "开启 ESPCAM 服务",
      camName: "设备名称",
      camPort: "HTTP 端口",
      camPreset: "开发板预设",
      camCustom: "自定义引脚",
      camXclk: "XCLK 频率 (Hz)",
      camPinsToggle: "GPIO 引脚配置",
      camSave: "保存并应用",
      camSaved: "已保存并应用。",
      camPreview: "打开摄像头页面",
      nasTitle: "迷你 NAS（USB / TF 卡）",
      nasUnsupported: "当前固件未启用内置迷你 NAS 服务。",
      nasEnable: "开启迷你 NAS 服务",
      nasReadOnly: "只读模式（禁止上传与删除）",
      nasBackend: "存储模式",
      nasFreq: "总线频率 (kHz)",
      nasMounted: "已挂载",
      nasWaitingUsb: "等待插入 U 盘",
      nasUnmounted: "未挂载",
      zbTitle: "ZigBee / Thread 网关",
      zbUnsupported: "当前固件未启用内置 ZigBee / Thread 网关服务。",
      zbEnable: "开启 ZigBee / Thread 网关",
      zbPort: "TCP 端口",
      zbBackend: "射频模式",
      zbProto: "协议角色",
      zbRadio: "协调器协议",
      zbChan: "802.15.4 信道（11–26）",
      zbTxPower: "发射功率（dBm，-15..20）",
      zbPanId: "PAN ID（十六进制）",
      zbScan: "扫描 2.4 GHz 信道干扰",
      zbScanning: "正在扫描 11–26 信道…",
      zbBestChan: "推荐干净信道",
      zbBaud: "UART 波特率",
      zbFlow: "硬件流控",
      zbReset: "复位射频模块",
      zbUri: "接入地址",
      zbClient: "客户端"
    },
    "zh-Hant": {
      name: "繁體中文",
      htmlLang: "zh-Hant",
      langLabel: "語言",
      langAuto: "跟隨系統",
      title: "OpenIoTHub 閘道",
      docTitle: "OpenIoTHub 閘道",
      docTitleOta: "韌體升級 · OpenIoTHub 閘道",
      docTitlePortal: "OpenIoTHub 閘道配網",
      qrAlt: "掃碼加入此閘道的 QR code",
      qrWarn: "請勿將此 QR code 截圖或洩漏給他人，以免他人加入或存取您的閘道。",
      qrShow: "點擊顯示 QR code",
      qrHide: "隱藏 QR code",
      tipLead: "使用",
      appName: "云亿连",
      tipMid: "（在應用商店搜尋下載，或在手機上打開此連結）掃描上方的 QR code 加入此閘道，然後新增主機，在主機下新增連接埠，就可以存取目標連接埠。",
      cfgTitle: "設定",
      cfgHelp: "從伺服器取得一份新設定並登入。改用其他設定時，原本的會登出，但仍留在清單裡。",
      loading: "載入中…",
      cfgEmpty: "還沒有儲存的設定",
      cfgCloud: "從伺服器取得設定並登入",
      cfgClouding: "正在向伺服器申請設定…",
      tokTitle: "新增閘道 token",
      tokPh: "貼上伺服器簽發的閘道 token（JWT）",
      tokSave: "儲存並登入",
      netTitle: "網路",
      wifiManual: "或手動輸入 Wi-Fi 名稱",
      wifiPass: "新的 Wi-Fi 密碼（開放網路留空）",
      wifiScan: "掃描附近的 Wi-Fi",
      wifiSave: "儲存 Wi-Fi 並重新啟動",
      wifiForget: "重新配網",
      otaLink: "韌體升級 / 恢復原廠",
      reboot: "重新啟動",
      noLogin: "目前沒有登入。從上面的清單選一份設定，或從伺服器取得。",
      badgeCurrent: "目前",
      badgeOnline: "線上",
      badgeOffline: "離線",
      badgeNotLogged: "未登入",
      use: "使用",
      del: "刪除",
      copy: "複製",
      copied: "已複製",
      copyFail: "複製失敗",
      serverLabel: "伺服器",
      confirmDel: "刪除後這份設定無法再選，確定刪除？",
      confirmUse: "改用這份設定登入？目前登入的設定會登出，但仍留在清單裡。",
      confirmForget: "進入配網熱點？已儲存的 Wi-Fi 還在，斷電再開機會繼續連線。",
      confirmReboot: "重新啟動裝置？",
      infoLine: "gateway-c {version} · {target} · ESP-IDF {idf}",
      infoId: "閘道 ID {id}",
      infoUp: "已執行 {n} 秒",
      infoHeap: "可用記憶體 {free} 位元組（最低 {min}）",
      infoPsram: "外接 PSRAM {size} 位元組（可用 {free}）",
      wifiDown: "未連線",
      chan: "頻道 {n} {band}",
      radio: "射頻 {ghz} GHz",
      provMethods: "配網 {list}",
      eth: "乙太網路",
      nolink: "無連線",
      scanning: "掃描中，連線可能短暫中斷…",
      scanCount: "掃到 {n} 個",
      scanNone: "沒有掃到 Wi-Fi",
      scanFail: "掃描失敗",
      needSsid: "請選擇或輸入 Wi-Fi 名稱",
      openNet: "開放",
      sep: "、",
      added: "已新增 {id}（伺服器 {host}:{port}）",
      updated: "已更新 {id}（伺服器 {host}:{port}）",
      full: "已儲存的設定已滿（{n}），請先刪除一個",
      reqFail: "申請失敗：{detail}",
      reprov: "正在進入配網，熱點 {ap}。斷電再開機會繼續連上原來的 Wi-Fi。",
      switched: "已改用 {id} 登入",
      otaTitle: "韌體升級",
      otaCurrent: "目前版本 {version}（{target}，分割區 {part}，編譯於 {date} {time}）",
      otaPick: "請選擇韌體檔案（.bin）",
      otaUpload: "上傳並升級",
      otaUploading: "上傳中，請勿斷電…",
      otaDropped: "連線中斷（如果裝置已重新啟動，升級通常已完成）",
      otaWarn: "升級過程中請勿斷電或拔線。",
      otaOr: "或從這台電腦選擇韌體檔案。",
      otaUnsupported: "目前 4 MB Flash 韌體為單分割區版本，不支援網頁 OTA，請透過 USB 線刷或網頁序列埠燒錄升級。",
      fwTitle: "有新韌體",
      fwAvail: "可更新到 {latest}（目前 {current}）。",
      fwWarn: "更新完成並重新啟動之前，請勿斷電或拔線。",
      fwBtn: "下載並更新",
      fwConfirm: "下載並安裝 {latest}？更新完成並重新啟動之前請勿斷電。",
      fwWorking: "正在從網路下載並寫入韌體，請勿斷電…",
      fwDownloading: "韌體下載中…",
      fwDlPct: "韌體下載中… {n}%",
      fwDownloaded: "韌體下載完成",
      fwWriting: "正在更新，請勿斷電",
      fwDone: "升級成功，裝置正在重新啟動…",
      fwReconnecting: "連線中斷，正在重新連線…",
      fwSuccess: "更新成功",
      fwWaitOnline: "正在等待裝置上線",
      fwSkipWait: "不再等待上線",
      fwNowOnline: "裝置已上線",
      fwBack: "返回",
      fwLatest: "已是最新韌體（{version}）。",
      fwChecking: "正在檢查更新…",
      fwCheckFail: "暫時無法檢查更新。",
      rstTitle: "恢復原廠",
      rstHelp: "清除 Wi-Fi、token 與閘道 ID，重新啟動後再配網。",
      rstBtn: "恢復原廠",
      rstConfirm: "確定清除全部設定？",
      back: "返回",
      portalTitle: "OpenIoTHub 閘道配網",
      portalHow: "正在確認這顆晶片支援哪些配網方式…",
      portalScan: "正在掃描 2.4GHz Wi-Fi…",
      portalManual: "或手動輸入 Wi-Fi 名稱",
      portalPass: "Wi-Fi 密碼（開放網路留空）",
      portalToken: "閘道 token（可選，也可以連線後在管理頁填寫）",
      portalSave: "儲存並連線",
      portalWps: "用路由器 WPS 配網",
      portalId: "閘道 ID：{id}",
      portalRadio: "本機射頻 {band} GHz",
      stepAp: "1. 手機連上熱點「{ap}」，在本頁選擇 Wi-Fi。清單只含 2.4GHz，5GHz 請手動輸入名稱。",
      stepAirkiss: "2. 手機先連目標 2.4GHz Wi-Fi，用云亿连或 OpenIoTHub 的「裝置配網」（AirKiss），或用 ESP-Touch。5GHz 請用本頁。",
      stepWps: "3. 點下方按鈕，再按路由器的 WPS 鍵。",
      stepBle: "4. 在云亿连或 OpenIoTHub 裡選「藍牙配網」，找到「{ap}」。",
      scanChoose: "選擇 Wi-Fi 並輸入密碼",
      portalScanNone: "沒有掃描到 Wi-Fi，請手動輸入",
      portalScanFail: "掃描失敗，請手動輸入",
      wpsWait: "請在兩分鐘內按下路由器的 WPS 按鈕…",
      wpsReqFail: "WPS 請求失敗",
      saving: "儲存中…",
      saveFail: "儲存失敗：{err}",
      savedTitle: "已儲存，裝置正在重新啟動並連線「{ssid}」",
      savedBody: "請把手機連回原來的 Wi-Fi，然後開啟 http://{host}.local:{port}（或在路由器裡查到本裝置的 IP，存取其 {port} 連接埠）打開管理頁。",
      svcTitle: "內建擴充服務",
      svcHelp: "在此開關並設定本機可選裝置服務。開啟後將宣告為 _iotdevice._tcp，在雲億連「智慧」清單中自動發現並開啟對應小程式。",
      camTitle: "ESPCAM（內建攝影機）",
      camUnsupported: "目前晶片不支援內建攝影機服務。",
      camRunning: "執行中",
      camStopped: "已停止",
      camEnable: "開啟 ESPCAM 服務",
      camName: "裝置名稱",
      camPort: "HTTP 連接埠",
      camPreset: "開發板預設",
      camCustom: "自訂腳位",
      camXclk: "XCLK 頻率 (Hz)",
      camPinsToggle: "GPIO 腳位設定",
      camSave: "儲存並套用",
      camSaved: "已儲存並套用。",
      camPreview: "開啟攝影機頁面",
      nasTitle: "迷你 NAS（USB / TF 卡）",
      nasUnsupported: "目前韌體未啟用內建迷你 NAS 服務。",
      nasEnable: "開啟迷你 NAS 服務",
      nasReadOnly: "唯讀模式（禁止上傳與刪除）",
      nasBackend: "儲存模式",
      nasFreq: "匯流排頻率 (kHz)",
      nasMounted: "已掛載",
      nasWaitingUsb: "等待插入隨身碟",
      nasUnmounted: "未掛載",
      zbTitle: "ZigBee / Thread 閘道",
      zbUnsupported: "目前韌體未啟用內建 ZigBee / Thread 閘道服務。",
      zbEnable: "開啟 ZigBee / Thread 閘道",
      zbPort: "TCP 連接埠",
      zbBackend: "射頻模式",
      zbProto: "協定角色",
      zbRadio: "協調器協定",
      zbChan: "802.15.4 頻道（11–26）",
      zbTxPower: "發射功率（dBm，-15..20）",
      zbPanId: "PAN ID（十六進位）",
      zbScan: "掃描 2.4 GHz 頻道干擾",
      zbScanning: "正在掃描 11–26 頻道…",
      zbBestChan: "推薦乾淨頻道",
      zbBaud: "UART 鮑率",
      zbFlow: "硬體流控",
      zbReset: "重設射頻模組",
      zbUri: "連線位址",
      zbClient: "用戶端"
    },
    ja: {
      name: "日本語",
      htmlLang: "ja",
      langLabel: "言語",
      langAuto: "システムの言語",
      title: "OpenIoTHub ゲートウェイ",
      docTitle: "OpenIoTHub ゲートウェイ",
      docTitleOta: "ファームウェア更新 · OpenIoTHub ゲートウェイ",
      docTitlePortal: "OpenIoTHub ゲートウェイのセットアップ",
      qrAlt: "このゲートウェイを追加する QR コード",
      qrWarn: "この QR コードをスクリーンショットしたり他人に共有しないでください。不正にゲートウェイへアクセスされる恐れがあります。",
      qrShow: "QR コードを表示",
      qrHide: "QR コードを隠す",
      tipLead: "",
      appName: "云亿连",
      tipMid: "（アプリストアで検索するか、このリンクをスマートフォンで開いてください）で上の QR コードを読み取り、このゲートウェイを追加します。続いてホストを追加し、その下にポートを追加すると、対象のポートに接続できます。",
      cfgTitle: "設定",
      cfgHelp: "サーバーから新しい設定を受け取ってログインします。別の保存済み設定に切り替えると、今のログインは外れますが、一覧には残ります。",
      loading: "読み込み中…",
      cfgEmpty: "保存された設定はまだありません",
      cfgCloud: "サーバーから設定を取得してログイン",
      cfgClouding: "サーバーに設定を要求しています…",
      tokTitle: "ゲートウェイ token を追加",
      tokPh: "サーバーが発行したゲートウェイ token（JWT）を貼り付け",
      tokSave: "保存してログイン",
      netTitle: "ネットワーク",
      wifiManual: "または Wi-Fi 名を入力",
      wifiPass: "新しい Wi-Fi パスワード（オープンネットワークは空欄）",
      wifiScan: "近くの Wi-Fi をスキャン",
      wifiSave: "Wi-Fi を保存して再起動",
      wifiForget: "セットアップをやり直す",
      otaLink: "ファームウェア更新 / 初期化",
      reboot: "再起動",
      noLogin: "ログインしていません。上の一覧から設定を選ぶか、サーバーから取得してください。",
      badgeCurrent: "使用中",
      badgeOnline: "オンライン",
      badgeOffline: "オフライン",
      badgeNotLogged: "未ログイン",
      use: "使う",
      del: "削除",
      copy: "コピー",
      copied: "コピーしました",
      copyFail: "コピーに失敗しました",
      serverLabel: "サーバー",
      confirmDel: "この設定を削除しますか？削除すると再び選べません。",
      confirmUse: "この設定でログインしますか？今のログインは外れますが、一覧には残ります。",
      confirmForget: "セットアップ用ホットスポットを開きますか？保存した Wi-Fi はそのままで、電源を入れ直すと再び接続します。",
      confirmReboot: "デバイスを再起動しますか？",
      infoLine: "gateway-c {version} · {target} · ESP-IDF {idf}",
      infoId: "ゲートウェイ ID {id}",
      infoUp: "稼働 {n} 秒",
      infoHeap: "空きメモリ {free} バイト（最小 {min}）",
      infoPsram: "外部 PSRAM {size} バイト（空き {free}）",
      wifiDown: "未接続",
      chan: "チャネル {n} {band}",
      radio: "無線 {ghz} GHz",
      provMethods: "セットアップ {list}",
      eth: "有線 LAN",
      nolink: "リンクなし",
      scanning: "スキャン中。接続が少し途切れることがあります…",
      scanCount: "{n} 件見つかりました",
      scanNone: "Wi-Fi が見つかりません",
      scanFail: "スキャンに失敗しました",
      needSsid: "Wi-Fi 名を選ぶか入力してください",
      openNet: "オープン",
      sep: "、",
      added: "{id} を追加しました（サーバー {host}:{port}）",
      updated: "{id} を更新しました（サーバー {host}:{port}）",
      full: "保存できる設定は上限（{n}）です。先に一つ削除してください。",
      reqFail: "要求に失敗しました: {detail}",
      reprov: "セットアップに入ります。ホットスポット {ap}。電源を入れ直すと以前の Wi-Fi に接続します。",
      switched: "{id} でログインしています",
      otaTitle: "ファームウェア更新",
      otaCurrent: "現在のバージョン {version}（{target}、パーティション {part}、ビルド {date} {time}）",
      otaPick: "ファームウェアファイル（.bin）を選択",
      otaUpload: "アップロードして更新",
      otaUploading: "アップロード中。電源を切らないでください…",
      otaDropped: "接続が切れました（デバイスが再起動していれば、更新は通常完了しています）",
      otaWarn: "更新中は電源を切らないでください。",
      otaOr: "またはこのパソコンからファームウェアファイルを選びます。",
      otaUnsupported: "4 MB Flash 版ファームウェアは単一パーティション構成のため Web OTA に非対応です。USB で更新してください。",
      fwTitle: "新しいファームウェア",
      fwAvail: "{latest} に更新できます（現在は {current}）。",
      fwWarn: "更新が終わり再起動するまで、電源を切らないでください。",
      fwBtn: "ダウンロードして更新",
      fwConfirm: "{latest} をダウンロードしてインストールしますか？再起動が終わるまで電源を切らないでください。",
      fwWorking: "ファームウェアをダウンロードして書き込んでいます。電源を切らないでください…",
      fwDownloading: "ファームウェアをダウンロードしています…",
      fwDlPct: "ファームウェアをダウンロードしています… {n}%",
      fwDownloaded: "ファームウェアのダウンロードが完了しました。",
      fwWriting: "更新しています。電源を切らないでください。",
      fwDone: "更新しました。デバイスを再起動しています…",
      fwReconnecting: "接続が切れました。再接続しています…",
      fwSuccess: "更新が完了しました。",
      fwWaitOnline: "デバイスがオンラインになるのを待っています…",
      fwSkipWait: "オンラインを待たない",
      fwNowOnline: "デバイスがオンラインになりました。",
      fwBack: "戻る",
      fwLatest: "すでに最新のファームウェアです（{version}）。",
      fwChecking: "更新を確認しています…",
      fwCheckFail: "更新を確認できませんでした。",
      rstTitle: "初期化",
      rstHelp: "Wi-Fi、token、ゲートウェイ ID を消します。再起動後にセットアップし直します。",
      rstBtn: "初期化",
      rstConfirm: "すべての設定を消去しますか？",
      back: "戻る",
      portalTitle: "OpenIoTHub ゲートウェイのセットアップ",
      portalHow: "このチップが対応するセットアップ方法を確認しています…",
      portalScan: "2.4 GHz の Wi-Fi をスキャンしています…",
      portalManual: "または Wi-Fi 名を入力",
      portalPass: "Wi-Fi パスワード（オープンネットワークは空欄）",
      portalToken: "ゲートウェイ token（省略可。オンライン後に管理ページでも入力できます）",
      portalSave: "保存して接続",
      portalWps: "ルーターの WPS を使う",
      portalId: "ゲートウェイ ID: {id}",
      portalRadio: "無線 {band} GHz",
      stepAp: "1. スマートフォンをホットスポット「{ap}」に接続し、このページで Wi-Fi を選びます。一覧は 2.4 GHz のみです。5 GHz は名前を入力してください。",
      stepAirkiss: "2. 先にスマートフォンを対象の 2.4 GHz Wi-Fi に接続し、云亿连 または OpenIoTHub のデバイス設定（AirKiss）か ESP-Touch を使います。5 GHz はこのページを使ってください。",
      stepWps: "3. 下のボタンを押し、ルーターの WPS ボタンを押します。",
      stepBle: "4. 云亿连 または OpenIoTHub で Bluetooth セットアップを選び、「{ap}」を見つけます。",
      scanChoose: "Wi-Fi を選んでパスワードを入力",
      portalScanNone: "Wi-Fi が見つかりません。名前を入力してください。",
      portalScanFail: "スキャンに失敗しました。名前を入力してください。",
      wpsWait: "2 分以内にルーターの WPS ボタンを押してください…",
      wpsReqFail: "WPS の要求に失敗しました",
      saving: "保存しています…",
      saveFail: "保存できませんでした: {err}",
      savedTitle: "保存しました。デバイスは再起動して「{ssid}」に接続します",
      savedBody: "スマートフォンを元の Wi-Fi に戻し、http://{host}.local:{port}（またはデバイスの IP のポート {port}）を開いてください。",
      svcTitle: "内蔵拡張サービス",
      svcHelp: "有効にしたサービスは _iotdevice._tcp として公開され、OpenIoTHub のスマート一覧から対応ミニプログラムで開けます。",
      camTitle: "ESPCAM（内蔵カメラ）",
      camUnsupported: "このチップではサポートされていません。",
      camRunning: "稼働中",
      camStopped: "停止中",
      camEnable: "ESPCAM サービスを有効化",
      camName: "デバイス名",
      camPort: "HTTP ポート",
      camPreset: "ボードプリセット",
      camCustom: "カスタム GPIO",
      camXclk: "XCLK 周波数 (Hz)",
      camPinsToggle: "GPIO ピン設定",
      camSave: "保存して適用",
      camSaved: "保存しました。",
      camPreview: "カメラページを開く",
      nasTitle: "ミニ NAS（USB / TF カード）",
      nasUnsupported: "このファームウェアでは無効です。",
      nasEnable: "ミニ NAS サービスを有効化",
      nasReadOnly: "読み取り専用モード",
      nasBackend: "ストレージ方式",
      nasFreq: "バス周波数 (kHz)",
      nasMounted: "マウント済み",
      nasWaitingUsb: "USB メモリ待機中",
      nasUnmounted: "未マウント",
      zbTitle: "ZigBee / Thread ゲートウェイ",
      zbUnsupported: "このファームウェアでは無効です。",
      zbEnable: "ZigBee / Thread ゲートウェイを有効化",
      zbPort: "TCP ポート",
      zbBackend: "無線モード",
      zbProto: "プロトコル役割",
      zbRadio: "コーディネータ方式",
      zbChan: "802.15.4 チャネル (11–26)",
      zbTxPower: "送信出力 (dBm, -15..20)",
      zbPanId: "PAN ID (16進数)",
      zbScan: "2.4 GHz チャネルをスキャン",
      zbScanning: "チャネル 11–26 をスキャン中…",
      zbBestChan: "推奨チャネル",
      zbBaud: "UART ボーレート",
      zbFlow: "フロー制御",
      zbReset: "無線モジュールをリセット",
      zbUri: "接続 URI",
      zbClient: "クライアント"
    },
    ko: {
      name: "한국어",
      htmlLang: "ko",
      langLabel: "언어",
      langAuto: "시스템 언어",
      title: "OpenIoTHub 게이트웨이",
      docTitle: "OpenIoTHub 게이트웨이",
      docTitleOta: "펌웨어 업데이트 · OpenIoTHub 게이트웨이",
      docTitlePortal: "OpenIoTHub 게이트웨이 설정",
      qrAlt: "이 게이트웨이를 추가하는 QR 코드",
      qrWarn: "이 QR 코드를 캡처하거나 타인에게 공유하지 마세요. 권한 없는 사용자가 게이트웨이에 접근할 수 있습니다.",
      qrShow: "QR 코드 표시",
      qrHide: "QR 코드 숨기기",
      tipLead: "",
      appName: "云亿连",
      tipMid: "(앱 스토어에서 검색하거나 휴대폰에서 이 링크를 여세요)으로 위의 QR 코드를 스캔해 이 게이트웨이를 추가하세요. 그런 다음 호스트를 추가하고 그 아래에 포트를 추가하면 대상 포트에 접속할 수 있습니다.",
      cfgTitle: "구성",
      cfgHelp: "서버에서 새 구성을 받아 로그인합니다. 다른 저장된 구성으로 바꾸면 현재 로그인은 끝나지만 목록에는 남습니다.",
      loading: "불러오는 중…",
      cfgEmpty: "저장된 구성이 없습니다",
      cfgCloud: "서버에서 구성을 받아 로그인",
      cfgClouding: "서버에 구성을 요청하는 중…",
      tokTitle: "게이트웨이 token 추가",
      tokPh: "서버가 발급한 게이트웨이 token(JWT)을 붙여 넣기",
      tokSave: "저장하고 로그인",
      netTitle: "네트워크",
      wifiManual: "또는 Wi-Fi 이름 입력",
      wifiPass: "새 Wi-Fi 비밀번호(열린 네트워크는 비움)",
      wifiScan: "주변 Wi-Fi 검색",
      wifiSave: "Wi-Fi를 저장하고 다시 시작",
      wifiForget: "다시 설정",
      otaLink: "펌웨어 업데이트 / 공장 초기화",
      reboot: "다시 시작",
      noLogin: "로그인되어 있지 않습니다. 위 목록에서 구성을 고르거나 서버에서 받으세요.",
      badgeCurrent: "현재",
      badgeOnline: "온라인",
      badgeOffline: "오프라인",
      badgeNotLogged: "로그인 안 됨",
      use: "사용",
      del: "삭제",
      copy: "복사",
      copied: "복사됨",
      copyFail: "복사 실패",
      serverLabel: "서버",
      confirmDel: "이 구성을 삭제할까요? 삭제하면 다시 선택할 수 없습니다.",
      confirmUse: "이 구성으로 로그인할까요? 현재 로그인은 끝나지만 목록에는 남습니다.",
      confirmForget: "설정용 핫스팟을 열까요? 저장된 Wi-Fi는 그대로이며, 전원을 다시 켜면 그 네트워크에 연결합니다.",
      confirmReboot: "장치를 다시 시작할까요?",
      infoLine: "gateway-c {version} · {target} · ESP-IDF {idf}",
      infoId: "게이트웨이 ID {id}",
      infoUp: "가동 {n}초",
      infoHeap: "여유 메모리 {free}바이트(최저 {min})",
      infoPsram: "외부 PSRAM {size}바이트(여유 {free})",
      wifiDown: "연결 안 됨",
      chan: "채널 {n} {band}",
      radio: "무선 {ghz} GHz",
      provMethods: "설정 {list}",
      eth: "이더넷",
      nolink: "링크 없음",
      scanning: "검색 중. 연결이 잠시 끊길 수 있습니다…",
      scanCount: "{n}개 찾음",
      scanNone: "Wi-Fi를 찾지 못했습니다",
      scanFail: "검색 실패",
      needSsid: "Wi-Fi 이름을 선택하거나 입력하세요",
      openNet: "열림",
      sep: ", ",
      added: "{id}을(를) 추가했습니다(서버 {host}:{port})",
      updated: "{id}을(를) 업데이트했습니다(서버 {host}:{port})",
      full: "저장할 수 있는 구성이 가득 찼습니다({n}). 먼저 하나를 삭제하세요.",
      reqFail: "요청 실패: {detail}",
      reprov: "설정 모드로 들어갑니다. 핫스팟 {ap}. 전원을 다시 켜면 이전 Wi-Fi에 연결합니다.",
      switched: "{id}(으)로 로그인했습니다",
      otaTitle: "펌웨어 업데이트",
      otaCurrent: "현재 버전 {version}({target}, 파티션 {part}, 빌드 {date} {time})",
      otaPick: "펌웨어 파일(.bin)을 선택하세요",
      otaUpload: "업로드하고 업데이트",
      otaUploading: "업로드 중. 전원을 끄지 마세요…",
      otaDropped: "연결이 끊겼습니다(장치가 다시 시작되었다면 업데이트는 보통 끝난 것입니다)",
      otaWarn: "업데이트 중에는 전원을 끄지 마세요.",
      otaOr: "또는 이 컴퓨터에서 펌웨어 파일을 선택하세요.",
      otaUnsupported: "4 MB Flash 펌웨어는 단일 파티션 구성으로 웹 OTA를 지원하지 않습니다. USB로 업데이트하세요.",
      fwTitle: "새 펌웨어",
      fwAvail: "{latest}(으)로 업데이트할 수 있습니다(현재 {current}).",
      fwWarn: "업데이트가 끝나고 다시 시작될 때까지 전원을 끄지 마세요.",
      fwBtn: "다운로드하고 업데이트",
      fwConfirm: "{latest}을(를) 다운로드해서 설치할까요? 다시 시작될 때까지 전원을 끄지 마세요.",
      fwWorking: "펌웨어를 다운로드해서 쓰는 중입니다. 전원을 끄지 마세요…",
      fwDownloading: "펌웨어를 다운로드하는 중…",
      fwDlPct: "펌웨어를 다운로드하는 중… {n}%",
      fwDownloaded: "펌웨어 다운로드가 끝났습니다.",
      fwWriting: "업데이트 중입니다. 전원을 끄지 마세요.",
      fwDone: "업데이트했습니다. 장치를 다시 시작하는 중…",
      fwReconnecting: "연결이 끊겼습니다. 다시 연결하는 중…",
      fwSuccess: "업데이트가 완료되었습니다.",
      fwWaitOnline: "장치가 온라인으로 올라오기를 기다리는 중…",
      fwSkipWait: "온라인 대기를 멈추기",
      fwNowOnline: "장치가 온라인입니다.",
      fwBack: "돌아가기",
      fwLatest: "이미 최신 펌웨어입니다({version}).",
      fwChecking: "업데이트를 확인하는 중…",
      fwCheckFail: "업데이트를 확인하지 못했습니다.",
      rstTitle: "공장 초기화",
      rstHelp: "Wi-Fi, token, 게이트웨이 ID를 지웁니다. 다시 시작한 뒤 설정하세요.",
      rstBtn: "공장 초기화",
      rstConfirm: "모든 구성을 지울까요?",
      back: "뒤로",
      portalTitle: "OpenIoTHub 게이트웨이 설정",
      portalHow: "이 칩이 지원하는 설정 방법을 확인하는 중…",
      portalScan: "2.4GHz Wi-Fi를 검색하는 중…",
      portalManual: "또는 Wi-Fi 이름 입력",
      portalPass: "Wi-Fi 비밀번호(열린 네트워크는 비움)",
      portalToken: "게이트웨이 token(선택, 온라인 후 관리 페이지에서도 입력할 수 있음)",
      portalSave: "저장하고 연결",
      portalWps: "공유기 WPS 사용",
      portalId: "게이트웨이 ID: {id}",
      portalRadio: "무선 {band} GHz",
      stepAp: '1. 휴대폰을 핫스팟 "{ap}"에 연결하고 이 페이지에서 Wi-Fi를 고르세요. 목록은 2.4GHz만 있습니다. 5GHz는 이름을 직접 입력하세요.',
      stepAirkiss: "2. 휴대폰을 먼저 대상 2.4GHz Wi-Fi에 연결한 뒤, 云亿连 또는 OpenIoTHub의 장치 설정(AirKiss)이나 ESP-Touch를 사용하세요. 5GHz는 이 페이지를 사용하세요.",
      stepWps: "3. 아래 버튼을 누른 다음 공유기의 WPS 버튼을 누르세요.",
      stepBle: '4. 云亿连 또는 OpenIoTHub에서 블루투스 설정을 고르고 "{ap}"을 찾으세요.',
      scanChoose: "Wi-Fi를 고르고 비밀번호를 입력하세요",
      portalScanNone: "Wi-Fi를 찾지 못했습니다. 이름을 입력하세요.",
      portalScanFail: "검색에 실패했습니다. 이름을 입력하세요.",
      wpsWait: "2분 안에 공유기의 WPS 버튼을 누르세요…",
      wpsReqFail: "WPS 요청 실패",
      saving: "저장 중…",
      saveFail: "저장 실패: {err}",
      savedTitle: '저장했습니다. 장치가 다시 시작되어 "{ssid}"에 연결합니다',
      savedBody: "휴대폰을 원래 Wi-Fi에 다시 연결한 다음 http://{host}.local:{port}(또는 장치 IP의 {port} 포트)를 여세요.",
      svcTitle: "내장 확장 서비스",
      svcHelp: "활성화된 서비스는 _iotdevice._tcp 로 광고되어 OpenIoTHub 스마트 목록에서 해당 미니 프로그램으로 바로 열립니다.",
      camTitle: "ESPCAM (내장 카메라)",
      camUnsupported: "이 칩에서는 지원되지 않습니다.",
      camRunning: "실행 중",
      camStopped: "중지됨",
      camEnable: "ESPCAM 서비스 사용",
      camName: "장치 이름",
      camPort: "HTTP 포트",
      camPreset: "보드 프리셋",
      camCustom: "사용자 지정 GPIO",
      camXclk: "XCLK 주파수 (Hz)",
      camPinsToggle: "GPIO 핀 설정",
      camSave: "저장 및 적용",
      camSaved: "저장되었습니다.",
      camPreview: "카메라 페이지 열기",
      nasTitle: "미니 NAS (USB / TF 카드)",
      nasUnsupported: "이 펌웨어에서는 비활성화되어 있습니다.",
      nasEnable: "미니 NAS 서비스 사용",
      nasReadOnly: "읽기 전용 모드",
      nasBackend: "저장소 모드",
      nasFreq: "버스 주파수 (kHz)",
      nasMounted: "마운트됨",
      nasWaitingUsb: "USB 드라이브 대기 중",
      nasUnmounted: "마운트 안 됨",
      zbTitle: "ZigBee / Thread 게이트웨이",
      zbUnsupported: "이 펌웨어에서는 비활성화되어 있습니다.",
      zbEnable: "ZigBee / Thread 게이트웨이 사용",
      zbPort: "TCP 포트",
      zbBackend: "무선 모드",
      zbProto: "프로토콜 역할",
      zbRadio: "코디네이터 프로토콜",
      zbChan: "802.15.4 채널 (11–26)",
      zbTxPower: "송신 출력 (dBm, -15..20)",
      zbPanId: "PAN ID (16진수)",
      zbScan: "2.4 GHz 채널 스캔",
      zbScanning: "채널 11–26 스캔 중…",
      zbBestChan: "추천 채널",
      zbBaud: "UART 보드레이트",
      zbFlow: "흐름 제어",
      zbReset: "무선 모듈 재설정",
      zbUri: "연결 URI",
      zbClient: "클라이언트"
    }
  };

  var replies = {
    en: {
      "需要认证：用户名 admin，密码为固件配置的管理口令": "Authentication required. User name admin; the password is the admin password set in the firmware.",
      "请求体为空或过长": "The request body is empty or too long.",
      "没有这个服务器": "No such server.",
      "已解绑": "Removed.",
      "分区表里没有可用的 OTA 分区": "The partition table has no OTA partition.",
      "固件大小不合法（为空或超过 OTA 分区）": "Firmware size is invalid (empty or larger than the OTA partition).",
      "升级失败：不是本芯片的固件，或写入 Flash 出错": "Update failed: the firmware is not for this chip, or writing flash failed.",
      "升级失败：固件校验未通过": "Update failed: the firmware check did not pass.",
      "升级成功，设备正在重启…": "Update complete. The device is restarting…",
      "清除配置失败": "Could not clear the configuration.",
      "已恢复出厂，设备正在重启…": "Factory reset complete. The device is restarting…",
      "设备正在重启…": "The device is restarting…",
      "缺少 Wi-Fi 名称": "Wi-Fi name is missing.",
      "Wi-Fi 名称或密码长度不合法（密码需 8~64 个字符）": "Wi-Fi name or password length is invalid (password must be 8 to 64 characters).",
      "写入配置失败": "Could not write the configuration.",
      "已保存，设备正在重启…": "Saved. The device is restarting…",
      "本固件不能向管理后端申请配置": "This firmware cannot request a configuration from the management server.",
      "本固件未启用从服务器获取配置": "This firmware was not built to fetch a configuration from the server.",
      "token 无法解析（应为服务器签发的网关 JWT）": "The token could not be parsed (expected a gateway JWT issued by the server).",
      "这不是网关 token（权限里没有 gateway；访问端 token 不能用来登录网关）": "This is not a gateway token (the gateway permission is missing; an app token cannot log in a gateway).",
      "保存 token 失败（NVS 写入出错）": "Could not save the token (NVS write failed).",
      "配置已保存，但写入“当前登录”失败": "The configuration was saved, but setting it as the current login failed.",
      "token 已保存，但启动登录失败（内存不足？重启后会再次尝试）": "The token was saved, but login failed to start (out of memory?). It will be tried again after a restart.",
      "缺少配置": "Configuration id is missing.",
      "内存不足": "Out of memory.",
      "内存不足，请稍后重试": "Out of memory. Please try again later.",
      "射频复位失败": "Failed to reset the radio module.",
      "已触发 BSL 烧录模式": "BSL bootloader mode triggered.",
      "已复位射频模块": "Radio module reset.",
      "列表里没有这个配置": "That configuration is not in the list.",
      "写入“当前登录”失败": "Could not save the current login.",
      "已选中该配置，但登录失败（内存不足？重启后会再次尝试）": "That configuration was selected, but login failed (out of memory?). It will be tried again after a restart.",
      "内部错误": "Internal error.",
      "设备正在重启": "The device is restarting.",
      "网关 token 无法解析": "The gateway token could not be parsed.",
      "保存 token 失败": "Could not save the token.",
      "保存失败": "Could not save.",
      "请求过大或为空": "The request is empty or too large.",
      "正在连接刚才收到的网络，请稍候": "Still connecting to the network just received. Please wait.",
      "WPS 已在进行，请按路由器上的 WPS 键": "WPS is already running. Press the WPS button on the router.",
      "WPS 启动失败，请改用本页或 AirKiss": "WPS failed to start. Use this page or AirKiss instead.",
      "请按下路由器的 WPS 键": "Press the WPS button on the router.",
      "未知错误": "Unknown error.",
      "已是最新固件": "This device is already running the latest firmware.",
      "正在升级，请稍候": "An update is already in progress. Please wait.",
      "暂时无法检查更新": "Could not check for updates.",
      "固件清单无效": "The firmware index is invalid.",
      "站点上没有本芯片的固件": "The site has no firmware for this chip.",
      "固件下载失败": "Could not download the firmware.",
      "下载的固件与清单不一致": "The downloaded firmware does not match the index.",
      "内存不足，无法下载固件": "Not enough memory to download the firmware.",
      "升级失败：下载中断": "Update failed: the download was interrupted."
    },
    "zh-Hant": {
      "需要认证：用户名 admin，密码为固件配置的管理口令": "需要驗證：使用者名稱 admin，密碼是韌體設定的管理密碼。",
      "请求体为空或过长": "請求內容是空的或太長。",
      "没有这个服务器": "沒有這個伺服器。",
      "已解绑": "已解除綁定。",
      "分区表里没有可用的 OTA 分区": "分割表裡沒有可用的 OTA 分割區。",
      "固件大小不合法（为空或超过 OTA 分区）": "韌體大小不合法（是空的或超過 OTA 分割區）。",
      "升级失败：不是本芯片的固件，或写入 Flash 出错": "升級失敗：不是這顆晶片的韌體，或寫入 Flash 出錯。",
      "升级失败：固件校验未通过": "升級失敗：韌體檢查未通過。",
      "升级成功，设备正在重启…": "升級成功，裝置正在重新啟動…",
      "清除配置失败": "清除設定失敗。",
      "已恢复出厂，设备正在重启…": "已恢復原廠，裝置正在重新啟動…",
      "设备正在重启…": "裝置正在重新啟動…",
      "缺少 Wi-Fi 名称": "缺少 Wi-Fi 名稱。",
      "Wi-Fi 名称或密码长度不合法（密码需 8~64 个字符）": "Wi-Fi 名稱或密碼長度不合法（密碼需 8～64 個字元）。",
      "写入配置失败": "寫入設定失敗。",
      "已保存，设备正在重启…": "已儲存，裝置正在重新啟動…",
      "本固件不能向管理后端申请配置": "這個韌體不能向管理後端申請設定。",
      "本固件未启用从服务器获取配置": "這個韌體沒有啟用從伺服器取得設定。",
      "token 无法解析（应为服务器签发的网关 JWT）": "token 無法解析（應為伺服器簽發的閘道 JWT）。",
      "这不是网关 token（权限里没有 gateway；访问端 token 不能用来登录网关）": "這不是閘道 token（權限裡沒有 gateway；存取端 token 不能用來登入閘道）。",
      "保存 token 失败（NVS 写入出错）": "儲存 token 失敗（NVS 寫入出錯）。",
      "配置已保存，但写入“当前登录”失败": "設定已儲存，但寫入「目前登入」失敗。",
      "token 已保存，但启动登录失败（内存不足？重启后会再次尝试）": "token 已儲存，但啟動登入失敗（記憶體不足？重新啟動後會再試）。",
      "缺少配置": "缺少設定。",
      "内存不足": "記憶體不足。",
      "内存不足，请稍后重试": "記憶體不足，請稍後再試。",
      "射频复位失败": "射頻重置失敗。",
      "已触发 BSL 烧录模式": "已觸發 BSL 燒錄模式。",
      "已复位射频模块": "已重置射頻模組。",
      "列表里没有这个配置": "清單裡沒有這個設定。",
      "写入“当前登录”失败": "寫入「目前登入」失敗。",
      "已选中该配置，但登录失败（内存不足？重启后会再次尝试）": "已選取該設定，但登入失敗（記憶體不足？重新啟動後會再試）。",
      "内部错误": "內部錯誤。",
      "设备正在重启": "裝置正在重新啟動。",
      "网关 token 无法解析": "閘道 token 無法解析。",
      "保存 token 失败": "儲存 token 失敗。",
      "保存失败": "儲存失敗。",
      "请求过大或为空": "請求太大或是空的。",
      "正在连接刚才收到的网络，请稍候": "正在連線剛才收到的網路，請稍候。",
      "WPS 已在进行，请按路由器上的 WPS 键": "WPS 已在進行，請按路由器上的 WPS 鍵。",
      "WPS 启动失败，请改用本页或 AirKiss": "WPS 啟動失敗，請改用本頁或 AirKiss。",
      "请按下路由器的 WPS 键": "請按下路由器的 WPS 鍵。",
      "未知错误": "未知錯誤。",
      "已是最新固件": "已是最新韌體。",
      "正在升级，请稍候": "正在升級，請稍候。",
      "暂时无法检查更新": "暫時無法檢查更新。",
      "固件清单无效": "韌體清單無效。",
      "站点上没有本芯片的固件": "站台上沒有這顆晶片的韌體。",
      "固件下载失败": "韌體下載失敗。",
      "下载的固件与清单不一致": "下載的韌體與清單不一致。",
      "内存不足，无法下载固件": "記憶體不足，無法下載韌體。",
      "升级失败：下载中断": "升級失敗：下載中斷。"
    },
    ja: {
      "需要认证：用户名 admin，密码为固件配置的管理口令": "認証が必要です。ユーザー名は admin、パスワードはファームウェアに設定した管理パスワードです。",
      "请求体为空或过长": "リクエスト本文が空か、長すぎます。",
      "没有这个服务器": "そのサーバーはありません。",
      "已解绑": "解除しました。",
      "分区表里没有可用的 OTA 分区": "パーティションテーブルに OTA パーティションがありません。",
      "固件大小不合法（为空或超过 OTA 分区）": "ファームウェアのサイズが不正です（空、または OTA パーティションを超えています）。",
      "升级失败：不是本芯片的固件，或写入 Flash 出错": "更新に失敗しました。このチップ用のファームウェアではないか、フラッシュへの書き込みに失敗しました。",
      "升级失败：固件校验未通过": "更新に失敗しました。ファームウェアの検証に通りませんでした。",
      "升级成功，设备正在重启…": "更新しました。デバイスを再起動しています…",
      "清除配置失败": "設定を消去できませんでした。",
      "已恢复出厂，设备正在重启…": "初期化しました。デバイスを再起動しています…",
      "设备正在重启…": "デバイスを再起動しています…",
      "缺少 Wi-Fi 名称": "Wi-Fi 名がありません。",
      "Wi-Fi 名称或密码长度不合法（密码需 8~64 个字符）": "Wi-Fi 名またはパスワードの長さが不正です（パスワードは 8〜64 文字）。",
      "写入配置失败": "設定を書き込めませんでした。",
      "已保存，设备正在重启…": "保存しました。デバイスを再起動しています…",
      "本固件不能向管理后端申请配置": "このファームウェアは管理サーバーに設定を要求できません。",
      "本固件未启用从服务器获取配置": "このファームウェアはサーバーから設定を取得する機能が無効です。",
      "token 无法解析（应为服务器签发的网关 JWT）": "token を解析できません（サーバーが発行したゲートウェイ JWT である必要があります）。",
      "这不是网关 token（权限里没有 gateway；访问端 token 不能用来登录网关）": "これはゲートウェイ token ではありません（gateway 権限がありません。アプリの token ではゲートウェイにログインできません）。",
      "保存 token 失败（NVS 写入出错）": "token を保存できませんでした（NVS の書き込みに失敗）。",
      "配置已保存，但写入“当前登录”失败": "設定は保存しましたが、現在のログインとしての記録に失敗しました。",
      "token 已保存，但启动登录失败（内存不足？重启后会再次尝试）": "token は保存しましたが、ログインを開始できませんでした（メモリ不足？）。再起動後に再試行します。",
      "缺少配置": "設定 ID がありません。",
      "内存不足": "メモリ不足です。",
      "内存不足，请稍后重试": "メモリ不足です。しばらくしてから再試行してください。",
      "射频复位失败": "無線モジュールのリセットに失敗しました。",
      "已触发 BSL 烧录模式": "BSL ブートローダーモードを起動しました。",
      "已复位射频模块": "無線モジュールをリセットしました。",
      "列表里没有这个配置": "一覧にその設定はありません。",
      "写入“当前登录”失败": "現在のログインを保存できませんでした。",
      "已选中该配置，但登录失败（内存不足？重启后会再次尝试）": "その設定は選択しましたが、ログインに失敗しました（メモリ不足？）。再起動後に再試行します。",
      "内部错误": "内部エラーです。",
      "设备正在重启": "デバイスを再起動しています。",
      "网关 token 无法解析": "ゲートウェイ token を解析できません。",
      "保存 token 失败": "token を保存できませんでした。",
      "保存失败": "保存できませんでした。",
      "请求过大或为空": "リクエストが空か、大きすぎます。",
      "正在连接刚才收到的网络，请稍候": "受け取ったネットワークに接続しています。しばらくお待ちください。",
      "WPS 已在进行，请按路由器上的 WPS 键": "WPS はすでに進行中です。ルーターの WPS ボタンを押してください。",
      "WPS 启动失败，请改用本页或 AirKiss": "WPS を開始できませんでした。このページか AirKiss を使ってください。",
      "请按下路由器的 WPS 键": "ルーターの WPS ボタンを押してください。",
      "未知错误": "不明なエラーです。",
      "已是最新固件": "すでに最新のファームウェアです。",
      "正在升级，请稍候": "更新を実行中です。しばらくお待ちください。",
      "暂时无法检查更新": "更新を確認できませんでした。",
      "固件清单无效": "ファームウェアの一覧が不正です。",
      "站点上没有本芯片的固件": "サイトにこのチップ用のファームウェアがありません。",
      "固件下载失败": "ファームウェアをダウンロードできませんでした。",
      "下载的固件与清单不一致": "ダウンロードしたファームウェアが一覧と一致しません。",
      "内存不足，无法下载固件": "メモリ不足でファームウェアをダウンロードできません。",
      "升级失败：下载中断": "更新に失敗しました。ダウンロードが中断しました。"
    },
    ko: {
      "需要认证：用户名 admin，密码为固件配置的管理口令": "인증이 필요합니다. 사용자 이름은 admin이고, 비밀번호는 펌웨어에 설정된 관리 비밀번호입니다.",
      "请求体为空或过长": "요청 본문이 비어 있거나 너무 깁니다.",
      "没有这个服务器": "해당 서버가 없습니다.",
      "已解绑": "제거했습니다.",
      "分区表里没有可用的 OTA 分区": "파티션 테이블에 OTA 파티션이 없습니다.",
      "固件大小不合法（为空或超过 OTA 分区）": "펌웨어 크기가 잘못되었습니다(비어 있거나 OTA 파티션보다 큽니다).",
      "升级失败：不是本芯片的固件，或写入 Flash 出错": "업데이트 실패: 이 칩용 펌웨어가 아니거나 플래시 쓰기에 실패했습니다.",
      "升级失败：固件校验未通过": "업데이트 실패: 펌웨어 검사를 통과하지 못했습니다.",
      "升级成功，设备正在重启…": "업데이트했습니다. 장치를 다시 시작하는 중…",
      "清除配置失败": "구성을 지우지 못했습니다.",
      "已恢复出厂，设备正在重启…": "공장 초기화를 마쳤습니다. 장치를 다시 시작하는 중…",
      "设备正在重启…": "장치를 다시 시작하는 중…",
      "缺少 Wi-Fi 名称": "Wi-Fi 이름이 없습니다.",
      "Wi-Fi 名称或密码长度不合法（密码需 8~64 个字符）": "Wi-Fi 이름 또는 비밀번호 길이가 잘못되었습니다(비밀번호는 8~64자).",
      "写入配置失败": "구성을 쓰지 못했습니다.",
      "已保存，设备正在重启…": "저장했습니다. 장치를 다시 시작하는 중…",
      "本固件不能向管理后端申请配置": "이 펌웨어는 관리 서버에 구성을 요청할 수 없습니다.",
      "本固件未启用从服务器获取配置": "이 펌웨어는 서버에서 구성을 가져오도록 빌드되지 않았습니다.",
      "token 无法解析（应为服务器签发的网关 JWT）": "token을 해석할 수 없습니다(서버가 발급한 게이트웨이 JWT여야 합니다).",
      "这不是网关 token（权限里没有 gateway；访问端 token 不能用来登录网关）": "게이트웨이 token이 아닙니다(gateway 권한이 없습니다. 앱 token으로는 게이트웨이에 로그인할 수 없습니다).",
      "保存 token 失败（NVS 写入出错）": "token을 저장하지 못했습니다(NVS 쓰기 실패).",
      "配置已保存，但写入“当前登录”失败": "구성은 저장했지만 현재 로그인으로 기록하지 못했습니다.",
      "token 已保存，但启动登录失败（内存不足？重启后会再次尝试）": "token은 저장했지만 로그인을 시작하지 못했습니다(메모리 부족?). 다시 시작한 뒤 재시도합니다.",
      "缺少配置": "구성 ID가 없습니다.",
      "内存不足": "메모리가 부족합니다.",
      "内存不足，请稍后重试": "메모리가 부족합니다. 잠시 후 다시 시도해 주세요.",
      "射频复位失败": "무선 모듈 재설정에 실패했습니다.",
      "已触发 BSL 烧录模式": "BSL 부트로더 모드가 시작되었습니다.",
      "已复位射频模块": "무선 모듈이 재설정되었습니다.",
      "列表里没有这个配置": "목록에 그 구성이 없습니다.",
      "写入“当前登录”失败": "현재 로그인을 저장하지 못했습니다.",
      "已选中该配置，但登录失败（内存不足？重启后会再次尝试）": "그 구성을 선택했지만 로그인에 실패했습니다(메모리 부족?). 다시 시작한 뒤 재시도합니다.",
      "内部错误": "내부 오류입니다.",
      "设备正在重启": "장치를 다시 시작하는 중입니다.",
      "网关 token 无法解析": "게이트웨이 token을 해석할 수 없습니다.",
      "保存 token 失败": "token을 저장하지 못했습니다.",
      "保存失败": "저장하지 못했습니다.",
      "请求过大或为空": "요청이 비어 있거나 너무 큽니다.",
      "正在连接刚才收到的网络，请稍候": "방금 받은 네트워크에 연결하는 중입니다. 잠시 기다리세요.",
      "WPS 已在进行，请按路由器上的 WPS 键": "WPS가 이미 진행 중입니다. 공유기의 WPS 버튼을 누르세요.",
      "WPS 启动失败，请改用本页或 AirKiss": "WPS를 시작하지 못했습니다. 이 페이지나 AirKiss를 사용하세요.",
      "请按下路由器的 WPS 键": "공유기의 WPS 버튼을 누르세요.",
      "未知错误": "알 수 없는 오류입니다.",
      "已是最新固件": "이미 최신 펌웨어입니다.",
      "正在升级，请稍候": "업데이트가 이미 진행 중입니다. 잠시 기다리세요.",
      "暂时无法检查更新": "업데이트를 확인하지 못했습니다.",
      "固件清单无效": "펌웨어 목록이 잘못되었습니다.",
      "站点上没有本芯片的固件": "사이트에 이 칩용 펌웨어가 없습니다.",
      "固件下载失败": "펌웨어를 다운로드하지 못했습니다.",
      "下载的固件与清单不一致": "다운로드한 펌웨어가 목록과 일치하지 않습니다.",
      "内存不足，无法下载固件": "메모리가 부족해 펌웨어를 다운로드할 수 없습니다.",
      "升级失败：下载中断": "업데이트 실패: 다운로드가 중단되었습니다."
    }
  };

  var patterns = [
    { re: /^已添加 (.+)（服务器 (.+):(\d+)）$/, key: "added", vars: function (m) { return { id: maskId(m[1]), host: m[2], port: m[3] }; } },
    { re: /^已更新 (.+)（服务器 (.+):(\d+)）$/, key: "updated", vars: function (m) { return { id: maskId(m[1]), host: m[2], port: m[3] }; } },
    { re: /^已保存的配置已满（(\d+)），请先删除一个$/, key: "full", vars: function (m) { return { n: m[1] }; } },
    { re: /^申请失败：([\s\S]*)$/, key: "reqFail", vars: function (m, code) { return { detail: exact(m[1], code) || maskUuids(m[1]) }; } },
    { re: /^正在进入配网，热点 (.+)。断电再开机会继续连接原来的 Wi-Fi。$/, key: "reprov", vars: function (m) { return { ap: m[1] }; } },
    { re: /^已改用 (.+) 登录$/, key: "switched", vars: function (m) { return { id: maskId(m[1]) }; } }
  ];

  function maskId(id) {
    var s = id == null ? "" : String(id).trim();
    if (s.length <= 14) return s;
    return s.slice(0, 8) + "…" + s.slice(-4);
  }

  function maskUuids(s) {
    if (s == null) return "";
    return String(s).replace(/[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}/g, function (m) {
      return maskId(m);
    });
  }

  function copyText(val, btn) {
    var s = val == null ? "" : String(val);
    if (!s) return;
    function done(ok) {
      if (!btn) return;
      btn.textContent = text(ok ? "copied" : "copyFail");
      setTimeout(function () {
        if (btn) btn.textContent = text("copy");
      }, 1500);
    }
    function fallback() {
      try {
        var ta = document.createElement("textarea");
        ta.value = s;
        ta.setAttribute("readonly", "");
        ta.style.position = "fixed";
        ta.style.top = "-9999px";
        ta.style.opacity = "0";
        document.body.appendChild(ta);
        ta.select();
        if (ta.setSelectionRange) ta.setSelectionRange(0, s.length);
        var ok = document.execCommand && document.execCommand("copy");
        document.body.removeChild(ta);
        done(!!ok);
      } catch (e) {
        done(false);
      }
    }
    if (typeof navigator !== "undefined" && navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(s).then(function () { done(true); }, fallback);
    } else {
      fallback();
    }
  }

  function match(tag) {
    var parts, primary, i;
    if (!tag) return null;
    parts = String(tag).toLowerCase().replace(/_/g, "-").split("-");
    primary = parts[0];
    if (primary === "zh") {
      for (i = 1; i < parts.length; i++) {
        if (parts[i] === "hant" || parts[i] === "tw" || parts[i] === "hk" || parts[i] === "mo") return "zh-Hant";
      }
      return "zh";
    }
    if (primary === "en" || primary === "ja" || primary === "ko") return primary;
    return null;
  }

  function resolve(list) {
    var i, hit;
    if (!list) return "en";
    for (i = 0; i < list.length; i++) {
      hit = match(list[i]);
      if (hit) return hit;
    }
    return "en";
  }

  function systemLanguages() {
    var out, i;
    if (typeof navigator === "undefined" || !navigator) return ["en"];
    if (navigator.languages && navigator.languages.length) {
      out = [];
      for (i = 0; i < navigator.languages.length; i++) out.push(navigator.languages[i]);
      return out;
    }
    return [navigator.language || "en"];
  }

  function stored() {
    var saved;
    try {
      if (typeof localStorage === "undefined") return "auto";
      saved = localStorage.getItem(KEY);
      if (saved === "auto" || (saved && packs[saved])) return saved;
    } catch (e) {}
    return "auto";
  }

  function modeNow() {
    if (mode === null) mode = stored();
    return mode;
  }

  function langNow() {
    var current = modeNow();
    if (current === "auto") return resolve(systemLanguages());
    return packs[current] ? current : "en";
  }

  function pack() {
    return packs[langNow()] || packs.en;
  }

  function text(key) {
    var value = pack()[key];
    if (value == null) value = packs.en[key];
    return value == null ? key : value;
  }

  function fmt(key, vars) {
    return text(key).replace(/\{(\w+)\}/g, function (_, name) {
      return vars && vars[name] != null ? String(vars[name]) : "";
    });
  }

  function exact(s, code) {
    var table = replies[code] || replies.en;
    if (table[s]) return table[s];
    if (code !== "en" && replies.en[s]) return replies.en[s];
    return null;
  }

  function tr(s) {
    var code, hit, i, found;
    if (s == null) return "";
    s = String(s);
    code = langNow();
    if (code === "zh") return maskUuids(s);
    hit = exact(s, code);
    if (hit) return hit;
    for (i = 0; i < patterns.length; i++) {
      found = patterns[i].re.exec(s);
      if (!found) continue;
      return fmt(patterns[i].key, patterns[i].vars(found, code));
    }
    return maskUuids(s);
  }

  function bind(select, onChange) {
    var codes = ["en", "zh", "zh-Hant", "ja", "ko"];
    if (!select) return;
    function refill() {
      var current = modeNow();
      var i, opt;
      while (select.firstChild) select.removeChild(select.firstChild);
      opt = document.createElement("option");
      opt.value = "auto";
      opt.textContent = text("langAuto");
      select.appendChild(opt);
      for (i = 0; i < codes.length; i++) {
        opt = document.createElement("option");
        opt.value = codes[i];
        opt.textContent = packs[codes[i]].name;
        select.appendChild(opt);
      }
      select.value = current;
    }
    refill();
    if (!select._oihBound) {
      select._oihBound = true;
      select.addEventListener("change", function () {
        mode = select.value || "auto";
        try {
          if (typeof localStorage !== "undefined") localStorage.setItem(KEY, mode);
        } catch (e) {}
        refill();
        if (onChange) onChange();
      });
    }
  }

  function fwVerOk(s) {
    return typeof s === "string" && /^[0-9A-Za-z._+-]{1,31}$/.test(s);
  }

  function fwDateVer(s) {
    return typeof s === "string" && /^\d{8}-/.test(s);
  }

  function fwShouldUpdate(current, latest) {
    if (!current) return true;
    if (current === latest) return false;
    if (fwDateVer(current) && fwDateVer(latest) && current.slice(0, 8) > latest.slice(0, 8)) return false;
    return true;
  }

  function evalFirmwareIndex(data, meta) {
    var chip = meta && typeof meta.target === "string" ? meta.target : "";
    var flash = meta && typeof meta.flash === "string" && meta.flash ? meta.flash.toLowerCase() : "4mb";
    var current = meta && typeof meta.version === "string" ? meta.version : "";
    var file, maxSize, top, chips, i, it, app, sz;
    if (!/^[a-z0-9]{2,16}$/.test(chip)) {
      return { ok: false, update: false, error: "固件清单无效" };
    }
    if (flash === "4mb") {
      maxSize = 4 * 1024 * 1024;
      file = "gateway-c-" + chip + "-app.bin";
    } else if (flash === "8mb") {
      maxSize = 4 * 1024 * 1024;
      file = "gateway-c-" + chip + "-8mb-app.bin";
    } else if (flash === "16mb" || flash === "32mb" || flash === "64mb" || flash === "128mb") {
      maxSize = 8 * 1024 * 1024;
      file = "gateway-c-" + chip + "-" + flash + "-app.bin";
    } else {
      return { ok: false, update: false, error: "固件清单无效" };
    }
    if (!data || typeof data !== "object" || !fwVerOk(data.version) || !Array.isArray(data.chips)) {
      return { ok: false, update: false, error: "固件清单无效" };
    }
    top = data.version;
    chips = data.chips;
    for (i = 0; i < chips.length; i++) {
      it = chips[i];
      if (!it || typeof it !== "object" || it.chip !== chip) continue;
      if (!fwVerOk(it.version) || it.version !== top) {
        return { ok: false, update: false, error: "固件清单无效" };
      }
      app = it.app;
      sz = app && typeof app.size === "number" ? app.size : NaN;
      if (!app || typeof app !== "object" || app.path !== file ||
          !Number.isFinite(sz) || Math.floor(sz) !== sz || sz < 32 || sz > maxSize) {
        return { ok: false, update: false, error: "固件清单无效" };
      }
      return {
        ok: true,
        current: current,
        latest: top,
        update: fwShouldUpdate(current, top),
        chip: chip,
        flash: flash.toUpperCase(),
        size: sz,
        error: ""
      };
    }
    return { ok: false, update: false, error: "站点上没有本芯片的固件" };
  }

  function checkFirmwareIndex(meta) {
    if (!meta || !meta.indexUrl || !meta.target || typeof fetch !== "function") {
      return Promise.resolve({ ok: false, failed: true, update: false });
    }
    return fetch(meta.indexUrl, { cache: "no-store" }).then(function (r) {
      if (!r.ok) throw new Error("http");
      return r.json();
    }).then(function (data) {
      return evalFirmwareIndex(data, meta);
    }).catch(function () {
      return { ok: false, failed: true, update: false };
    });
  }

  return {
    text: text,
    fmt: fmt,
    tr: tr,
    htmlLang: function () { return pack().htmlLang; },
    bind: bind,
    match: match,
    resolve: resolve,
    setMode: function (next) { mode = next; },
    lang: langNow,
    packs: packs,
    replies: replies,
    evalFirmwareIndex: evalFirmwareIndex,
    checkFirmwareIndex: checkFirmwareIndex,
    maskId: maskId,
    maskUuids: maskUuids,
    copyText: copyText
  };
})();
