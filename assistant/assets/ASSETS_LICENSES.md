# 素材来源与许可证登记

本文件是 `assistant/assets/` 的许可证总账。每个包内的 `SOURCES.md` /
`LICENSE.txt` 仍是权威记录；本表用于一眼核对来源、许可证与体积。

运行时只读本地文件，不联网。`scene_preview --asset-check` 会校验许可证白名单、
`LICENSE.txt`、文件存在性、sha256、单文件预算与整个素材根目录的 30 MB 预算。

| 包 / 路径 | 内容 | 许可证 | 来源 URL | 体积 |
|---|---|---|---|---|
| `models/kenney/` | 低模 3D（21 个 OBJ，家具） | CC0-1.0 | https://kenney.nl/assets/furniture-kit | 见包内清单 |
| `models/kenney-space/` | 低模 3D（8 个 OBJ，太空） | CC0-1.0 | https://opengameart.org/content/space-kit（原页 https://kenney.nl/assets/space-kit） | 见包内清单 |
| `textures/particles/` | 3 格 512 px 粒子/星芒图集 `star_atlas.png`（1536×512） | CC0-1.0 | https://github.com/Calinou/kenney-particle-pack/tree/ab7086639ee73be31abd87feb21bf1402d4e8144/addons/kenney_particle_pack（原页 https://kenney.nl/assets/particle-pack） | 244,625 B |
| `textures/klina-panels/` | 2 张 256×256 RGB 船体/格栅贴图（离线脚本生成） | CC0-1.0 | 本项目 `generate_textures.py`，无下载 | 58,464 B |
| `textures/kenney-textures/` | 6 张 256×256 单色面板/格栅贴图（Prototype Textures 精选） | CC0-1.0 | https://kenney.nl/assets/prototype-textures（镜像 https://github.com/ETdoFresh/kenney.nl @ 45df48c） | 18,242 B |
| `textures/sbs-textures/` | 22 张 256×256 单色材质贴图（Synthetic + Grid packs 精选） | CC0-1.0 / Public Domain | https://opengameart.org/content/synthetic-texture-pack、https://opengameart.org/content/texture-grid-pack | 918,083 B |
| `textures/planets/` | 2 张 512×256 等距圆柱行星反照率贴图（地球 Blue Marble、月球 LRO/LOLA） | 公有领域（NASA）；包声明 CC0-1.0 | https://visibleearth.nasa.gov/collection/1484/blue-marble、https://svs.gsfc.nasa.gov/4720 | 334,574 B |
| `icons/` | 16 个程序化单色线框图标，无第三方文件 | CC0-1.0 | 本项目代码绘制 | 仅 manifest |
| `fonts/noto-sans-cjk-sc/` | 预生成 CJK 字体图集 | OFL-1.1（字体例外） | https://github.com/notofonts/noto-cjk | 见包内记录 |
| `fonts/wqy-micro-hei/` | 预生成 CJK 字体图集 | Apache-2.0（另有 GPLv3） | https://github.com/anthonyfok/fonts-wqy-microhei | 见包内记录 |
| `fonts/ark-pixel/` | 预生成像素字体图集 | OFL-1.1（字体例外） | https://github.com/TakWolf/ark-pixel-font | 见包内记录 |

## 本次扩充（asset-library-v1）

- **Kenney Particle Pack 1.1**（CC0-1.0），从 Godot 打包镜像取
  `star_06.png`、`star_09.png`、`light_01.png` 三张 512×512 RGBA sprite，
  并排拼成一张 1536×512 图集 `textures/particles/star_atlas.png`。
  原文件未做像素修改；图集只做空间拼接。来源、commit 与每个 cell 的用途见
  `textures/particles/SOURCES.md`。
- 运行时引用：`particles:star_atlas`。纹理类别是 asset 管线的最小扩展：
  清单键 `textures`、发现目录 `<assets>/textures/<pack>/`、单文件预算 2 MB。
- 单文件 244,625 B，远低于 2 MB；整个素材根目录仍在 30 MB 预算内。

## 本次扩充（asset-texture-v1）

- **Klina hull panels**（CC0-1.0，本项目原创）：`textures/klina-panels/` 内的
  `hull_panels.png` 与 `metal_grille.png` 均为 256×256 RGB，由同目录
  `generate_textures.py` 用整数哈希确定性生成，无下载、无 `random`、无时钟。
  两张图合计 58,464 B，单文件与包体积都远低于 2 MB / 8 MB 预算。
- 运行时引用：`klina-panels:hull_panels`、`klina-panels:metal_grille`。`model`
  层的可选 `texture` 参数解析后交给全息材质采样；贴图 × 主题色，scanline 与
  fresnel 边缘保持不变。贴图解析/解码失败时回退到无贴图材质，不影响场景。

## 本次扩充（texture-library-v1）

- **精选 CC0 材质库**：两个纹理包，共 28 张 256×256 单色 RGB PNG，936,325 B。
  - `textures/kenney-textures/`：6 张，来自 Kenney Prototype Textures 1.0
    （CC0-1.0），经 `https://github.com/ETdoFresh/kenney.nl` commit
    `45df48c4d45f8716216b1a9e22df0b69cd9f5932` 取得；1024×1024 原图由
    `sips` 缩至 256×256 后做确定性单色对比度归一。
  - `textures/sbs-textures/`：22 张，来自 Screaming Brain Studios 的
    Synthetic Texture Pack 与 Texture Grid Pack（CC0/Public Domain），
    原生 256×256 原图同样转为单色并做 2%..98% 百分位对比度拉伸。两个源
    ZIP 的 sha256 记录在包内 `SOURCES.md`。
  - 归一化目的：全息材质把 albedo 与主题色相乘，未处理的光照型贴图在
    1280×720 下几乎不可见。单色高对比贴图保留板缝、织纹与颗粒，最终颜色
    由主题决定；`metal_blue` 等名称沿用源包，不代表渲染颜色。
- 逐包核对了源包 `License.txt`（均声明 CC0/Public Domain），并写入各包
  `LICENSE.txt`；来源、原始路径和类别逐文件记录在包内 `SOURCES.md` 与
  `manifest.json`。
- 预算：单文件最大 70,124 B（上限 300 KB），新增合计约 0.9 MiB（上限
  8 MB）；`assistant/assets/` 总量约 11.9 MB，仍低于 30 MB。
- 入库工具：`assistant/tools/texture_library/build_library.py` +
  `selection.json`，只使用 Python 标准库与 `sips`，同一输入重跑得到逐字节
  相同输出；运行时无网络请求。
- 运行时引用：`kenney-textures:<name>`、`sbs-textures:<name>`。仍走三期
  `asset{...,texture:"pack:name",texture_scale:...}` 通道；缺失/未知引用
  回退到无贴图材质。三期自建 `klina-panels` 保留为兜底。

## 许可证规则

- 只接受 CC0-1.0、CC-BY-3.0/4.0、MIT、Apache-2.0；CC-BY-SA 必须显式标注并取得书面同意。
- OFL-1.1 仅限离线烘焙字体图集（项目所有者 2026-11-25 批准的字体例外）。
- 新素材必须同时更新本表、包内 `SOURCES.md` 与 `manifest.json` 的 sha256。
