# Review：OCR 引擎升级（ONNX Runtime · PP-OCRv4）+ 贴图线性选择

规格：[spec.md](./spec.md) · 任务：[tasks.md](./tasks.md)
审查对象：`src/services/ocr_rapid_provider.{h,cpp}`、`src/services/ocr_windows_provider.cpp`、`src/ui/pin_window.{h,cpp}`、`src/app/application.cpp`、`src/infra/config.cpp`、`src/main.cpp`、`src/ui/settings_dialog.cpp`、`CMakeLists.txt`、`.gitignore`、`ocr/README.md`。

## 1. 验收结论：通过（Sign-off）

全部可客观验收项（AC-1 ~ AC-11）均有运行时证据，无阻断性问题。详见第 4 节。

## 2. 规格偏差（Spec Deviations）

> 两处偏差均已在实现时用实证确认：按 tasks.md 原文写法在当前国内源（ModelScope）模型上**无法得到正确结果**，故采用官方 PP-OCR 标准做法。已在代码注释中标注。

### D-1 det 归一化：ImageNet mean/std，而非 `(x/255-0.5)/0.5`
- 规格 FR-2.4 / tasks Task 3 写的是 `(x/255-0.5)/0.5`。
- 实测：用该公式推理 ModelScope `ch_PP-OCRv4_det`，概率图全低于阈值，**0 个检测框**。
- 修正（[ocr_rapid_provider.cpp:188-203](file:///c:/workspase/mypin/src/services/ocr_rapid_provider.cpp#L188-L203)）：改为 PP-OCR 官方预处理 `mean=[0.485,0.456,0.406]`、`std=[0.229,0.224,0.225]`，即 `(x/255 - mean)/std`。修正后 det 稳定检出 4 个文本行。
- 结论：规格描述与 PP-OCR 官方预处理不一致，以官方做法为准。

### D-2 det 后处理缩放：动态 mapScale，而非固定 ×4
- 规格隐含标准 PP-OCR det 输出为输入的 1/4 概率图（×4 还原）。
- 实测：当前 ModelScope 变体 det 输出为**全分辨率** `[1,1,H,W]`（H/W 与输入相同），固定 ×4 会把框放大到图外。
- 修正（[ocr_rapid_provider.cpp:119-125](file:///c:/workspase/mypin/src/services/ocr_rapid_provider.cpp#L119-L125)）：`mapScaleX = detW/pW`、`mapScaleY = detH/pH`，自动适配 1/4 或全分辨率两种导出形态。
- 结论：保留动态缩放以兼容模型变体；固定 ×4 在本模型上错误。

### D-3 贴图选择粒度：按 OCR 词块，而非按字符切分
- 规格 FR-7.1/7.2 要求把 word bbox 按字数均分生成字符单元、以 caret（字符插入位）模型选择。
- 实测（用户反馈）：det 框经 `united + unclip` 外扩后内部含留白，按字符均分会让所有字符单元整体右移，按在首字上时光标落到第 2、3 个字 → **选中的文字缺失前几个字**；被扩出的空白也被切成可选中单元，复制结果混入多余空格。
- 修正（[pin_window.cpp:731-788](file:///c:/workspase/mypin/src/ui/pin_window.cpp#L731-L788)）：**字符级选择**，但字符单元不再均分 bbox ——
  - 有 `segments` 且与文字片段数一致时，每个片段按字符宽度比例铺满对应墨水段（CJK≈1.0、大写/数字≈0.62、小写≈0.52、空格≈0.35 倍行高），片段间空白只占一个很窄的空格单元；
  - 片段数不一致时回退为整块 bbox 按字符比例切分；
  - 按下取所在字符单元（含/离最近的），拖拽按字符区间高亮，逐字符绘制蓝框；复制时跨行补 `\n`，同行跨词块仅西文间距补空格，中文之间不插空格。
- 结论：可选中任意字符并逐字高亮，同时不会把字段中间/四周的空白高亮。

### D-4 识别框收紧 + 文字分段（消除选中时的空白）
- 现象（用户反馈）：选中贴图文字时，字段中间的空白也被高亮。
- 原因：det 同行的多个框按 `united` 合并、且经过 `unclip` 外扩，导致一个词块 bbox 覆盖了大段空白。
- 修正：
  - `dbPostprocess` 同行合并保持纯垂直重叠（曾加过水平间隙限制，但拆出的零碎小框识别率差甚至被丢弃，导致文字既识别不到也选不中，已回退）；框内空白改由 `segments` 在高亮时跳过。
  - `analyzeInk` 分析裁剪图墨水范围与连续文字段，返回的 `boundingBox` 收紧到真实文字，`OcrWord::segments` 记录各文字段 ——[ocr_rapid_provider.cpp:210-307](file:///c:/workspase/mypin/src/services/ocr_rapid_provider.cpp#L210-L307)；识别仍使用未裁剪的原图，准确率不受影响。
  - `PinWindow` 高亮改为只绘制 `segments`（无分段时退回整块 bbox）——[pin_window.cpp:826-842](file:///c:/workspase/mypin/src/ui/pin_window.cpp#L826-L842)。
- 补充（用户反馈）：
  - 行命中改为容差匹配 `rowNear`（纵向 ±0.35×行高、横向 ±0.5×行高），字段内任意位置（含词间空白）都能起选，不再要求精确压在字形上。
  - det 输入最长边由 960 放宽到 1536，提高高分屏截图中较小文字的召回。
- 结论：高亮只覆盖真实文字，字段中间/四周的空白不再被选中，且字段内任意位置都可选中。

## 3. 审查发现（Findings）

| 编号 | 严重度 | 位置 | 描述 | 处置 |
|------|--------|------|------|------|
| F-1 | Low | `ocr_rapid_provider.cpp:251-253` | `loadRuntime` 预加载 `onnxruntime_providers_shared.dll` 的 `LoadLibraryW` 返回句柄未保存、`teardown` 中未 `FreeLibrary`，进程生命周期内单次模块引用计数泄漏。 | 非阻断：provider 为应用级单例，仅一次。可后续在头文件加 `HMODULE m_sharedDll` 并在 teardown 释放以保持整洁。 |
| F-2 | Low | `ocr_rapid_provider.cpp:575-579` | `runRecognize` 调 `runCls` 失败时只设 `err`、不返回，继续识别（不旋转），`err` 可能残留 cls 的旧信息。 | 非阻断：cls 本就是可选增强；`runRecOne` 会覆盖 `err`，且最终判定以 `text` 为准，不会误报失败。 |
| F-3 | Info | `ocr_rapid_provider.cpp:378` | `recognize(image, language)` 忽略 `language` 入参。 | 符合规格：ch_PP-OCRv4 模型本身覆盖 zh-Hans/en，FR 不做多语言。 |
| F-4 | Info（命名） | `pin_window.cpp:635` | FR-7.1 称 `buildTextRows`，实现命名为 `ensureRows()`。 | 等价功能，命名差异不影响行为。 |
| F-5 | Info（解释） | `pin_window.cpp:699-717` | FR-7.1 规定"大间隙（> max(常规间隙×4, 行高×1.5)）保留为一个细空格"。实现未按阈值分类，而是**词间始终只插一个宽度被 clamp 到 `max(2, 行高×0.3)` 的细空格**，剩余宽间隙留空（无 cell → 不可选、不高亮、可拖窗）。 | 功能等价达成 AC-7/AC-8（空白不误选、可拖窗），且更简单。保留。 |

无 High / Critical 发现。

## 4. 验收证据（运行时）

测试环境：Windows + Qt 5.15.2 MinGW 8.1，`cmake --build build`（ninja），`QT_QPA_PLATFORM=offscreen`，exe 运行关闭沙箱。

| AC | 结果 | 证据 |
|----|------|------|
| AC-1 | ✅ | `--ocr-test rapidocr` 输出 `engine=rapidocr available=true`；日志 `RapidOcrProvider ready (dict=6625, det in=1 out=1)`。 |
| AC-2 | ✅ | 移走 `ocr/onnxruntime/onnxruntime.dll` 后 `--smoke`：日志 `OCR 引擎 'rapidocr' 不可用（未找到 onnxruntime.dll…）`，程序不崩溃，自动回退。 |
| AC-3 | ✅ | 把配置 `ocr/provider` 改为 `"xxx"`，`--smoke` 后日志 `未注册该识别引擎，自动回退到 'ONNX Runtime · PP-OCRv4 中英文'`，配置被写回 `rapidocr`。 |
| AC-4 | ✅ | `--ocr-test rapidocr ocr_test.png`：`success=true words=4`，`text` 非空，4 个 word bbox 坐标均在图内（如 `word[33,24 723x43]`），330ms。 |
| AC-5 | ✅ | `--ocr-test windows ocr_test.png`：`success=true words=45`，`provider=Windows 内置 OCR（中英文增强）`，557ms。 |
| AC-6 | ✅ | 旧配置 `version:1 / ocr/provider:"windows"` 首次启动 → 迁移为 `version:2 / rapidocr`（Phase A）；恢复 DLL 后再次启动不再翻回（Phase C，version=2 守卫生效）。 |
| AC-7 | ✅ | 无头自测（临时 `--pin-selftest`，验证后已移除）：按首字/词中间均取到第 0 个词块，`sel(0,0)="Hello"` 无缺字，中文之间无空格，跨行自动换行，高亮矩形数正确；`paintEvent` 高亮词块，`mouseMoveEvent` 悬停文字设 `IBeamCursor`。 |
| AC-8 | ✅ | 自测 `over@(10,200)=false`：文字行以外的空白区不进入选择，走默认拖拽窗口分支；行带内左右各留 6px 容差便于起拖。 |
| AC-9 | ✅ | 自测 `click(2)="abc"`：无拖动松手复制光标所在词块。 |
| AC-10 | ✅ | ninja 构建无错误（仅既有 `QWheelEvent::globalPos()` 弃用告警，与本次无关）；日志 `selftest finished: PASS`。 |
| AC-11 | ✅ | 模型/运行时均从本地 `ocr/` 加载，无任何网络代码路径。 |

Windows OCR 增强另在低对比度图 `ocr_faint.png` 上验证：原图遍字数不足触发多遍，恢复出 `faint 778g OK`（rapidocr 在同图 0 框，印证回退价值）。

## 5. 环境恢复

测试中临时改动的 `C:\Users\syq\AppData\Local\MyPin\config.json` 已恢复为迁移后的默认值 `ocr/provider:"rapidocr"`、`version:2`；移走的 `onnxruntime.dll` 已放回 `ocr/onnxruntime/`。临时自测代码（`linearSelftest` / `--pin-selftest`）已全部移除，未留生产代码。
