# WV2-P0a 开源参考调研

WV2 采用原生 SVG/Canvas 实现 GNSS 图表，选取约 20 个 Lucide SVG 内联。GNSS 仪表盘主要参考 Septentrio 的信息分组、WebGNSS 的卫星表达和 onodiy 的轻量 SVG 与连接状态。配置和 OTA 参考 SparkFun 的操作反馈。界面布局、样式、星座颜色和交互由本项目独立实现。

**核对口径**　11 个参考仓库均使用 `builds/web-research/` 下已有检出。各仓库记录本地 `git rev-parse HEAD`，源码路径以各自根目录为基准。GitHub 仓库页均可访问，网页快照中未见归档标记。除注明已嵌入或已提交的 gzip 文件外，体积统一用 Python `gzip.compress(data, compresslevel=9, mtime=0)` 在内存中测量，单位为字节（B）。源码样本、独立资源大小之和、单段内联压缩和实际固件产物分别标注。依赖数按各节注明的清单或页面实际引用统计。

**产品边界**　经典 ESP32 SoftAP，普通 HTTP，手机系统门户窗口可用。初始页面的 HTML、CSS、JS、logo 和图标合成单个 gzip，硬限 65,536 B，初始静态资源只请求一次。状态和配置共用同源 WS，HTTP server 最多 3 个 socket，WS 双向 UTF-8 JSON 单帧 ≤1,024 B。P5a 的 `sat` 分页和 `pos` 状态组由总任务卡指定，WS v1 增量兼容。地图瓦片、CDN、外部字体、Service Worker 和 Web Serial 皆不进入生产路径。已有本地 OTA 路由继续承载上传，短帧传递状态和控制。门户布局按当前窗口独立工作，保留本机 HTTP 地址以便系统门户未弹出时打开。依据 [总任务卡](../tasks/WV2-webui-v2.md)、[WS v1](../web/ws-protocol.md)、[WebServer.cpp](../../main/modules/web/WebServer.cpp#L59)。

## 1. Septentrio WebUi

仓库 [septentrio-gnss/WebUi](https://github.com/septentrio-gnss/WebUi)，HEAD `448717e5056927e5453c4993aad6b346bd75963c`。

- **实读**　`data_src/index.html`、`data_src/style.css`、`data_src/chart.js`（许可证头及入口）、`compress_webui.py`、`src/web/WebServerManager.cpp`、`src/gnss/GnssParsers.cpp`、`src/websocket/WebSocketManager.cpp`、`platformio.ini`、`LICENSE`。
- **架构与 UI**　ESP32-S3/Arduino 可启动 SoftAP，SPIFFS 分文件提供 HTML、CSS、JS，HTML 中的交互脚本连接端口 81 的 WS。页面以 hash 视图在仪表盘和配置间切换，顶部显示 Wi-Fi、RTCM、日志等状态，启动面板区分 WS 与接收机就绪。定位、速度、姿态和质量用卡片展示，卫星按过滤器绘原生 Canvas 天空图。源码加载 Chart.js，所读页面的天空图直接调用 Canvas 2D API。 [HTTP 资源](https://github.com/septentrio-gnss/WebUi/blob/448717e5056927e5453c4993aad6b346bd75963c/src/web/WebServerManager.cpp#L117) · [页面代码](https://github.com/septentrio-gnss/WebUi/blob/448717e5056927e5453c4993aad6b346bd75963c/data_src/index.html#L1409)
- **体积与依赖**　HTML/CSS/Chart.js 源文件为 188,861/22,838/208,521 B，随仓库提交的三个 gzip 分别为 34,932/4,309/70,525 B，合计 109,766 B，未含另存的 SVG。页面显式引入 1 个第三方 JS 库 Chart.js 4.5.1。固件主环境另有 4 条 `lib_deps`。
- **许可与决定**　Septentrio 自有代码是 MIT，商用闭源复用可行，随分发保留版权声明及许可文本。若分发 Chart.js，另保留其 MIT 声明。采用状态分层、质量概览、天空图投影和星座筛选思路。原版资源已超预算，跨端口 WS、整批 `gsv_update` 大数组以及按重叠 SVID 范围猜星座也不适合。WV2 从协议显式读取星座，以分页替代整批帧，绘制代码独立实现。 [许可证](https://github.com/septentrio-gnss/WebUi/blob/448717e5056927e5453c4993aad6b346bd75963c/LICENSE) · [卫星整批广播](https://github.com/septentrio-gnss/WebUi/blob/448717e5056927e5453c4993aad6b346bd75963c/src/gnss/GnssParsers.cpp#L388)

## 2. SparkFun RTK Everywhere Firmware

仓库 [sparkfun/SparkFun_RTK_Everywhere_Firmware](https://github.com/sparkfun/SparkFun_RTK_Everywhere_Firmware)，HEAD `3438897bccb934ea0e3eb8f947909d8cac20187d`。

- **实读**　`Firmware/RTK_Everywhere/AP-Config/index.html`，同目录 `src/{main.js,style.css,bootstrap.min.css,bootstrap.min.js,bootstrap.bundle.min.js,jquery-3.6.0.min.js}`（vendor 文件核对头部与引用），`Firmware/RTK_Everywhere/{WebServer.ino,OTA.ino,form.h}`、`Firmware/Tools/{index_html_zipper.py,main_js_zipper.py,png_zipper.py}`、`License.md`。
- **架构与 UI**　ESP32 分路由发送 `form.h` 中的 gzip/PROGMEM 资源，配置经同源 `/ws` 传逗号分隔键值对。AP/局域网配置页按系统、GNSS、网络等分组折叠，根据设备能力显示控件。保存先验证再发送，等设备确认。OTA 界面分检查和开始更新两步，下载由设备连接上游，ESP、GNSS、LoRa、IMU 可分别反馈百分比或错误，最后显示重启。官方手册也描述了手机门户覆盖有限和部分机型经以太网更新。 [Web 配置](https://docs.sparkfun.com/SparkFun_RTK_Everywhere_Firmware/configure_with_browser/) · [Wi-Fi 菜单](https://docs.sparkfun.com/SparkFun_RTK_Everywhere_Firmware/menu_wifi/) · [固件更新](https://docs.sparkfun.com/SparkFun_RTK_Everywhere_Firmware/menu_firmware/) · [OTA 界面状态](https://github.com/sparkfun/SparkFun_RTK_Everywhere_Firmware/blob/3438897bccb934ea0e3eb8f947909d8cac20187d/Firmware/RTK_Everywhere/AP-Config/src/main.js#L2932)
- **体积与依赖**　HTML、main.js、style.css、Bootstrap CSS/两份 JS、jQuery 共 691,046 B，逐文件 gzip 求和 132,022 B。页面载入 2 个第三方库体系（Bootstrap 与 jQuery），Bootstrap bundle 另内置 Popper，且还有单独的图标字体。按 C 数组实数，`form.h` 的 23 个资源共 155,836 B，含图片和字体。严格解压时 `main_js`、`index_html`、两套 logo 共 4 项缺少完整 gzip 尾部。三个生成脚本均跳过倒数第二字节，服务按数组 `sizeof` 发送。源码的重新压缩数据用于预算对比，浏览器对原数组的容错未验证。 [生成脚本](https://github.com/sparkfun/SparkFun_RTK_Everywhere_Firmware/blob/3438897bccb934ea0e3eb8f947909d8cac20187d/Firmware/Tools/main_js_zipper.py#L128)
- **许可与决定**　`License.md` 的 Code 小节将 SparkFun 自有代码列为 MIT，可闭源商业分发，保留 SparkFun 版权及许可。Hardware 小节对硬件和仓库材料给出 CC BY-SA 4.0，材料改编分发涉及署名、许可链接、变更说明及相同方式共享。Bootstrap、jQuery 和字体各有自己的权利边界。采用分组校验、明确保存结果、OTA 阶段及重启提示。舍弃这套 Bootstrap/jQuery、品牌资产、网络 OTA、以 WS 传整批配置和依据帧长分配接收缓冲的做法。WV2 的更新页面使用设备既有本地 OTA 接口。 [许可说明](https://github.com/sparkfun/SparkFun_RTK_Everywhere_Firmware/blob/3438897bccb934ea0e3eb8f947909d8cac20187d/License.md) · [WebServer.ino](https://github.com/sparkfun/SparkFun_RTK_Everywhere_Firmware/blob/3438897bccb934ea0e3eb8f947909d8cac20187d/Firmware/RTK_Everywhere/WebServer.ino#L1567)

## 3. RTKBase

仓库 [Stefal/rtkbase](https://github.com/Stefal/rtkbase)，HEAD `2ce7ce0801c6bcb03bee997aa0bd59d04e4569ea`。

- **实读**　`web_app/templates/{base,status,settings}.html`、`web_app/static/{status,graph,settings}.js`、`web_app/{server.py,requirements.txt,LICENSE.txt}`、根目录 `LICENSE`。
- **架构与 UI**　Linux 上 Flask/Jinja 渲染，Flask-SocketIO 提供状态事件，systemd 管理 RTKLIB 的 str2str 等服务。状态页用 D3 绘制基站、流动站并排卫星条形，用经纬高和地图显示位置及解状态。设置页按设备/服务分组配置，可复用「信号和定位信息并列」和「明确标记服务停止」的交互思路。 [条形与事件](https://github.com/Stefal/rtkbase/blob/2ce7ce0801c6bcb03bee997aa0bd59d04e4569ea/web_app/static/status.js#L155)
- **体积与依赖**　状态页用 Bootstrap、jQuery、Socket.IO、D3、Leaflet 共 5 个库体系、7 份 vendor JS/CSS。7 份 gzip 分别为 24,119/31,003/12,566/53,587/22,104/42,613/3,528 B（依次为 Bootstrap CSS、jQuery、Socket.IO、D3、Bootstrap JS、Leaflet JS、Leaflet CSS）。加 `base/status.html` 和 `status/graph.js` 共 723,007 B，逐文件 gzip 196,730 B，未计图库图片和远程瓦片。后端 requirements 有 41 条版本锁定记录。
- **许可与决定**　根 `LICENSE` 是 AGPLv3，`web_app/LICENSE.txt` 是 GPLv3，`settings.js` 还保留 Emlid ReachView GPL 头。两类许可证允许商业用途，分发派生物要保留版权与许可并满足对应源码义务，AGPL 另对通过网络交互的修改版适用对应源码提供条款。WV2 独立实现条形，舍弃现成代码、地图和多路 Socket.IO。固定 37 条且把缺失信号显示成零的逻辑会造成遮蔽或误读。 [根许可证](https://github.com/Stefal/rtkbase/blob/2ce7ce0801c6bcb03bee997aa0bd59d04e4569ea/LICENSE) · [Web 许可证](https://github.com/Stefal/rtkbase/blob/2ce7ce0801c6bcb03bee997aa0bd59d04e4569ea/web_app/LICENSE.txt)

## 4. WebGNSS

仓库 [WebGNSS/webgnss](https://github.com/WebGNSS/webgnss)，HEAD `a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058`。

- **实读**　`index.html`、`src/{App.tsx,App.module.css,config.ts}`、`src/components/{SkyPlot/SkyPlot,SignalBars/SignalBars,MapView/MapView,StatusBar/StatusBar}.tsx`、`src/hooks/{useGNSS,useSerial}.ts`、`src/services/serial.ts`、`src/parsers/ubx.ts`、`package.json`、`package-lock.json`、`LICENSE`。
- **架构与 UI**　React/TS/Vite，浏览器 Web Serial 读取 NMEA/UBX，reducer 持有状态与滚动轨迹。暗色可分割面板并列展示 Canvas 天空图、Recharts 条形与 Leaflet 轨迹。天空图按星座着色，用空心/实心区分参与解算。条形按星座与 PRN 稳定排序，给出单位、数值和使用状态。 [应用入口](https://github.com/WebGNSS/webgnss/blob/a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058/src/App.tsx) · [条形图](https://github.com/WebGNSS/webgnss/blob/a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058/src/components/SignalBars/SignalBars.tsx#L10)
- **体积与依赖**　`index.html`、`App.tsx`、天空图/条形/地图组件及 `config.ts` 六份样本共 18,828 B，逐文件 gzip 6,597 B。仅这三份组件源码分别 4,785/2,809/2,861 B。6 个直接生产依赖、14 个直接开发依赖，lock 记录 49 个非 `dev` 的非根包路径，含传递项。此检出无生产包实测。
- **许可与决定**　仓库的 MIT 文本允许闭源商用，包含 Aurimas Niekis 版权及许可正文，依赖各保留自身声明。采纳稳定星座配色、参与解算的非颜色标记和信号排序。布局、代码和配色独立实现。Web Serial 需要安全上下文和浏览器支持，远程瓦片与 unpkg 图标也依赖网络，对 HTTP 门户不适用。HDOP 乘常数的估算也不进入接收机精度趋势。 [许可证](https://github.com/WebGNSS/webgnss/blob/a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058/LICENSE) · [地图依赖](https://github.com/WebGNSS/webgnss/blob/a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058/src/components/MapView/MapView.tsx#L9)

## 5. onodiy ESP32 NTRIP Server

仓库 [Averyy/onodiy-esp32-ntrip-server](https://github.com/Averyy/onodiy-esp32-ntrip-server)，HEAD `e68a2c9923a408032ee59403a1f4de27f42178b0`。

- **实读**　`components/web_shell/ui/{index.html,app.css,js/00-core.js,js/10-live.js,js/20-shell.js,js/70-updates.js}`、`components/web_shell/{tools/ui_bundle.py,web_shell.c,web_shell_ws.c}`、`components/web/ui/{product.json,assets.json,js/40-dashboard.js,js/60-receiver.js,js/66-live.js,vendor/manifest.json,vendor/maplibre-LICENSE.txt}`、`components/web/CMakeLists.txt`、`components/um98x_ctl/{um98x_fixcheck.c,um98x_profile.c}`、`components/station/station_core.c`、`LICENSE`。
- **架构与 UI**　ESP-IDF 通用 Web shell 搭配产品 JS 清单，构建时校验组合并分资源 gzip。单个同源 WS 合并快照、增量和事件，卫星明细在独立 HTTP 端点按可见性低频轮询。状态页提供缩略 SVG 天空图、信号概况及断线状态，接收机页有详细 SVG 和可排序表。主题区分系统默认和显式覆盖，读写存储失败时页面仍可工作。OTA 显示进度、结果、取消可用性和重启。 [主题代码](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/components/web_shell/ui/js/20-shell.js#L38) · [卫星轮询](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/components/web/ui/js/40-dashboard.js#L23)
- **体积与依赖**　按随仓库的清单在内存运行 `ui_bundle.py` 的 `load_composition()`/`build()`。25 个组合模块（含生成元数据），8 个资源，合计 gzip 614,347 B。其中自有 HTML/JS/CSS/favicon 四份共 159,077 B，JS 142,171 B，CSS 15,968 B。唯一列为 vendor 的浏览器包 MapLibre GL 6.16.0，主 JS/worker/CSS gzip 295,514/147,976/10,250 B，另有许可资源 1,530 B。设备配置 10 个 HTTP socket、最多 4 个 WS 客户端。
- **许可与决定**　Avery L. 自有代码 MIT，商用闭源可行，保留版权及授权声明。MapLibre 的 BSD 三条款保留版权、条件、免责声明及附随声明，并限制未经许可用项目或贡献者名义背书。根许可明确排除 Unicore 固件包。参考原生 SVG、按页调度、断线标记、退避和存储降级。生产使用单页、每页单 WS 和受限分页，舍弃独立资源、地图/worker、HTTP 卫星轮询与它的连接配置。 [许可证](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/LICENSE) · [HTTP 限额](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/components/web_shell/web_shell.c#L56)

## 6. ESP32 RTK Gateway

仓库 [LarryKarhu/esp32-rtk-gateway](https://github.com/LarryKarhu/esp32-rtk-gateway)，HEAD `b119aa278acd59fdc1857578d130e4e72010ebb2`。

- **实读**　`www/{dashboard.html,config.html,app-lite.css}`、`www/c/{api,nav,runtime,gnss,dashboard}.js`、`main/web_server.c`、`LICENSE`。
- **架构与 UI**　ESP-IDF HTTP 服务从 SPIFFS 提供多个页面和原生 JS，仪表盘通过 REST 串行拉取不同频率的状态，对紧张的资源状态延长轮询。UI 以卡片、字面状态、卫星表格显示 GNSS、NTRIP、LoRa、链路和内存。卫星表有显式缺失态、星座使用数、方位/仰角、C/N₀、是否使用和 age。
- **体积与依赖**　仪表盘首组是 1 HTML、1 CSS、7 JS，合计 78,320 B，逐文件 gzip 17,264 B。18 份 `www/` 跟踪文件（含 favicon 和其他页面）合计 158,454 B，逐文件 gzip 33,370 B。仪表盘引用 0 个第三方浏览器库。该固件配 6 个 HTTP socket，源码压缩量是对比值。
- **许可与决定**　上游 GPLv3 允许商用，分发派生软件须保留版权/许可并满足对应源码义务，WV2 闭源部分不移植其代码。借鉴稀疏的诊断卡、可读卫星表与资源紧张时延后低优先级刷新。舍弃多页、并列静态请求和 REST 轮询架构，避免引入额外 socket 竞争。 [许可证](https://github.com/LarryKarhu/esp32-rtk-gateway/blob/b119aa278acd59fdc1857578d130e4e72010ebb2/LICENSE) · [调度](https://github.com/LarryKarhu/esp32-rtk-gateway/blob/b119aa278acd59fdc1857578d130e4e72010ebb2/www/c/dashboard.js#L42) · [卫星表](https://github.com/LarryKarhu/esp32-rtk-gateway/blob/b119aa278acd59fdc1857578d130e4e72010ebb2/www/c/gnss.js#L181)

## 7. RTKino

仓库 [flyingsurveyor/RTKino](https://github.com/flyingsurveyor/RTKino)，HEAD `9d188628f3be87d42e85302206500be575a01348`。

- **实读**　`lib/WebUI/WebUI.cpp`（页面头、测量和放样 JS、COGO 端点）、`lib/WebUI/LeafletAssets.h`、`lib/GeoMath/GeoMath.h`、`docs/web-flasher/{index.html,manifest.json}`、`src/main.cpp`（AP 入口）、`platformio.ini`、`LICENSE`、`THIRD_PARTY_NOTICES.md`、`ETHICAL_USE.md`。
- **架构与 UI**　ESP32-S3/Arduino WebServer 动态分块发送 HTML 和内嵌 JS，单独服务 PROGMEM CSS。窄屏抽屉导航、卡片、定位状态和质量对话框面向外业。测量页串行轮询并显示进度、当前 hAcc 和结果。放样页用 Canvas 罗盘并支持北向显示。另有独立 Web flasher 页面，从 unpkg 加载 esp-web-tools。
- **体积与依赖**　`WebUI.cpp` 382,821 B，含 C++ 和多页模板，单独压缩 77,906 B。其 CSS 字面量 8,041 → 2,331 B。被核对的设备测量/放样页面使用 0 个第三方浏览器库。在该提交的 C++/HTML 源码中未找到 `LeafletAssets.h` 的引用，其 CSS/JS 字面量分别为 10,979 → 2,709 B、147,554 → 42,606 B，列作库存资产。Web flasher HTML 9,358 → 2,885 B，另有 1 个 CDN 模块、24,459 B 的 logo 和 419 B 的 manifest。固件 PlatformIO 公共清单 5 条 `lib_deps`。
- **许可与决定**　RTKino 自有代码 AGPLv3，GeoMath 标为 AGPL-3.0-or-later，商用与著作权声明、许可证、源码提供义务并存。若分发独立第三方资产，其许可需分别核对。采用质量和进度放在任务操作附近的思路，自行实现。舍弃动态多页、多个定时轮询和外部刷写器，普通 HTTP 门户无 Web Serial 保证。GeoMath 的球面距离/方位分解可供理解，WV2 的厘米级 ENU 使用椭球/切平面。 [许可证](https://github.com/flyingsurveyor/RTKino/blob/9d188628f3be87d42e85302206500be575a01348/LICENSE) · [测量页源码](https://github.com/flyingsurveyor/RTKino/blob/9d188628f3be87d42e85302206500be575a01348/lib/WebUI/WebUI.cpp#L5310)

## 8. Tabler

仓库 [tabler/tabler](https://github.com/tabler/tabler)，HEAD `d0c260898b3a813bd9c22b3fc4893ec32c28ff3e`。

- **实读**　`core/scss/tabler.scss`、`core/scss/{bootstrap/_root,_variables,_variables-dark,layout/_navbar,ui/_cards,ui/_forms,ui/_tables,ui/_status}.scss`、`core/package.json`、`LICENSE`、`core/js/src/bootstrap/LICENSE`。
- **架构与 UI**　Bootstrap 派生 Sass 生成 CSS 变量，根层提供颜色和主题映射，模块消费表面、边框和交互状态 token。侧栏可折叠并保留图标位置，卡片和表格用共享间距与边界呈现层级，表格可滚动并有键盘焦点样式，状态标签以字色、淡背景、圆点表达。
- **体积与依赖**　上述八份 Sass 样本以换行连接共 173,643 B，gzip 36,405 B，含变量、侧栏、card、form、table、status。此 SHA 无本地 `core/dist` 成品。core 清单 1 个直接运行依赖 Popper、1 个可选 peer、35 个开发依赖。源码样本的数字不用于推断某个已编译主题大小。
- **许可与决定**　Tabler core MIT，可闭源商用，保留 Tabler Authors 的版权及许可。若复制随附 Bootstrap 代码也遵守其 MIT 版权与许可。参考浅色和深色主题下的表面、边界、状态色和焦点 token，以及窄屏表格和导航布局。只实现本项目需要的 CSS，舍弃整套框架、交互动效和外部资源。 [许可证](https://github.com/tabler/tabler/blob/d0c260898b3a813bd9c22b3fc4893ec32c28ff3e/LICENSE) · [变量输出](https://github.com/tabler/tabler/blob/d0c260898b3a813bd9c22b3fc4893ec32c28ff3e/core/scss/bootstrap/_root.scss#L6)

## 9. shadcn/ui

仓库 [shadcn-ui/ui](https://github.com/shadcn-ui/ui)，本地目录 `ui/`，HEAD `c1ead5c92572ce6e95dc7bb3221feaf2b3aa59a7`。

- **实读**　`apps/v4/app/globals.css`、`apps/v4/registry/bases/base/ui/{button,input,select,switch,dialog,tabs,alert,toast,sidebar}.tsx`、`LICENSE.md`。
- **架构与 UI**　所读 Base registry 把 React primitives、Tailwind 及 CSS 状态选择器组合为组件。全局以 `background`、`foreground`、`muted`、`destructive`、`ring`、`radius` 和 sidebar 变量替换 light/dark。Button/Input 明确禁用与占位样式，Select 的弹层受可用高度和触发宽度约束，Switch 有扩展触控区，Tabs 区分选中与焦点。Dialog 有遮罩及具名关闭动作，Alert 有 `role="alert"`，Toast 设窄屏视口及关闭动作，Sidebar 手机端使用 Sheet。
- **体积与依赖**　9 个 TSX 加主题 CSS 以换行连接共 59,056 B，gzip 12,002 B。9 个 TSX 有 20 个不同的 import 路径，直引的外部包族是 React、Base UI、cva（三类），另有 `cn` 和仓库内组件/钩子，CSS 还引用 Tailwind 等。数字只覆盖 TSX/CSS 源码。
- **许可与决定**　shadcn 自有代码 MIT，允许闭源商用，保留 shadcn 版权及许可。套用组件源码还需核对 React、Base UI、cva、Tailwind 与图标各自声明。采纳可见焦点、disabled/invalid、触控面积、对话框焦点归还、移动导航和语义 token 模型。用原生控件及少量自有样式实现，省去 React/primitive 链、动画 Tailwind 和多层 toast 堆叠。 [许可证](https://github.com/shadcn-ui/ui/blob/c1ead5c92572ce6e95dc7bb3221feaf2b3aa59a7/LICENSE.md) · [主题 token](https://github.com/shadcn-ui/ui/blob/c1ead5c92572ce6e95dc7bb3221feaf2b3aa59a7/apps/v4/app/globals.css#L99)

## 10. Lucide

仓库 [lucide-icons/lucide](https://github.com/lucide-icons/lucide)，HEAD `721d17899262fa615d81d3f43ec9d1096ff353a7`。

- **实读**　末尾清单所列 20 个 `icons/<name>.svg`，三个圆形或三角符号的同名 `.json`（核对 Feather 旧名），`docs/guide/static/{getting-started,svg-sprite}.md`、`docs/license.md`、`LICENSE`。
- **架构与 UI**　独立 SVG 使用 24×24 viewBox 和 `currentColor` 描边。取单文件的几何元素，使用 CSS 统一尺寸、轮廓与主题色，适合按钮、导航和状态。纯装饰图形设置 `aria-hidden`，仅图标按钮由外层按钮提供可访问名称。
- **体积与依赖**　20 个原 SVG 拼接 7,499 → 1,191 B。实体内联估算为每种放一个，短 SVG 壳加同一份样式 4,543 → 1,171 B，0 个运行包和静态请求。详细口径见图标汇总。
- **许可与决定**　ISC 允许商用闭源复用，各份副本保留 Lucide 的版权及许可。该文件另给 Feather 衍生图标 MIT 许可及 Cole Bemis 版权；选中集含这些图标的历史别名，故发布时同带两份声明。采用按需内联，舍弃完整 sprite、图标字体、CDN 和 JS 图标库。 [许可证](https://github.com/lucide-icons/lucide/blob/721d17899262fa615d81d3f43ec9d1096ff353a7/LICENSE) · [单个 SVG 示例](https://github.com/lucide-icons/lucide/blob/721d17899262fa615d81d3f43ec9d1096ff353a7/icons/satellite.svg)

## 11. uPlot

仓库 [leeoniya/uPlot](https://github.com/leeoniya/uPlot)，HEAD `06f1a9c32052447f7edef51db7a2f5cd89c3c14a`，manifest 版本 1.6.32。

- **实读**　`src/{uPlot.js,dom.js,paths/linear.js}`、`demos/{sine-stream.html,path-gap-clip.js,scatter.html,lib/scatterPlugin.js}`、`dist/{uPlot.iife.min.js,uPlot.esm.js,uPlot.min.css}`（产物入口与体积）、`package.json`、`LICENSE`。
- **架构与 UI**　Canvas 2D 绘制数据，DOM/CSS 提供图例、交互层和样式。数据用对齐的数组交给 `setData()`，折线支持缺口。散点 demo 采用独立 X/Y 数组并取消连线，插件可批量绘制，鼠标命中可引入 Flatbush。
- **体积与依赖**　库清单 0 个直接运行依赖。IIFE min JS 80,945 → 34,047 B，CSS 3,159 → 1,216 B。以 `<style>` 和 `<script>` 包成同一段为 84,136 → 35,118 B，约占整页预算 53.6%。未计图表调用和示例插件。
- **许可与决定**　MIT，允许闭源商用，保留 Leon Sorokin 版权及许可证。借鉴有限时间窗、断点和独立坐标轴，舍弃库依赖。成本主要来自通用时轴、图例、交互和刻度能力，天空图仍要另画。 [许可证](https://github.com/leeoniya/uPlot/blob/06f1a9c32052447f7edef51db7a2f5cd89c3c14a/LICENSE) · [折线路径](https://github.com/leeoniya/uPlot/blob/06f1a9c32052447f7edef51db7a2f5cd89c3c14a/src/paths/linear.js#L145)

## 四类图的实现参考

| 图 | 最值得借鉴的实现及算法 | WV2 设计结论 |
| --- | --- | --- |
| 天空图 | **onodiy** `components/web/ui/js/66-live.js:35–82`，原生 SVG，仰角线性映射到半径 `r=R(90−el)/90`，方位角从北顺时针，`x=cx+r·sin(az)`、`y=cy−r·cos(az)`，三角函数使用弧度。0/30/60°画环，90°是中心。缩略图用星座颜色和信号明暗。**WebGNSS** `src/components/SkyPlot/SkyPlot.tsx:98–126` 用实心/空心表示用于解算，`src/config.ts:12–21` 集中定义星座颜色。 [onodiy](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/components/web/ui/js/66-live.js#L35-L82) · [WebGNSS Canvas](https://github.com/WebGNSS/webgnss/blob/a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058/src/components/SkyPlot/SkyPlot.tsx#L98-L126) · [色表](https://github.com/WebGNSS/webgnss/blob/a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058/src/config.ts#L12-L21) | 按 `(星座, SVID)` 取点和配色，天空图与条形图共用自有 light/dark 调色 token，未知星座中性色。保留 0°地平线，跳过无效角度和地平线以下卫星，参与解算另外用实心/空心表示。 |
| C/N₀ 条形图 | **WebGNSS** `src/components/SignalBars/SignalBars.tsx:10–25,34–68` 按星座、SVID 排序，过滤缺失值，固定 0–55 刻度，星座色和透明度编码。「SNR」来自组件当前标记，UBX 入口实际上来自 C/N₀（`src/parsers/ubx.ts:630–647`）。**onodiy** `components/web/ui/js/66-live.js:35–43` 取各频段有效值中的最大值，无该数据再用 sky report。**RTKBase** `web_app/static/graph.js:93–125` 提供成对条形几何供对比。 [WebGNSS](https://github.com/WebGNSS/webgnss/blob/a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058/src/components/SignalBars/SignalBars.tsx#L10-L68) · [onodiy 频段聚合](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/components/web/ui/js/66-live.js#L35-L43) · [RTKBase](https://github.com/Stefal/rtkbase/blob/2ce7ce0801c6bcb03bee997aa0bd59d04e4569ea/web_app/static/graph.js#L93-L125) | 原生 SVG `rect` 表示强度（dB-Hz），高度按固定线性刻度，保留超轴原值和缺测态。横向空间不足时可滚动，短星座标识与卫星号保持可辨。若后端给出多个频段，概览用最强有效值，明细区分各频段。 |
| 精度趋势 | **uPlot** `demos/sine-stream.html:80–109,157–174` 展示对齐时间轴和固定长度的滚动窗，`demos/path-gap-clip.js:3–16` 用 null 表示缺口。数据语义参考 **WebGNSS** `src/hooks/useSerial.ts:182–190` 的接收机 hAcc 毫米转米，以及 **Gateway** `www/c/gnss.js:166–175` 的水平、垂直精度分开。所读 GNSS 页面给出了当前值或测量进度，滚动折线参考来自 uPlot 的通用示例。 [uPlot 滚动窗](https://github.com/leeoniya/uPlot/blob/06f1a9c32052447f7edef51db7a2f5cd89c3c14a/demos/sine-stream.html#L80-L109) · [缺口](https://github.com/leeoniya/uPlot/blob/06f1a9c32052447f7edef51db7a2f5cd89c3c14a/demos/path-gap-clip.js#L3-L16) · [WebGNSS 数据源](https://github.com/WebGNSS/webgnss/blob/a19f3730bc0e6208000fa16a8ba4d4a7a6e9b058/src/hooks/useSerial.ts#L182-L190) · [Gateway](https://github.com/LarryKarhu/esp32-rtk-gateway/blob/b119aa278acd59fdc1857578d130e4e72010ebb2/www/c/gnss.js#L166-L175) | 使用接收机报告的有单位精度和时间戳，在浏览器保留有界样本窗口，按时间绘制，失锁/缺测/断连形成断点，重复样本不增加历史。精度字段的语义以 P5a 协议为准，HDOP 不转换成 hAcc。 |
| ENU 散点 | **onodiy** `components/um98x_ctl/um98x_profile.c:491–501` 做 WGS84 LLH→ECEF，`components/um98x_ctl/um98x_fixcheck.c:153–184` 以参考点为原点，用椭球 ECEF 差的东/北分量处理站点偏移，源程序水平分量使用相同高度，而垂直量使用「参考高度减实测椭球高」。`components/station/station_core.c:416–443` 对 E/N 样本限时限量。绘制参考 **uPlot** `demos/scatter.html:52–79` 与 `demos/lib/scatterPlugin.js:4–22` 的独立 X/Y 和无连线点。所读前端未发现把实时 GNSS 解转换成 ENU 后直接绘成散点的实现。 [LLH→ECEF](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/components/um98x_ctl/um98x_profile.c#L491-L501) · [局部投影](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/components/um98x_ctl/um98x_fixcheck.c#L153-L184) · [窗口](https://github.com/Averyy/onodiy-esp32-ntrip-server/blob/e68a2c9923a408032ee59403a1f4de27f42178b0/components/station/station_core.c#L416-L443) · [绘制](https://github.com/leeoniya/uPlot/blob/06f1a9c32052447f7edef51db7a2f5cd89c3c14a/demos/scatter.html#L52-L79) | 对实际样本和固定参考点分别使用椭球高做 LLH→ECEF，再将差向量旋转到参考点的 E/N/U。U 向上为正，沿用同一参考点直到用户清零或切换数据来源。E 向右、N 向上，X/Y 同比例显示米，标记原点及最新样本，避免拉伸点云。ENU 是相对分布，接收机报告的精度另读字段。 |

若 `φ₀,λ₀` 为参考纬经度（弧度），`dx,dy,dz` 为样本减原点的 ECEF 米制差值，WV2 的标准局部投影为

```text
E = −sin(λ₀)·dx + cos(λ₀)·dy
N = −sin(φ₀)·cos(λ₀)·dx − sin(φ₀)·sin(λ₀)·dy + cos(φ₀)·dz
U =  cos(φ₀)·cos(λ₀)·dx + cos(φ₀)·sin(λ₀)·dy + sin(φ₀)·dz
```

## 图表和连接方案

天空图与 C/N₀ 条形优先用可缩放的原生 SVG。精度趋势用 SVG path，ENU 散点使用 Canvas 2D 绘制有界点窗，提供文字说明和最近值。两种渲染均无第三方运行依赖，先聚合当前 `sat` 周期的页再替换旧快照，未收齐时保留旧快照并允许其过期。仅在有效快照/样本或尺寸改变后排队绘制。重连或页面恢复可见时从同一 WS 恢复状态，保持直达手机门户、离线使用和少连接的约束。

| 实测口径 | 原始 B | gzip B |
| --- | ---: | ---: |
| Septentrio 原生 Canvas 网格、投影和点绘片段，`data_src/index.html:1840–1923` | 3,132 | 816 |
| onodiy 原生 SVG 天空图片段，`components/web/ui/js/66-live.js:35–82` | 2,856 | 1,251 |
| uPlot 预构建 min IIFE 单文件 | 80,945 | 34,047 |
| uPlot CSS 单文件 | 3,159 | 1,216 |
| uPlot JS/CSS 各加内联标签，作为一段压缩 | 84,136 | 35,118 |
| 当前 `pack_ui()` 内联基准 | 67,020 | 20,983 |
| 相同基准在 `</body>` 前仅加 uPlot 内联段 | 151,156 | 56,024 |

原生行是可核对的渲染源码片段，未计共享函数、交互或完整四图。将 uPlot 实际压入现有基准的增量为 35,041 B，余 9,512 B 给 WV2 新页面、图标、遥测与调用代码。精度趋势和 ENU 的交互先维持有限采样、断点和读数，因此选择原生实现。WV2 四图与全页生产包的实际尺寸留待 P5b/P6。

## 图标清单与署名

| 用途 | Lucide 文件名（省略 `.svg`） |
| --- | --- |
| 概览与配置入口 | `layout-dashboard`、`satellite`、`radio`、`wifi`、`settings`、`wrench` |
| 更新、下载、权限和帮助 | `upload`、`download`、`shield-check`、`circle-question-mark` |
| 导航与刷新 | `menu`、`x`、`chevron-down`、`refresh-cw` |
| 结果和告警 | `check`、`triangle-exclamation-point`、`circle-exclamation-point` |
| Light / Dark / System | `sun`、`moon`、`monitor` |

以各文件 `<svg>` 内去掉元素间空白后的 `path`、`circle` 等几何为准，20 份共 3,153 B，拼接后 gzip 987 B。每种内联一次，加短 SVG 壳、统一的 `currentColor` CSS，估计 4,543 B 原始、1,171 B gzip。实际使用次数、view markup 和许可证文本会改变增量。选集有旧名 `help-circle`、`alert-triangle`、`alert-circle` 对应的衍生图标，也有 `check`、`chevron-down`、`download` 等明列图标。将上游完整 `LICENSE` 随源代码和产品分发保留，在 minify 后仍随 WebUI 交付，例如放在保留的 HTML 注释，同时保留 Lucide ISC 的版权和授权声明与 Feather MIT 的版权和许可声明。 [Lucide 许可](https://github.com/lucide-icons/lucide/blob/721d17899262fa615d81d3f43ec9d1096ff353a7/LICENSE)

## 执行与验证记录

唯一交付文件为 `docs/reports/WV2-P0a-research.md`。参考项目的完整视觉设计、品牌资产和未授权代码禁止直接复制。除拟采用的 Lucide 几何及对应声明外，本报告选定的是可独立实现的算法、信息组织和交互思路。任务卡的克隆步骤按用户指示使用已有检出，其他交付契约无偏离。

| 命令或检查 | 结果 |
| --- | --- |
| `git -C builds/web-research/<name> rev-parse HEAD`、`git -C … remote get-url origin`、`git -C … ls-files` | PASS，11 个本地检出均核对，逐节列出实际阅读的前端源码。 |
| `rg -n`、`nl -ba`、`sed -n` | PASS，定位并读取 UI、WS/HTTP、OTA 与绘图算法。 |
| `python3 -B -` 在内存测量 gzip、解析包清单并调用 onodiy 的 `load_composition()/build()`、本项目的 `pack_ui()` | PASS，汇总为各节体积，无输出构建文件。 |
| `python3 -B -` 严格校验 SparkFun `form.h` gzip 尾部 | FAIL，23 项中 4 项尾部不完整，另 19 项可完整解压。该结果属于上游提交；已用生成脚本核对。 |
| `curl -fsSL --max-time 6 https://api.github.com/repos/septentrio-gnss/WebUi` | BLOCKED，本机代理连接失败。随后通过网页工具读取 GitHub 仓库页与 SparkFun 官方手册。 |
| `git status --short --untracked-files=normal`、`sha256sum --quiet -c docs/frozen.sha256` | PASS，保留原有未跟踪任务卡，工作区本次只增加本报告，冻结文件校验通过。 |
| `python3 -B -` 校验报告的 SHA、源码链接、图标清单及末行 | PASS，逐项与本地检出匹配。 |
| 克隆、npm 安装、软件构建、手机门户实机、ESP32 socket/堆与 OTA 实机检查 | NOT_RUN，本任务仅源码调研和内存中静态量测。WebGNSS、Tabler、shadcn 的完整成品大小以及手机环境和资源占用均未验证。 |

WV2-P0a FINISHED
