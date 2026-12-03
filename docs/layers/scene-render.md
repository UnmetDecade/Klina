# L8 场景与渲染：khse 文档、实体/线框混合渲染、GL 底座

L8 决定「屏幕上画什么」。它只认一份协议：`khse.scene` 1.0。大脑为每个问题自写完整
文档，经过**同一条**校验与渲染管线；不合格就返回带字段路径的诊断，绝不套模板、
绝不降级成 2D 插画。场景外观由文档的 `appearance` 决定：既可以纯线框，也可以是
受光实体面、透明外壳与线框剖面的组合，同一个物体还能混合两种表达；场景级光照由
`lighting` 控制，缺省时保持固定的左上主光。

- 所属层：L8
- 目录：`assistant/frontend/khse` `assistant/frontend/hologram` `class-opengl`
- 图形版：[scene-render.html](scene-render.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 部分 | 负责 | 不负责 |
| --- | --- | --- |
| `khse` | 场景文档模型、校验、序列化、运行时语义、程序化构件与参考模板 | 绘图、对话 |
| `hologram` | 实体/透明/线框渲染、场景光照、标注与引线、调色、HUD、探索相机覆盖 | 生成场景内容 |
| `class-opengl` | 窗口、GL 上下文、渲染器与着色器 | Klina 的业务语义 |

## 2. 目录与文件

```text
assistant/frontend/khse/
  KhseDocument.h  KhseMath.h  KhseValidate.cpp  KhseSerialize.cpp
  KhseRuntime.cpp/h  KhseTemplates.h
  KhseTemplate{Aircraft,Atom,Engine,Generic,Home,Machine,Router,Solar}.cpp
assistant/frontend/hologram/
  HologramRenderer.cpp/h  Palette.cpp/h
  detail/  KhseAdapter  KhseAnnotations  KhseGlm  Scene3D  SceneStage
           OrbScene  OrbFrame  FixedScene*  Geometry  Mesh  Hud
           TextAtlas  DotText  AssetRegistry  Dof  Sha256
class-opengl/
  engine/  Core  Renderer  Window
```

## 3. 管线

```text
khse.scene 文档（JSON）
  → Validate       结构与预算校验，失败返回带路径的诊断
  → Compile        文档 → 运行时场景图
  → PrepareKhseScene   准备资源（几何、文字图集、调色）
  → SubmitKhseScene    提交到渲染线程
  → HologramRenderer   实体面 / 透明外壳 / 线框混合帧
  → class-opengl       屏幕
```

每一步失败都返回诊断，并且诊断里带「哪个对象、哪个字段」。这是为什么大脑可以自我
修正：它能读到具体错在哪里。

## 4. 预算

预算是协议的一部分，不是建议值：

| 项 | 上限 |
| --- | --- |
| 文档大小 | 256 KB |
| 传输体积 | 64 KB（回复 + 场景共享） |
| 对象 | 256 |
| 动画 | 128 |
| 关键帧 | 64（每条动画） |
| 标注 | 32 |
| 相机 | 16 |
| 事件 | 128 |

超预算时校验失败并指出是哪一项，而不是截断后照画——截断会让画面与台词不一致。

## 5. 参考场景与程序化构件

场景由大脑自写完整文档生成，而不是由模板“选择 + 打补丁”。送模提示词不提供能力手册；如果大脑选择走
Klina 的场景通道，它自己写完整文档，也可以改用其它展示技术。仓库里保留两类
**研究材料**，它们不是入口、不是兜底：

1. `KhseTemplate*` 编译样例：只供人工核对字段和运动写法。
   大脑侧不暴露 `list_scene_templates` / `scene_template`，否则模型会照抄
   样例的对象图，导致不同模型、不同回合画出同一张画面。
2. `assistant/assets/scenes/ref_*.json` 六份手写参考场景：机械、天文、人体、建筑、
   航空、动力，作为质量标杆与参考输入。

程序化构件（`aircraft.*`、`engine.*`、`solar.*`、`atom.*`、`machine.gear`、
`generic.core`）与基础体是真正的几何来源；它们与资产网格、手写对象树在同一份
文档里混用。校验器对未知构件、未知参数、未知字段一律报错，模板无法绕过预算。

## 6. 视觉约束

- **外观是逐物体的**：`appearance.mode` 不是全局主题，`wireframe`、`solid`、
  `surface_with_edges`、`transparent_surface`、`hybrid` 可以在同一场景的不同物体上
  并存。没有“单一光球”或“只能蓝色”的全局风格；光球只是待机时的占位形态。
- **逐面 alpha 语义**：`opacity ≥ 0.999` 的实体面走不透明预写与受光着色；
  `(0, 0.999)` 是透明外壳，最后绘制、不写深度；`0` 是纯遮挡体，只写深度。
  这样玻璃缸、剖切框和内部机构能在同一帧正确透叠，而不是互相穿帮。
- **材质与灯光**：实体面有环境/漫反射/镜面/边缘光，`emissive` 自发光单独叠加；
  线框保留语义线宽、深度衰减与加色预算，作为剖面和力线的表达。
- **场景光照**：`lighting` 提供一盏方向主光的颜色与强度，以及环境光/冷补光的
  全局缩放；方向在相机空间计算，缺省时回到固定左上光。渲染器没有任意灯光数组、
  阴影或 IBL，schema 与提示词都不承诺这些。
- **调色**：颜色由大脑按场景选择，`Palette` 负责把颜色规范成可用值；引擎缺省是
  蓝 / 淡蓝，标签缺省白色，但这两条只是缺省值，不是规定风格。
- **标注跟随**：标签绑定锚点，物体移动标签跟着走；引线落在物体边缘，而不是回到
  钉住的文字框。`KhseAnnotationLayoutOptions::camera` 允许用探索相机重新投影，
  布局与避让逻辑不分叉。
- **探索标签预算**：探索时只布局离相机最近的 4 条教学标注；导演模式不受此限制。
- **glTF 2.0 动画语义**：动画关键帧的解释与 glTF 一致，避免自创一套时间语义。

## 7. 为什么没有 2D 回退

2D 插画看起来「总能画出点什么」，但它会让系统在失败时**假装成功**：用户看到一张图，
以为那是答案。拒绝渲染并把诊断交给大脑，才能让系统在下一次尝试中变对。这条选择
和 L7 的 `ReplyHonesty`、L4 的诊断是同一个原则。

## 8. 不变量

1. 只有 `khse.scene` 1.0 能进入渲染；没有其它入口。
2. 大脑文档与参考模板同校验、同预算；模板从不被自动代入，也不作为失败兜底。
3. 失败返回诊断，不返回降级画面。
4. 标注跟锚点走，引线落在边缘；探索相机只换投影，不另写一套标签系统。
5. `appearance` 的实体/透明/线框语义逐面生效，不折叠成“线条亮度”。
6. 渲染线程不反向修改场景文档。

## 9. 变更约束

校验、序列化、预算边界、光照、模板生成与适配器属于同一份场景协议的高风险面；
修改时保持逐面 alpha、深度预写、受光材质、标签与引线的现有语义。
