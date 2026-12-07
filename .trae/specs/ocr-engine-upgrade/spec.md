# 规格：OCR 引擎升级（ONNX Runtime · PP-OCRv4）+ 贴图文字线性选择

来源：`prompt.md`（用户要求"按照这个继续开发，下载源用国内的"）

## 1. 背景与目标

mypin 当前 OCR 依赖 Windows 内置 OCR（PowerShell 调用 `Windows.Media.Ocr`）。目标：

1. **新增 `RapidOcrProvider`**：在本地用 ONNX Runtime C API 推理 PP-OCRv4（检测 + 方向分类 + 识别），设为**默认**引擎，Windows OCR 降级为备用。
2. **ONNX Runtime 运行时动态加载**：`LoadLibraryW` + `OrtGetApiBase`，避免 MinGW 链接 MSVC `.lib`，无文件时不崩溃、不报链接错误。
3. **健壮性**：DLL/模型/字典任一缺失，`isAvailable()` 返回 false 并给出 `unavailableReason()`，驱动引擎回退。
4. **Windows OCR 质量增强**：展平背景 / 对比度拉伸 / Otsu 二值化 / 多遍识别 / 行聚类，缩小与专用引擎的差距。
5. **贴图窗口文字选择升级**：用"编辑器式线性文本选择"（光标 from→to，拖拽选连续文字）替代当前矩形框选；大段空白不参与选择；单击复制所在段。
6. **配置迁移**：默认引擎从 `windows` 一次性迁移到 `rapidocr`，用户手动改回后绝不被覆盖。

## 2. 现状（已存在，本规格在此基础上叠加）

- `src/services/ocr_service.h`：`OcrWord{ QString text; QRect boundingBox; }` 与 `OcrResult::words` 已存在。
- `OcrProvider` 接口：`id() / displayName() / isAvailable() / unavailableReason() / languages() / recognize(image, language)`；`OcrService` 管理 provider 列表 + active id。
- `WindowsOcrProvider`：PowerShell 脚本已输出 `words[]`（含 x/y/width/height），C++ 解析并按显示↔原图比例还原 bbox。
- `PinWindow`：已有 `setOcrWords()` / `wordWidgetRect()` / `wordIndexAt()` / `collectSelectedText()` / `m_ocrWords` 缓存 / 绘制高亮；悬停文字显示 `IBeamCursor`，**当前为矩形框选**，松手复制选区内文字。
- `Config::applyMigrations()`：`version` 缺省→1，空 `ocrProvider`→`windows`；`kOcrProvider` 键 = `"ocr/provider"`；默认值列表含 `kOcrProvider = "windows"`。
- `application.cpp`：注册 `WindowsOcrProvider`，启动时从配置设置 active。
- `main.cpp`：`--ocr-test <img>` 已有，未接引擎参数。
- 资源已就位（全部国内源）：
  - 模型 `ocr/models/`（来自 ModelScope 国内镜像）：`ch_PP-OCRv4_det_infer.onnx`、`ch_PP-OCRv4_rec_infer.onnx`、`ch_ppocr_mobile_v2.0_cls_infer.onnx`
  - 运行时 `ocr/onnxruntime/`（来自 NuGet 国内 CDN，12MB/s）：`onnxruntime.dll`、`onnxruntime_providers_shared.dll`、`include/*.h`（含 `onnxruntime_c_api.h`）

## 3. 功能需求（FR）

### FR-1 资源与构建
- FR-1.1 `CMakeLists.txt` 加入 `src/services/ocr_rapid_provider.{h,cpp}`，并将 `ocr/onnxruntime/include` 加入包含目录。
- FR-1.2 `.gitignore` 放行 `ocr/onnxruntime/*.dll`（运行时必需）；其余二进制按需忽略。
- FR-1.3 新建 `ocr/README.md`：目录结构、DLL 与模型查找顺序、国内获取方式。
- FR-1.4 运行时 DLL 查找顺序：exe 同级 → `ocr/onnxruntime/` → `../ocr/onnxruntime/`。模型查找顺序：`ocr/models/` → `../ocr/models/` → `models/`。

