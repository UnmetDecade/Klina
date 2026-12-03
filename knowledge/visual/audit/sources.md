# 来源审计清单

方法：打开原始页面或仓库，核对版本/提交、许可证、章节或文件；许可证按“最小可用权限”记录。  
分类：A 设计/美术指导，B 3D/渲染，C 可视化/叙事，D 开源项目与案例。

## 用法码

| 码 | 含义 |
| --- | --- |
| `analyze` | 可以阅读并做独立的事实性摘要；卡片只写自己的话，附章节指针 |
| `cite` | 可以短引原文，需署名并遵守许可证（ND 不得形成替代性改写） |
| `assets` | 可以复用资产，但必须逐项核对资产自己的许可证 |
| `link` | 只链接与独立描述，不复制文字、图或代码 |
| `pending` | 暂不纳入，等许可证或内容核实 |

> 许可证会变化。这里的结论是审计日的事实，不是永久授权；进入发布或再分发前要重查。

## 总表

| id | 名称 | 类 | 类型 | 版本/提交 | 许可证（范围） | 用法 | 结论 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| A-01 | Apple Human Interface Guidelines | A | 官方设计规范 | 滚动更新，2026-11-30 访问 | Apple 网站条款；全部版权保留 | `link` | 限制纳入 |
| A-02 | GOV.UK Design System | A | 政府设计系统 | 滚动更新，2026-11-30 访问 | OGL v3.0（另有声明除外） | `analyze` `cite` `assets` | 纳入 |
| A-03 | Material Design（M1） | A | 设计系统 | M1，已停止维护 | Apache-2.0（另有声明除外） | `analyze` `cite` | 低优先级 |
| A-04 | WCAG 2.2 | A | W3C 标准 | W3C Recommendation 2024-12-12 | W3C Document License（2023） | `cite` `link` | 纳入（约束层） |
| B-01 | MIT OCW 6.837 Computer Graphics | B | 大学课程 | Fall 2012 | CC BY-NC-SA 4.0 | `analyze` `cite` | 纳入（非商用） |
| B-02 | Physically Based Rendering, 4th ed. | B | 专业教材 | 4th ed.，在线全文自 2023-11-01 | 正文 CC BY-NC-ND 4.0；图 CC BY-NC-SA 4.0；代码 Apache-2.0 | `analyze` `cite` `assets`（代码） | 纳入（限制改写） |
| B-03 | three.js Manual / API | B | 官方文档 | r169，tag commit `37d6f280a5cd` | MIT | `analyze` `cite` `assets`（代码） | 纳入 |
| B-04 | Blender Manual | B | 官方文档 | Blender 5.4 main，commit `34f491c6a135` | CC BY-SA 4.0 | `analyze` `cite` `assets` | 纳入 |
| C-01 | Fundamentals of Data Visualization | C | 专业教材 | 在线版，2026-11-30 访问 | CC BY-NC-ND 4.0 | `analyze` `cite` | 纳入（限制改写） |
| C-02 | The Visual Display of Quantitative Information | C | 经典著作 | 2nd ed., 2001 | 全部版权保留，Edward Tufte | `link` | 仅链接 |
| D-01 | Khronos glTF-Sample-Assets | D | 样例资产库 | main `e124e8d8d733`（2026-11-20） | 仓库 README 声明 CC-BY-4.0；逐模型 `LICENSE.md` | `analyze` `assets`（逐模型） | 纳入 |
| D-02 | pmndrs/examples | D | Web 3D 案例集 | main `8cbb7f6d04bd`（2026-11-25） | MIT（代码）；示例资产另行核对 | `analyze` `assets`（逐例） | 纳入 |
| D-03 | google/model-viewer | D | 产品 3D 查看器 | master `5cc277a497f6`（2026-11-18） | Apache-2.0（代码）；示例资产另行核对 | `analyze` `assets`（逐资产） | 纳入 |
| D-04 | Babylon.js | D | Web 3D 引擎 | master `eaf0cbd38ce0`（2026-11-27） | Apache-2.0（代码）；资产另行核对 | `analyze` `assets`（逐资产） | 纳入（范围大） |
| D-05 | google/filament | D | 实时 PBR 渲染器 | main `c9a0f7a0868f`（2026-11-30） | Apache-2.0（代码）；样例资产另行核对 | `analyze` `assets`（逐资产） | 纳入 |
| D-06 | Poly Haven | D | HDRI/材质/模型库 | 滚动更新 | CC0 | `assets` | 纳入（资产层） |
| D-07 | Blender Open Movies / Demo Files | D | 开源电影/演示场景 | 未核实 | 未核实（页面 403/JS） | `pending` | 暂不纳入 |

