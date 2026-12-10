# 素材来源与许可证索引

本文件汇总 `assistant/assets/` 下的素材包。每个包自己的 `SOURCES.md` / `LICENSE.txt` 仍然是权威记录；本文件只做索引。

| 包 | 路径 | 类型 | 许可证 | 来源 | 状态 |
|---|---|---|---|---|---|
| CJK 字体图集 | `fonts/wqy-micro-hei/` | 字体 + 预生成图集 | Apache-2.0（另有 GPLv3 选项） | https://github.com/anthonyfok/fonts-wqy-microhei | 已接入运行时（`font=wqy-micro-hei`） |
| Noto Sans SC 图集（默认） | `fonts/noto-sans-cjk-sc/` | 预生成图集（24 px，烘焙 4070 / 运行时 4066 字形） | OFL-1.1（字体例外） | https://github.com/notofonts/noto-cjk（`Sans/SubsetOTF/SC`） | 已接入运行时（`font=noto-sans-cjk-sc`，默认） |
| 方舟像素图集 | `fonts/ark-pixel/` | 预生成图集（24 px = 2×12 px 网格，烘焙 3956 / 运行时 3952 字形） | OFL-1.1（字体例外） | https://github.com/TakWolf/ark-pixel-font（release 2026.11.10） | 已接入运行时（`font=ark-pixel`） |
| 图标 | `icons/` | 单色矢量图标（16 个程序化字形） | CC0-1.0 | 本项目代码绘制，无第三方文件 | 已接入运行时（`icons:name`） |
| Kenney Particle Pack（3 格图集） | `textures/particles/` | 粒子/星芒 sprite（1536×512 RGBA） | CC0-1.0 | https://github.com/Calinou/kenney-particle-pack（原页 https://kenney.nl/assets/particle-pack） | 已接入运行时（`particles:star_atlas`） |

## 素材包发现规则

- 模型包：`<assets>/models/<pack>/manifest.json`（当前没有随包模型，目录可缺省）。
- 图标包：`<assets>/icons/manifest.json`（包名固定为 `icons`），也接受 `<assets>/icons/<pack>/manifest.json`。
- 纹理包：`<assets>/textures/<pack>/manifest.json`，清单用 `textures` 数组声明；单个纹理 ≤ 2 MB（索引性约束）。
- 场景只使用 `pack:name` 引用；包名限 `[a-z0-9_-]`，素材名限 `[A-Za-z0-9_-]`，拒绝 `/`、`..` 与绝对路径。
- 清单在启动时扫描并缓存；修改清单需要重启。运行时零网络。
- 所有文件必须存在于包目录内，且 `sha256` 与清单一致；缺失或损坏的素材绘制程序化占位体，不崩溃、不空白。

## 规则

- 只接受 CC0-1.0、CC-BY-3.0/4.0、MIT、Apache-2.0；CC-BY-SA 必须显式标注并取得书面同意。
- **OFL-1.1 仅限字体**：项目所有者于 2026-11-25 批准了字体许可证例外，只覆盖离线烘焙的字体图集；模型/图标包使用 OFL 仍会被拒绝。
- 每个包必须有 `LICENSE.txt`、`SOURCES.md`、`manifest.json`（模型包）或等价的来源记录。字体包的等价记录是 `metrics.json` + `LICENSE.txt` + `SOURCES.md`。
- 字体包只保留烘焙产物（`atlas.png` + `metrics.json`）与许可证/来源记录；原始 TTF/OTF/TTC 不进入运行时路径（WQY 的 TTC 是烘焙源，保留在原处）。
- 运行时只读本地文件，不联网下载。
- 预算：单个模型 ≤ 1 MB / 20k 三角形，单个包 ≤ 8 MB，素材根目录 ≤ 30 MB。
- 离线校验：启动时 `AssetRegistry` 检查许可证白名单、`LICENSE.txt`、文件存在性与 sha256；测试 `test_asset_licenses.py` 核对清单 sha256 与体积预算，字体包还会检查 `metrics.json`、pack 名与图集存在性。
