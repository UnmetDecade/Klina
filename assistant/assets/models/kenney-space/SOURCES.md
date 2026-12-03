# kenney-space — 来源与许可证记录

## 包信息

| 项 | 内容 |
|---|---|
| 素材包 | Kenney Space Kit 1.0 |
| 作者 | Kenney（https://www.kenney.nl） |
| 原始发布页 | https://kenney.nl/assets/space-kit |
| 实际下载页 | https://opengameart.org/content/space-kit（官方 OpenGameArt 镜像） |
| 下载 URL | https://opengameart.org/sites/default/files/space-kit-1.0.zip |
| 下载日期 | 2026-11-25 |
| 压缩包 SHA-256 | `9b96df4925fffb1b460d6479766fb977b604d391a7d7f4f074beab1cc9104512` |
| 压缩包大小 | 5,297,433 字节（约 5.3 MB） |
| 许可证 | CC0-1.0（Creative Commons Zero） |
| 许可证全文 | 本目录 `LICENSE.txt`（原包 `License.txt`，未修改） |

## 本目录包含的文件

本目录只抽取了 8 个低模 OBJ 作为**素材管线可行性验证样本**，不是完整 Space Kit：

| 文件 | 用途 | 顶点 | 面 | 大小 |
|---|---|---:|---:|---:|
| `astronaut.obj` | 宇航员/角色语义 | 28 | 60 | 3,710 B |
| `console.obj` | 控制台/设备语义 | 18 | 32 | 1,903 B |
| `meteorFull.obj` | 陨石/太空语义 | 100 | 196 | 15,920 B |
| `robot.obj` | 机器人/AI 语义 | 50 | 100 | 6,343 B |
| `satelliteDish.obj` | 卫星天线/通信语义 | 74 | 154 | 7,491 B |
| `satelliteDishAntenna.obj` | 卫星天线（带杆） | 110 | 222 | 11,975 B |
| `spaceCraft1.obj` | 飞船/运输语义 | 132 | 296 | 15,091 B |
| `station.obj` | 空间站/基地语义 | 76 | 150 | 9,142 B |

合计约 84 KB。逐文件 SHA-256、包围盒和默认缩放见 `manifest.json`。

## 修改说明

- 只做了**文件级抽取**：从原始 zip 中复制上述 8 个 `.obj` 和 `License.txt`，未修改顶点、面或文件内容。
- 未做坐标轴/尺度归一化；`manifest.json` 记录了原始包围盒与建议的 `default_scale`，由未来的 `AssetRegistry`/`model` 层在加载时归一化。
- OBJ 中的 `mtllib`/`usemtl`/`vt` 行被现有加载器忽略；当前管线不使用材质/纹理。

## 验证

- 8 个文件都能被 `assistant/frontend/hologram/detail/Mesh.cpp` 的 `ParseObj` 解析（只依赖 `v`/`f`）。
- 面数 32–296，远低于 20k 三角形/模型的预算；单文件 ≤ 16 KB，远低于 1 MB/模型的预算。
- 解析脚本统计的顶点/面数与文件内容一致；未发现非三角面（或已由扇形三角化处理）。

## 接入状态

**已接入。** `model` 基元通过 `AssetRegistry` 以
`kenney-space:<name>` 解析本目录，清单为 `manifest.json`，文件在加载前校验
`sha256`。`../kenney/` 仍由旧 `LoadMesh("<name>")` 兼容路径映射为
`kenney:<name>`。8 个模型全部通过 `scene_preview --asset-check`。

## 许可证要点（CC0-1.0）

- 作者放弃版权及相关权利，允许在个人、教育、商业项目中使用、修改、分发。
- 署名不是强制要求；本项目仍在本文档保留作者与来源，便于追溯。
- 原始 `LICENSE.txt` 必须随素材保留。

## 相关文档

- `assistant/assets/models/README.md`（现有素材加载说明）