---

## A. 设计 / 美术指导

### A-01 Apple Human Interface Guidelines

- **原始入口**：https://developer.apple.com/design/human-interface-guidelines/
- **版本**：滚动更新；2026-11-30 访问。
- **许可证**：Apple 网站使用条款（https://www.apple.com/legal/internet-services/terms/site.html）。条款写明站点内容受版权、商业外观、专利与商标保护；“除条款明确允许外，不得复制、再现、再发布、上传、张贴、公开展示、编码、翻译、传输或分发”。允许的例外是个人、非商业、信息性查看，且不得修改、不得放到联网计算机或媒体上。
- **已核实**：HIG 入口存在；条款原文已读。HIG 页面是 JS 渲染，章节级内容未逐页抽取。
- **可提取知识**：界面层级、控件约定、可读性、平台一致性、动效节制。它适合作为“交互与信息层”的约束参考，不是 3D 构图/灯光教材。
- **可信度**：高（第一方平台规范），但强平台绑定；不是通用视觉艺术指导。
- **用法**：`link`。不短引、不翻译整段、不做衍生改写；卡片只能写“Apple HIG 在某个主题上的公开约定”并链接。
- **结论**：限制纳入。价值在交互约定，不在视觉风格；不要把它当作“专业感”的捷径。

### A-02 GOV.UK Design System

- **原始入口**：https://design-system.service.gov.uk/
- **版本**：滚动更新；2026-11-30 访问。
- **许可证**：页脚写明 “All content is available under the Open Government Licence v3.0, except where otherwise stated”，© Crown copyright。
- **已核实章节/路径**：`styles/`、`styles/colour/`、`styles/spacing/`、`styles/layout/`、`styles/page-template/`。`styles/typography/` 当前返回 404，不能引用该路径。
- **可提取知识**：信息层级、表单与标签、间距系统、颜色语义、可访问性、政府服务的“少装饰、强任务”取向。
- **可信度**：高（真实公共服务系统，经过大规模可用性检验）；审美偏克制、功能主义，不适合直接套到所有题材。
- **用法**：`analyze` `cite` `assets`。可复用文字与样式（OGL v3.0，需署名）；图片/第三方资产要逐项看是否另有声明。
- **结论**：纳入。适合训练“信息清楚优先于装饰”的判断。

### A-03 Material Design（M1）

- **原始入口**：https://m1.material.io/（M1 文档）
- **版本**：M1，已停止维护；M3 的现行规范不在本次审计范围。
- **许可证**：文档站声明 Apache-2.0 unless otherwise specified。
- **已核实**：入口与许可声明；未做章节级审计。
- **可提取知识**：层级（elevation）、组件节奏、颜色角色、排版比例、动效曲线。它是“系统化 UI”的历史样本，不是 3D 视觉教材。
- **可信度**：中。M1 的视觉语言已经过时，且“卡片 + 阴影 + 浮层”正是 AI 味的常见来源之一。
- **用法**：`analyze` `cite`。不要把 M1 的默认外观当作目标风格。
- **结论**：低优先级。只作为“设计系统如何组织规则”的参考，不作为案例主体。

### A-04 WCAG 2.2

- **原始入口**：https://www.w3.org/TR/WCAG22/
- **版本**：W3C Recommendation，2024-12-12。
- **许可证**：W3C Document License（2023 版）。允许链接与引用，禁止修改规范文本；实现规范不受限制。
- **已核实的相关成功准则**：
  - 1.4.1 Use of Color（A）
  - 1.4.3 Contrast (Minimum)（AA）
  - 1.4.4 Resize Text（AA）
  - 1.4.10 Reflow（AA）
  - 1.4.11 Non-text Contrast（AA）
  - 2.2.2 Pause, Stop, Hide（A）
  - 2.3.1 Three Flashes or Below Threshold（A）
  - 2.3.3 Animation from Interactions（AAA）
- **可提取知识**：对比度、非文本对比、颜色不能作为唯一信息通道、可暂停/可隐藏的动效、闪烁限制。这些是“信息层”和“动效层”的硬约束。
- **可信度**：高（规范性标准）；但它管可访问性，不管审美高低。
- **用法**：`cite` `link`。引用准则编号与标题；不要改写成“Klina 的标准”。
- **结论**：纳入为约束层。每张涉及标签、颜色、动效的卡片都应能指向具体 SC。

