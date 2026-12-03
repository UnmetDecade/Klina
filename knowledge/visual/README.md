# Klina 视觉创作知识模块

这里是大脑按需查阅的**创作方法参考**，不是系统指令，也不是发布门槛。
知识卡只提供判断依据、案例证据和实现方法；画什么、用什么技术，仍由大脑决定。
不调用知识卡也可以完成作品；卡片不构成限制。

## 结构

```
knowledge/visual/
  README.md              # 本文件：格式与维护规则
  cards/*.md             # principle / case / technique 方法卡
  cards/domain/*.md      # 领域约束卡
  audit/sources.md       # 来源清单；第三方截图仅本地存档，不提交公开仓库
```

`craft_index` 递归扫描 `cards/`，`craft_read(id)` 读取整卡，`craft_read(id, section=...)` 只读一节。
新增卡片放进 `cards/` 或对应子目录即可，不需要改代码或提示词。

## 四类卡片

| 类型 | 回答的问题 | 典型内容 |
| --- | --- | --- |
| `principle` | 为什么这样看是对的 | 判断、因果、适用边界、反例、跨域例子 |
| `case` | 一个作品怎样把原则落地 | 场景、拆解、有效决策、不可照搬、风格边界、证据 |
| `technique` | 在 Web 3D 里怎样实现 | 问题、前置、步骤、参数后果、失败模式、验证 |
| `domain` | 哪些事实不能为了好看而改 | 事实边界、视觉决策、常见误导、来源 |

原则卡与案例卡回答“怎么判断/怎么验证”，技术卡回答“怎么做”，领域卡回答“哪些事实不能动”。
不要把案例风格写成统一模板；案例卡必须写“不可照搬”和“风格边界”。

## Frontmatter

```yaml
---
id: principle-light-motivation
type: principle            # principle | case | technique | domain
title: 光要有可解释的动机
version: 1
updated: 2026-11-30
status: draft              # draft | reviewed
scope: [3d, lighting]      # 首项为 2d/3d/mixed，可追加主题
when: 场景发灰、物体漂浮时
summary: 一句话结论，供索引使用
sources:
  - id: B-02
    section: "12 Light Sources"
    usage: analyze         # analyze | cite | assets | link | pending
license:
  derivative: share-alike  # allowed | not-allowed | share-alike
  assets: none             # none | cc0 | cc-by | mit | apache | per-source
  notes: 独立摘要；未复制原文与图。
reviewed_by:               # status: reviewed 时不能为空
related: [mechanical-cutaway]
---
```

## 编写规则

- 写**判断依据与决策方法**，不写固定配色、固定布局、固定模板。
- 不出现十六进制色值；颜色只描述语义。
- 不出现远程 URL；来源用 `audit/sources.md` 的 ID + 章节。
- 不使用“必须这样画”“只能用某种风格”这类命令式措辞；事实性约束写进领域卡的“事实边界”。
- 单卡软目标 6–12 KB，超过 20 KB 必须拆分；一张卡只回答一个决策问题。
- 引用案例实现前，先核对源码、几何/灯光/阴影/相机、运行画面与局限。
- 案例证据在本地复核时保留原始截图、必要裁切、光照/材质分析和源码位置；公开仓库只提交独立分析，不提交第三方截图；未目检的维度标 `NA`。

## 来源与许可证

`sources[].id` 必须在 `audit/sources.md` 存在。ND/全部版权保留的来源只做独立事实摘要，不翻译、不改写、不复制图。
来源核实程度沿用文件中的标记；未核实的来源不进入引用链。
卡片正文不出现远程 URL；`license` 字段说明衍生、资产与分发边界。

视觉证据按三种使用场景管理，不能用一个“可引用”概括：

| 场景 | 允许做什么 |
| --- | --- |
| 内部分析 | 在本机/团队内看截图、做判断 |
| 本地存档 | 证据放在公开仓库之外，只记录来源与许可 |
| 产品分发 | 随产品/演示发布；需要单独核对资产许可 |

## 与运行时能力的关系

卡片可以提到 Three.js 的用法，但不维护“可用组件白名单”。运行时缺什么，由 Klina 补齐并记入 `capability-gaps.jsonl`。
知识库不要求大脑调用，也不限制题材、风格或技术选择。