### FR-2 RapidOcrProvider（新增）
- FR-2.1 动态加载 `onnxruntime.dll`，通过 `OrtGetApiBase` 获取 `OrtApi`；失败则 `isAvailable()==false`，reason 指明"未找到 onnxruntime.dll / OrtGetApiBase 缺失"。
- FR-2.2 创建 3 个 `OrtSession`：det / cls / rec；任一加载失败则整体不可用，reason 指明缺失的模型文件。
- FR-2.3 从 rec 模型元数据 `character` 键加载字典：前插 CTC 空白，末尾追加空格。
- FR-2.4 识别流程：图片缩放最长边到 960（det 输入）→ DB 后处理（归一化 `(x/255-0.5)/0.5`，阈值 0.3，8 邻域连通域，平均分 ≥0.5 过滤，box 还原到原图，同行块按垂直重叠合并）→ cls 旋转 0/180 判定 → rec 裁剪行（高 48，宽按比例限 `[320,2400]` 并对齐 4）→ CTC（argmax，去空白/重复）。
- FR-2.5 输出 `OcrResult`：`success`、`text`（按行阅读顺序拼接，行间 `\n`）、`words`（每个 word 带原图坐标 bbox 与 text）。
- FR-2.6 `id()=="rapidocr"`，`displayName()` 为 "ONNX Runtime · PP-OCRv4 中英文"，`languages()` 返回 `zh-Hans`/`en`。
- FR-2.7 线程安全：`m_probeMutex` 保证 `ensureProbe()` 仅执行一次；`m_runMutex` 串行化推理。
- FR-2.8 全程离线，无任何网络请求。

### FR-3 引擎注册与回退
- FR-3.1 `application.cpp` 在 `WindowsOcrProvider` **之前**注册 `RapidOcrProvider`。
- FR-3.2 启动时若配置指定的引擎不可用，按注册顺序回退到第一个可用引擎，并把**实际选中的引擎 id 写回配置**（避免下次又失败）。
- FR-3.3 所有 provider 的 `isAvailable()` / `unavailableReason()` 在日志可查。

### FR-4 配置迁移
- FR-4.1 `Config` 默认 `ocrProvider` 改为 `rapidocr`。
- FR-4.2 新增 v2 迁移：仅当旧配置值为 `windows`（或空，且未被用户显式选择过）时一次性改为 `rapidocr`；用户之后改回 `windows` 不再被覆盖。
- FR-4.3 空值回退为 `rapidocr`。

### FR-5 入口与设置 UI
- FR-5.1 `main.cpp --ocr-test` 接受引擎参数（默认 `rapidocr`），注册两个 provider，失败回退到 `windows`；输出识别结果与耗时。
- FR-5.2 设置对话框文案提及"ONNX Runtime + PP-OCRv4，约 16MB，离线运行；不可用时自动回退 Windows 内置 OCR"；语言选项标签更新。
- FR-5.3 `WindowsOcrProvider::displayName()` 改为 "Windows 内置 OCR（中英文增强）"。

### FR-6 Windows OCR 质量增强
- FR-6.1 增加 `flattenImage`、`stretchContrast`、`binarizeOtsu`、`upscaleImage` 预处理；多遍识别（原图 / 增强 / 二值 / 放大）取最佳。
- FR-6.2 增加 `mergeWord`、`buildTextFromWords`、行聚类，改善断行/断字。
- FR-6.3 兼容识别中文、英文、中英混排。

### FR-7 贴图线性文本选择（重构 PinWindow）
- FR-7.1 新增 `buildTextRows`：把每行 word 展开为逐字符布局（word bbox 按字数均分，word 间间隙补一个空格字符）；大间隙（> max(常规间隙×4, 行高×1.5)）保留为一个细空格、不高亮不可选。
- FR-7.2 新增 `textCaretAt(pos)` / `collectLinearSelection(from, to)` / `selectedCharRects()`：按字符命中与"光标 from→to"收集连续文字。
- FR-7.3 悬停在文字（含细空格）上显示工字形光标；在大段空白上显示箭头光标且拖动窗口。
- FR-7.4 拖拽选连续文字（跨行按阅读顺序），高亮选中字符；松手复制到剪贴板。
- FR-7.5 单击（无移动或极小位移）复制光标所在文字段到剪贴板。
- FR-7.6 `mousePress/Move/Release/paintEvent` 相应更新；移除旧的矩形框选逻辑。