---

## B. 3D / 渲染

### B-01 MIT OCW 6.837 Computer Graphics

- **原始入口**：https://ocw.mit.edu/courses/6-837-computer-graphics-fall-2012/
- **版本**：Fall 2012；课程页与讲义列表已核对。
- **许可证**：CC BY-NC-SA 4.0（OCW 页脚）。OCW 条款提醒：部分材料可能属于公有领域或有其他权利限制；第三方内容要单独核对。
- **已核实讲次**（00–24 列表；19/20/24 的讲义当前不可用）：
  - 03 Coordinates and Transformations
  - 05 Color
  - 06 Basics of Computer Animation—Skinning/Enveloping
  - 11/12 Ray Casting
  - 15 Shading and Material Appearance
  - 16 Texture Mapping and Shaders
  - 17 Sampling, Aliasing, and Mipmaps
  - 18 Global Illumination and Monte Carlo
  - 21/22 Graphics Pipeline and Rasterization
  - 23 Real-time Shadows
- **可提取知识**：坐标与变换、颜色、着色与材质、纹理、采样/走样、全局光照、光栅化、实时阴影。适合建立“渲染为什么长这样”的底层直觉。
- **可信度**：高（MIT 课程）；但课程偏 2012 年的图形学管线，实时 PBR/WebGL 的具体实现要配合 B-02/B-03。
- **用法**：`analyze` `cite`（非商用、相同方式共享）。不要整章翻译；卡片做事实性摘要并标讲次。
- **结论**：纳入（非商用限制）。适合“原理”类卡片，不适合直接给 Agent 当操作步骤。

### B-02 Physically Based Rendering, 4th ed.

- **原始入口**：https://pbr-book.org/4ed/contents
- **版本**：4th edition；在线全文自 2023-11-01；代码仓库 https://github.com/mmp/pbrt-v4（master `20e41fd83789`，2026-11-15）。
- **许可证**：
  - 正文：CC BY-NC-ND 4.0（© 2004–2023 Matt Pharr, Wenzel Jakob, Greg Humphreys）。
  - 图：CC BY-NC-SA 4.0。
  - 代码：Apache-2.0。
- **已核实章节**：
  - 4 Radiometry, Spectra, and Color（4.6 Color）
  - 5 Cameras and Film（5.2 Projective Camera Models，5.4 Film and Imaging）
  - 8 Sampling and Reconstruction
  - 9 Reflection Models（9.2 Diffuse，9.3 Specular，9.4 Conductor BRDF，9.5 Dielectric BSDF，9.6 Roughness Using Microfacet Theory，9.7 Rough Dielectric）
  - 10 Textures and Materials
  - 12 Light Sources（12.2 Point，12.3 Distant，12.4 Area，12.5 Infinite Area，12.6 Light Sampling）
  - 13 Light Transport I: Surface Reflection（13.1 LTE，13.2 Path Tracing）
- **可提取知识**：辐射度与颜色、相机模型、采样与重建、BRDF/BSDF、微表面粗糙度、导体/电介质、纹理、光源类型、光传输。它是“材质为什么可信、光为什么有体积”的主干来源。
- **可信度**：极高（领域标准教材）；但数学密度高，不能把公式直接塞进提示词。
- **用法**：`analyze` `cite`。ND 意味着不能做替代性改写/翻译整章；卡片只做独立的事实性摘要 + 章节指针，不复制段落与图。代码可按 Apache-2.0 复用。
- **结论**：纳入，但限制改写。优先提取“决策含义”（例如粗糙度如何改变高光形状），而不是公式推导。

### B-03 three.js Manual / API（r169）

- **原始入口**：https://threejs.org/manual/ 与 https://threejs.org/docs/
- **版本**：r169；tag commit `37d6f280a5cd`；仓库 https://github.com/mrdoob/three.js。
- **许可证**：MIT（仓库 LICENSE，© 2010–2026 three.js authors）。手册与代码同仓库；示例中嵌入的模型/纹理可能另有许可，需逐项核对。
- **已核实 manual/en 文件**：`fundamentals.html`、`scenegraph.html`、`cameras.html`、`lights.html`、`materials.html`、`shadows.html`、`textures.html`、`transparency.html`、`fog.html`、`post-processing.html`。
- **重要缺口**：r169 的 manual 没有 `animation.html`。动画知识要从 API 文档的 Animation 分类取，不能伪造手册章节。
- **可提取知识**：场景图、相机、灯光、材质、阴影、纹理、透明、雾、后处理；以及“Web 3D 里这些概念怎么落地”。
- **可信度**：高（第一方文档，和 Klina 的渲染栈一致）；但它是实现文档，不是美学判断。手册能告诉你 `MeshStandardMaterial` 的参数，不能告诉你什么时候该用长焦。
- **用法**：`analyze` `cite` `assets`（代码）。代码片段保留版权声明；示例资产逐项核对。
- **结论**：纳入。它是“技术”类卡片的主来源，不是“原则”类卡片的主来源。

