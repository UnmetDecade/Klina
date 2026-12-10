# L8 场景与渲染：Web 显示后端、家居设备舞台、光球与 HUD

L8 决定「屏幕上画什么」。它分成两条互不混用的通道：

1. **场景**是大脑发布的 Web 作品。作品经 `display_publish`（或 `display_stage_*`
   分片上传）发布为制品清单，桌面端校验后交给沙箱化的 WKWebView 呈现。
2. **舞台**是桌面端自己的画面：光球（idle/listen/think/speak）、家居设备场景与
   右下角 HUD，由原生全息渲染器直接绘制，不接受外部场景文档。

两条通道都只负责呈现，作品内容全部由大脑决定。

- 所属层：L8
- 目录：`assistant/frontend/display` `assistant/frontend/hologram` `class-opengl`
- 图形版：[scene-render.html](scene-render.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 部分 | 负责 | 不负责 |
| --- | --- | --- |
| `display` | 制品存储与校验、后端注册、生命周期（Prepare → Activate → Retire → Dispose）、首帧门控 | 生成作品内容 |
| `hologram` | 光球、家居设备舞台、HUD、调色、文字图集 | 解析外部场景协议 |
| `class-opengl` | 窗口、GL 上下文、渲染器与着色器 | Klina 的业务语义 |

## 2. 目录与文件

```text
assistant/frontend/display/
  DisplayHost  DisplayBackend  DisplayTypes  ArtifactStore
  WebDisplayBackend.mm    沙箱 WKWebView（threejs / web / canvas / glb）
assistant/frontend/hologram/
  HologramRenderer.cpp/h  Palette.cpp/h
  detail/  FixedSceneHome  FixedSceneIcons  Scene3D  SceneStage
           OrbScene  OrbFrame  Geometry  Mesh  Hud
           TextAtlas  DotText  AssetRegistry  Dof  Sha256
class-opengl/
  engine/  Core  Renderer  Window
```

## 3. 管线

```text
大脑自写 HTML/CSS/JS（可选 Three.js / GLB / Canvas / SVG）
  → display_publish / display_stage_*
  → 制品清单（sha256、大小、允许列表）
  → ArtifactStore 校验
  → DisplayHost           Prepare → 隐藏加载 → 首帧 → Activate
  → WebDisplayBackend     klina-display:// 只读沙箱，无网络
  → 桌面窗口
```

原生舞台走另一条更短的路径：

```text
AssistantWindow → HologramRenderer
  → 光球 / FixedSceneHome（家居设备）/ HUD
  → 后处理（Bloom、景深合成）→ 窗口
```

## 4. 发布预算

预算是协议的一部分，不是建议值：

| 项 | 上限 |
| --- | --- |
| 单文件 | 4 MB |
| 单次发布总量 | 8 MB |
| 清单 | 32 KB |
| 每回合发布次数 | 2 |

超预算时发布被拒绝并返回诊断，而不是截断后照画。

## 5. 后端与门控

- 后端按声明能力选择：`threejs`、`web`、`canvas`、`glb` 四个 Web 后端共享同一份
  WKWebView 实现，页面通过 `klina-display://` 只读加载，默认无网络。
- 发布后先隐藏加载，后端报告首帧才替换旧画面；崩溃最多重载 1 次后显式失败。
- 首帧门控只认真实到达 `SwapBuffers`/首帧回调的画面；没有画面的声称不会被记成
  成功，失败会以确定性说明出现在回答里。
- 生命周期事件与累计资源计数写入 `display-lifecycle.jsonl`；`display_cycle`
  在目标环境执行 10 次预热加 100 次加载/显示/销毁循环并输出 JSON 报告。

## 6. 原生舞台

- **光球**：idle/listen/think/speak 四个权重连续插值，没有硬切。
- **家居设备场景**：`FixedSceneHome` 根据设备状态画原生 2D/3D 设备星座（灯、
  空调、传感器），不经过 Web 后端，也不消耗发布预算。
- **HUD**：右下角指示、语音突触、回答文字与转写。

## 7. 为什么没有场景文档回退

让大脑提交一份自写文档、失败时再套模板，会让系统在失败时**假装成功**：用户看到
一张图，以为那是答案。现在只有两条可验证的通道——发布成功的 Web 作品，或原生
家居设备舞台明确给出的确定性画面——除此之外宁可空着并说明原因。这条选择和 L7 的
`ReplyHonesty`、L4 的诊断是同一个原则。

## 8. 不变量

1. 场景只能是经 `display_publish` 发布的 Web 作品；原生渲染器不接受外部场景文档。
2. 没有首帧就没有成功：门控只认真实呈现的画面。
3. 失败返回诊断或确定性说明，不返回伪造画面。
4. 作品文件只读、沙箱内呈现，默认无网络。
5. 光球、家居设备舞台与 HUD 由原生渲染器独占，不与 Web 页面混绘。

## 9. 变更约束

制品校验、后端注册、首帧门控与生命周期属于同一份显示协议的高风险面；修改时
保持沙箱边界、门控语义与失败诊断的现有行为。
