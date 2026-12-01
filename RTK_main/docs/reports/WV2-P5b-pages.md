# WV2-P5b 卫星与定位页面

分支 `wv2/p5b-pages`，基线 `2778d6e`。

## 改动

- WebSocket v1 解码器按帧校验 `sats` 和 `pos`。无效遥测整帧丢弃并计数，每个有效帧整体替换对应快照，断开时清空。P0b 草案的分页 `sat` 形状退回未知帧处理。
- Satellites 和 Position 在 Monitor 组显示，移动端从 More 进入。两页共享一个订阅，互切时保留订阅，离开后退订，连接恢复后重新订阅。旧固件缺少能力或拒绝订阅时显示 “Requires firmware support”。
- Satellites 提供北向朝上的天空图、按星座分组的 C/N₀、在视/跟踪/参与解算计数及逐星表格。天空图和表格支持选择卫星，星座筛选同时应用于图表、表格和计数。未知角度在表中显示 Unavailable，未跟踪信号有单独状态。
- Position 显示九位小数经纬度、MSL 高、geoid、椭球高、精度、DOP 及定位详情。历史保存最多 120 点，包含 HACC、DOP、参与解算卫星数及 ENU。接收时间驱动 HACC 和 DOP 趋势，ENU 以首个完整定位为原点。清空历史会重置原点，隐藏标签页暂停图表重绘。
- Python mock 为 `fixed`、`none` 等场景提供连接级订阅与确定性数据。固定解含 30 颗卫星、26 颗跟踪、22 颗参与解算，另含两个未知角度位置。定位每秒缓慢漂移。自检通过真实本机 WebSocket 验证订阅隔离、幂等 ACK、退订及载荷。
- 更新 P0b 功能矩阵与遥测矩阵，重建 `main/web/ui/app.js` 和 `app.css`。生产包复用英文词典的键顺序来内嵌中文文案，并移除只供组件陈列页使用的图标几何。ISC 与 MIT 许可正文均保留。

## 门禁与体积

浏览器使用任务指定的 Chromium，mock 和 gallery 端口分别为 `8815` 和 `8816`。有本机 socket 的测试通过回环权限运行。

| 命令 | 结果 |
| --- | --- |
| `npm run typecheck` | PASS |
| `npm run lint` | PASS，TypeScript 源码限制 |
| `npm run lint:css` | PASS，Safari 12 CSS 与语义颜色 |
| `npm run check:cycles` | PASS |
| `npm run check:contrast` | PASS，124 对，最低 3.28 |
| `npm run check:fm` | PASS，88 项有页面分配和测试对应 |
| `npm run check:dist` | PASS，5 个文件在两次独立构建中逐字节一致 |
| `npm run test` | PASS，18 文件，156 项（148 单元、8 WebSocket 集成） |
| `npm run e2e -- --workers=5` | PASS，112 项，含 5 项遥测行为及 18 项新视觉基线 |
| `npm run build:ui` | PASS，门禁后重新生成，gzip 65,478 B |
| `python3 -B tools/web_mock/web_mock.py --selftest` | PASS，34 个场景及 HTTP、WS、OTA 自检 |
| `sha256sum -c docs/frozen.sha256` | PASS，161 项 |
| `git diff --check` | PASS |

固件可内嵌页面原始大小 204,596 B，gzip 为 **65,478 B**。相对分支基线 59,285 B 增加 6,193 B，距 65,536 B 硬上限还有 58 B。

## 截图与视觉基线

16 张截图保存在 `RTK_main/builds/web-artifacts/p5b/`。下表每格对应后缀 `-light-1440x900.png`、`-dark-1440x900.png`、`-light-390x844.png`、`-dark-390x844.png` 各一张。

| 页面 | fixed 文件前缀 | none 文件前缀 |
| --- | --- | --- |
| Satellites | `p5b-satellites-fixed` | `p5b-satellites-none` |
| Position | `p5b-position-fixed` | `p5b-position-none` |

视觉基线只新增 Satellites 和 Position 两页的上述 16 张，以及 360×640 中文浅色固定解的 `p5b-satellites-fixed-zh-light-360x640.png` 和 `p5b-position-fixed-zh-light-360x640.png`，共 18 张。Overview 和组件陈列继续使用基线分支 `3e45247` 的原图。

## 未解决与验证范围

- 逐频点筛选和 VACC 仍依赖后端提供数据，已在遥测矩阵标记 REQUIRES BACKEND。
- 当前 gzip 余量 58 B。后续改动需继续用 `check:dist` 核对固件页面体积。
- P5b 已完成 mock 和浏览器验证。固件联调与硬件验证状态为 NOT_RUN。

FINISHED