### B-04 Blender Manual（5.4）

- **原始入口**：https://docs.blender.org/manual/en/latest/
- **版本**：main 分支对应 Blender 5.4；源码仓库 https://projects.blender.org/blender/blender-manual，commit `34f491c6a135`（2026-11-29）。
- **许可证**：仓库 LICENSE 为 CC BY-SA 4.0。
- **已核实章节**：
  - `render/cameras.rst`
  - `render/color_management/index.rst`
  - `render/lights/light_object.rst`
  - `render/lights/world.rst`
  - `render/materials/index.rst`
  - `render/shader_nodes/shader/principled.rst`
  - `render/eevee/index.rst`
  - `render/cycles/index.rst`
- **可提取知识**：相机/焦距/景深、色彩管理、灯光类型、世界环境、Principled BSDF、EEVEE/Cycles 的取舍。适合把 PBRT 的原理翻译成“艺术家可操作的参数”。
- **可信度**：高（第一方文档）；但强绑定 Blender UI，不能把“点哪个面板”当作通用方法。
- **用法**：`analyze` `cite` `assets`（CC BY-SA 4.0，需署名、相同方式共享）。截图/图表要单独核对。
- **结论**：纳入。优先提取参数背后的视觉后果，不写 Blender 操作教程。

---

## C. 可视化 / 叙事

### C-01 Fundamentals of Data Visualization（Claus O. Wilke）

- **原始入口**：https://clauswilke.com/dataviz/
- **版本**：在线版；2026-11-30 访问。仓库/贡献说明要求贡献者把版权转让给作者，因此不把该书当作可协作改编的开放教材。
- **许可证**：CC BY-NC-ND 4.0。
- **已核实章节**（30 章）：
  1 Introduction；2 Visualizing data: Mapping data onto aesthetics；3 Coordinate systems and axes；4 Color scales；5 Directory of visualizations；6 Visualizing amounts；7 Histograms and density plots；8 ECDF and q-q；9 Boxplots and violins；10 Visualizing proportions；11 Nested proportions；12 Associations；13 Time series；14 Trends；15 Geospatial data；16 Uncertainty；17 Proportional ink；18 Overlapping points；19 Common pitfalls of color use；20 Redundant coding；21 Multi-panel figures；22 Titles, captions, and tables；23 Balance the data and the context；24 Larger axis labels；25 Avoid line drawings；26 Don’t go 3D；27 Image file formats；28 Choosing software；29 Telling a story and making a point；30 Annotated bibliography。
- **可提取知识**：美学映射、坐标轴、色阶、比例墨水、重叠点、冗余编码、小多图、标题/图注、数据与语境平衡、叙事。它是“信息可视化”的主干来源。
- **可信度**：高（专业教材，示例丰富）；但部分章节是作者经验/观点（例如“Don’t go 3D”），不能当作绝对规律。
- **用法**：`analyze` `cite`。ND 意味着不做替代性改写/整章翻译；卡片做独立摘要并标章节。
- **结论**：纳入，但限制改写。优先提取“什么时候该用哪种图”，而不是抄图表样式。

### C-02 The Visual Display of Quantitative Information（Edward Tufte）

- **原始入口**：https://www.edwardtufte.com/tufte/books_vdqi
- **版本**：2nd edition, 2001；Graphics Press。
- **许可证**：作者/出版社全部版权保留。Tufte 的 Licensing 页明确写明其全部作品与研究文件“ALL COPYRIGHTED, SELF-PUBLISHED, OWNED BY EDWARD TUFTE”。
- **已核实**：书目页与 Licensing 页；未复制正文或图。
- **可提取知识**：data-ink ratio、chartjunk、lie factor、small multiples、sparklines、图形诚信。它们是经典概念，但很多是作者的主张，不是实验定律。
- **可信度**：高影响力，中证据强度（设计评论/经验总结多于对照实验）。
- **用法**：`link`。只链接与独立描述概念；不复制文字、图、封面或表格。
- **结论**：仅链接。可以作为“反装饰”的思想来源，但不能作为可改写教材。

