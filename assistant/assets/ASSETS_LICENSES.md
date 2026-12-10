# 素材来源与许可证登记

本文件是 `assistant/assets/` 的许可证总账。每个包内的 `SOURCES.md` /
`LICENSE.txt` 仍是权威记录；本表用于一眼核对来源、许可证与体积。

运行时只读本地文件，不联网。启动时 `AssetRegistry` 校验许可证白名单、
`LICENSE.txt`、文件存在性与 sha256；`test_asset_licenses.py` 核对清单哈希、
单文件预算与整个素材根目录的 30 MB 预算。

| 包 / 路径 | 内容 | 许可证 | 来源 URL | 体积 |
|---|---|---|---|---|
| `textures/particles/` | 3 格 512 px 粒子/星芒图集 `star_atlas.png`（1536×512） | CC0-1.0 | https://github.com/Calinou/kenney-particle-pack/tree/ab7086639ee73be31abd87feb21bf1402d4e8144/addons/kenney_particle_pack（原页 https://kenney.nl/assets/particle-pack） | 244,625 B |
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

## 许可证规则

- 只接受 CC0-1.0、CC-BY-3.0/4.0、MIT、Apache-2.0；CC-BY-SA 必须显式标注并取得书面同意。
- OFL-1.1 仅限离线烘焙字体图集（项目所有者 2026-11-25 批准的字体例外）。
- 新素材必须同时更新本表、包内 `SOURCES.md` 与 `manifest.json` 的 sha256。