## 4. 非功能需求
- NFR-1 完全离线，不发起网络请求（除已有日志外）。
- NFR-2 不崩溃：任何资源缺失 → 优雅降级到 Windows OCR。
- NFR-3 不新增全局/系统级依赖（不 `pip install` 到系统；DLL 随程序分发）。
- NFR-4 保持 Qt 5.15 / MinGW 8.1 工具链可编译；不链接 MSVC `.lib`。

## 5. 约束与依赖（已验证）
- **下载源必须国内**：GitHub 直连及代理（ghproxy、gh-proxy、jsdelivr、raw.gitmirror 等）在本环境均不可用。已验证可用的国内源：
  - 模型 → ModelScope：`https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/master/onnx/PP-OCRv4/{det,rec,cls}/<file>`
  - DLL + 头文件 → NuGet：`https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/1.17.0/microsoft.ml.onnxruntime.1.17.0.nupkg`（实测 12MB/s）
- 所有资源已下载并部署到 `ocr/` 目录，无需再次下载。
- MinGW 下 `onnxruntime_c_api.h` 可能需要 SAL 宏桩（`specstrings.h`）；编译若报错再补齐。

## 6. 验收标准（AC）

**可客观验证（Rule）：**
- AC-1：`RapidOcrProvider` 实现 `OcrProvider` 接口，`id()=="rapidocr"`；当 DLL + 模型齐全时 `isAvailable()==true`。
- AC-2：删除/重命名 `onnxruntime.dll` 或任一模型文件后，`isAvailable()==false` 且 `unavailableReason()` 非空、指明缺失项；程序不崩溃。
- AC-3：启动时把配置 `ocrProvider` 设为不存在的 id（如 `"xxx"`），程序自动回退到可用引擎并把实际引擎写回配置。
- AC-4：`--ocr-test rapidocr <含中英文的图片>` 返回 `success=true`，`text` 非空，`words` 非空且每个 word 有合法 bbox（坐标在图内）。
- AC-5：`--ocr-test windows <图片>` 仍能识别，`displayName` 为 "Windows 内置 OCR（中英文增强）"。
- AC-6：新配置（无 `ocrProvider` 键）默认值为 `rapidocr`；旧 `windows` 配置首次启动迁移为 `rapidocr`，之后手动改回 `windows` 不再被覆盖。
- AC-7：贴图生成后自动 OCR；悬停文字显示工字形光标；拖拽可选中连续文字，松手已复制到剪贴板（剪贴板内容与选中文字一致）。
- AC-8：在贴图的大段空白处按下并拖动 → 移动窗口而非选择文字。
- AC-9：单击某段文字 → 剪贴板为该段文字。
- AC-10：构建通过（`ninja` 无错误），`--selftest` 通过。
- AC-11：全流程无网络请求（抓包/日志确认离线）。

**需人工主观判断（Rubric，U 表示 usability）：**
- AC-U1：PP-OCRv4 对代码截图、中英文混排的识别准确率相对 Windows OCR 有可感知提升。
- AC-U2：贴图文字选择体验接近文本编辑器（光标定位准确、跨行连续、空白不误选）。
- AC-U3：引擎缺失时的降级提示对用户清晰（设置对话框 / 日志）。

## 7. 不做（Non-Goals）
- 不引入 GPU / CUDA provider（仅 CPU）。
- 不做多语言扩展（仅 zh-Hans / en）。
- 不做 OCR 结果编辑、翻译、导出等延伸功能。
- 不修改贴图窗口的其他既有行为（缩放、旋转、置顶等）。