---

## D. 开源项目与案例

> 这些是“可拆解的场景/实现”，不是“可整包复制的资产”。代码许可与资产许可必须分开看。

### D-01 Khronos glTF-Sample-Assets

- **原始入口**：https://github.com/KhronosGroup/glTF-Sample-Assets
- **版本**：main `e124e8d8d733`（2026-11-20）。
- **许可证**：README 声明仓库为 CC-BY-4.0；GitHub 许可证元数据是 `NOASSERTION`，所以以 README + 逐模型 `LICENSE.md` 为准。每个模型目录都有 `LICENSE.md`。
- **已核实模型许可**：
  - Box：CC BY 4.0。
  - FlightHelmet：CC0 1.0 + CC BY 4.0（不同文件）。
  - Sponza：CC BY 4.0。
  - GlassHurricaneCandleHolder：CC BY 4.0。
  - MosquitoInAmber：CC BY 4.0。
  - DamagedHelmet：CC BY 4.0 与 CC BY-NC 4.0 混合（逐文件），不能整包当 CC BY 用。
- **可提取知识**：PBR 材质、透射/体积、室内光照、真实资产的组织方式；也是“一个模型如何被许可”的样本。
- **可信度**：高（Khronos 官方样例，glTF 生态基准）；但它们是测试资产，不是艺术指导。
- **用法**：`analyze` `assets`（逐模型、逐文件）。NC 资产只做分析，不随 Klina 分发。
- **结论**：纳入。案例见 `cards/` 中的相关领域卡。

### D-02 pmndrs/examples

- **原始入口**：https://github.com/pmndrs/examples
- **版本**：main `8cbb7f6d04bd`（2026-11-25）；当前 213 个 example 目录（README 另提到 167 个带测试/发布的示例，口径不同）。
- **许可证**：MIT（代码）。每个示例的模型/纹理/HDRI 可能另有许可；仓库有 `pmndrs.json` 元数据和 e2e 截图流程，但资产许可要逐例核对。
- **可提取知识**：Web 3D 的构图、材质、后处理、交互、标注；与 Klina 的 Three.js 输出最接近。候选示例：`baking-soft-shadows`、`depth-of-field`、`diamond-refraction`、`frosted-glass`、`glass-flower`、`floating-laptop`、`gltf-animations`、`html-annotations`、`color-grading`、`environment-blur-and-transitions`、`caustics`。
- **可信度**：中高（社区精选，质量不均；213 个示例里既有教学最小例，也有完成度很高的作品）。必须逐例看画面，不能按仓库整体评级。
- **用法**：`analyze` `assets`（逐例）。代码可复用；资产先查来源。
- **结论**：纳入，作为“Web 3D 案例”的主力池。

### D-03 google/model-viewer

- **原始入口**：https://github.com/google/model-viewer
- **版本**：master `5cc277a497f6`（2026-11-18）。
- **许可证**：Apache-2.0（代码）。示例模型/环境贴图另行核对；README 提到会拉取 Khronos 样例。
- **可提取知识**：产品级 3D 查看器的取景、环境光、地面阴影、相机交互、AR 入口、UI 克制。它是“单件产品如何被展示”的成熟范式。
- **可信度**：高（Google 维护，广泛用于电商）；但它是查看器，不是场景导演。
- **用法**：`analyze` `assets`（逐资产）。不要把查看器的默认环境当作唯一审美。
- **结论**：纳入，作为产品展示类案例。

### D-04 Babylon.js

- **原始入口**：https://github.com/BabylonJS/Babylon.js
- **版本**：master `eaf0cbd38ce0`（2026-11-27）。
- **许可证**：Apache-2.0（代码）；示例/Playground 资产另行核对。
- **可提取知识**：PBR 材质、glTF 加载、阴影、后处理、相机控制。生态大，适合按具体 Playground 场景拆，不适合按仓库整体拆。
- **可信度**：高（成熟引擎）；但实现细节强绑定 Babylon，迁移到 Three.js 时要重写。
- **用法**：`analyze` `assets`（逐资产）。
- **结论**：纳入但范围大；按 1–2 个具体场景使用。

### D-05 google/filament

