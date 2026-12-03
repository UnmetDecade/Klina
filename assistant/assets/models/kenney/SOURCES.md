# kenney — 来源与许可证记录

## 包信息

| 项 | 内容 |
|---|---|
| 素材包 | Kenney Furniture Kit |
| 作者 | Kenney（https://www.kenney.nl） |
| 原始发布页 | https://kenney.nl/assets/furniture-kit |
| 许可证 | CC0-1.0（Creative Commons Zero） |
| 许可证全文 | 本目录 `LICENSE.txt`（原包许可证，未修改） |
| 接入状态 | 已接入运行时，引用形式 `kenney:<name>` |

## 本目录内容

- 21 个低模 OBJ（仅顶点与面，不含贴图/MTL）。
- `manifest.json`：包名、许可证、每个模型的 `file` / `sha256` / `vertices` / `triangles` / `bytes` / `bounds` / `default_scale`。
- `default_scale` 把模型最长包围轴归一化到约 1 个舞台单位。

## 运行时与校验

- 清单由 `AssetRegistry` 在启动时扫描；文件按 `sha256` 校验。
- 维护模型后必须重新生成清单中的哈希、大小与包围盒，然后运行
  `scene_preview --asset-check`。
- 预算：单模型 ≤ 1 MB / 20k 三角形，整包 ≤ 8 MB（当前约 245 KB）。

## 许可证要点（CC0-1.0）

- 作者放弃版权及相关权利，允许在个人、教育、商业项目中使用、修改、分发。
- 署名不是强制要求；本项目仍保留作者与来源，便于追溯。
- 原始 `LICENSE.txt` 必须随素材保留。

## 相关文档

- `assistant/assets/SOURCES.md`（总索引）
- `assistant/assets/models/README.md`