- **原始入口**：https://github.com/google/filament
- **版本**：main `c9a0f7a0868f`（2026-11-30）。
- **许可证**：Apache-2.0（代码）。README 明确 `assets` 是样例用 3D 资产；Bistro 等场景资产有自己的许可，不能按 Apache-2.0 推断。
- **已核实**：README 的样例图列表（`example_bistro1.jpg`、`example_bistro2.jpg`、`example_materials1.jpg`、`example_materials2.jpg`、`example_helmet.jpg`、`example_ssr.jpg`）；Bistro 与 Helmet 样例图已在本地按 L3 目检，图片不提交公开仓库。
- **可提取知识**：实时 PBR、色调映射（GT7 / PBR Neutral / AgX / ACES / filmic）、glTF、阴影、屏幕空间折射、材质分层。它是“渲染质量”的强参考。
- **可信度**：极高（Google 的移动/桌面 PBR 渲染器，工程与画面都成熟）。
- **用法**：`analyze` `assets`（逐资产）。截图可作分析证据；Bistro 资产不要直接分发。
- **结论**：纳入，作为高质量渲染与夜景/产品光的案例。

### D-06 Poly Haven

- **原始入口**：https://polyhaven.com/
- **版本**：滚动更新；2026-11-30 访问。
- **许可证**：所有 HDRI、纹理、3D 模型均为 CC0（资产许可页原文）。
- **可提取知识**：HDRI 布光、粗糙度/法线贴图、扫描材质的真实感来源；也是可直接使用的资产库。
- **可信度**：高（专业资产库，广泛使用）；但它是资产，不是构图/叙事教材。
- **用法**：`assets`。CC0 不要求署名，但仍建议记录来源；下载前看单页是否有例外。
- **结论**：纳入为“材质与光照资产层”，不作为案例叙事主体。

### D-07 Blender Open Movies / Demo Files（暂不纳入）

- **原始入口**：https://www.blender.org/download/demo-files/、https://studio.blender.org/films/
- **版本/许可**：未能核实。`blender.org` 返回 403，Studio 页面是 JS 渲染，未提取到许可文本；Blender 软件本身是 GPL，但演示场景/电影资产是另一套许可。
- **结论**：`pending`。在拿到逐资产许可前，不把开源电影或 demo 场景写入案例池；它们的画面质量很高，但“好看”不能替代“可用”。

---

## 结论与淘汰

- **保留为主干**：B-02（PBRT）、B-03（three.js）、B-04（Blender Manual）、C-01（Wilke）、A-04（WCAG）、D-02（pmndrs）、D-05（Filament）、D-01（Khronos）。
- **保留为约束/补充**：A-02（GOV.UK）、B-01（MIT 6.837）、D-03（model-viewer）、D-06（Poly Haven）。
- **仅链接/低优先级**：A-01（Apple HIG）、A-03（Material M1）、C-02（Tufte）。
- **暂不纳入**：D-07（Blender 电影/演示资产，许可未核实）。
- **淘汰原则**：awesome-* 列表、无原始出处的二手总结、只有 README 没有可读章节的仓库、许可不清的“漂亮图集”，都不进入知识库。

### 未展开的候选

- **RSS Data Visualisation Guide**：可能是 C 类的操作型补充，但尚未逐章核实；先不写入知识库，等数据可视化卡片需要时再核对。
- **awesome-graphics / awesome-visualization-guide**：只作为发现入口，不作为来源；它们本身不提供可核对的章节与许可证。
- **Blender Open Movies / Demo Files**：画面质量高，但资产许可未核实，暂不进入案例池。

## 还没解决的问题

1. Apple HIG 的章节级许可边界：网站条款是否覆盖 HIG 内嵌图/视频，需要法务级确认；当前按最严处理。
2. MIT OCW 的第三方素材清单：课程页没有逐图标注，使用具体图/代码前要回到单页核对。
3. PBRT 图与正文的双许可证：卡片若引用图，按 CC BY-NC-SA 4.0；若只摘要正文，按 ND 的“不替代原作”处理。
4. Blender Manual 截图的许可：手册文本 CC BY-SA 4.0，截图可能包含第三方资产；引用前逐图核对。
5. Khronos 的仓库级 CC-BY-4.0 与 GitHub `NOASSERTION` 的差异：以 README + 逐模型 LICENSE 为准；CI 里应检查每个被引用模型。
6. Bistro / Filament 样例资产的来源与许可：截图可分析，资产不可默认复用。
7. pmndrs 每个示例的资产来源：需要逐例看 `package.json`、模型来源与 LICENSE。
