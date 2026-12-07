# 任务拆解：OCR 引擎升级 + 贴图线性选择

> 依赖：spec.md 已批准。资源（模型/DLL/头文件）已全部部署到 `ocr/`。
> 构建验证方式：`c:\workspase\mypin\build` 下 `ninja`。

---

## Task 1 — 构建/资源/忽略文件基础
**目标**：让 RapidOcrProvider 能被编译、资源随程序分发。

- [ ] `CMakeLists.txt`：添加 `src/services/ocr_rapid_provider.h` 与 `.cpp` 到目标源文件；`include_directories` 加入 `ocr/onnxruntime/include`。
- [ ] `.gitignore`：放行 `ocr/onnxruntime/*.dll`（不忽略这两个运行时 DLL）；忽略 `ocr/` 下其他不应入库的大二进制（若已有规则则合并）。
- [ ] 新建 `ocr/README.md`：目录树、DLL 查找顺序、模型查找顺序、国内获取链接（ModelScope + NuGet）。

**覆盖 AC**：AC-1（编译基础）、AC-11
**TR**：`ninja` 配置阶段不报错；`ocr/README.md` 存在且含两个国内源链接。

---

## Task 2 — RapidOcrProvider 骨架 + 动态加载 + 探测
**目标**：能被注册、`isAvailable()` 正确反映 DLL/模型/字典状态，不崩溃。

- [ ] 新建 `src/services/ocr_rapid_provider.h` / `.cpp`。
- [ ] `OrtLoader`：`LoadLibraryW` 按顺序（exe 同级 → `ocr/onnxruntime/` → `../ocr/onnxruntime/`）加载 `onnxruntime.dll`，`GetProcAddress("OrtGetApiBase")` 获取 `OrtApi*`；失败记录 reason。
- [ ] `ensureProbe()`（`m_probeMutex` 保护，仅一次）：尝试加载 3 个模型 session + 读取字典；任一步失败 → `m_available=false`，`m_reason` 指明缺失项。
- [ ] `isAvailable()` / `unavailableReason()` / `id()=="rapidocr"` / `displayName()` / `languages()`。
- [ ] 临时 `recognize()` 返回空结果（待 Task 3 填充），保证可编译。

**覆盖 AC**：AC-1、AC-2
**TR**：重命名 `onnxruntime.dll` → 启动不崩溃，`isAvailable()==false`，reason 非空；恢复后 `isAvailable()==true`。

---

## Task 3 — RapidOcrProvider 推理实现（检测/分类/识别/后处理）
**目标**：完整 PP-OCRv4 推理管线，输出带 bbox 的 `OcrResult`。

- [ ] 模型加载：det（输入名/输出名从 session 读取）、cls、rec；字典从 rec 元数据 `character` 加载（前插 blank，末加空格）。
- [ ] 检测：最长边缩放到 960，`(x/255-0.5)/0.5` 归一化，DB 后处理（阈值 0.3 / 8 邻域 CC / 平均分 ≥0.5 过滤 / box 还原原图 / 同行块按垂直重叠合并）。
- [ ] 分类：对每个文本行做 0/180 旋转判定。
- [ ] 识别：裁剪行 → 高 48、宽按比例 `[320,2400]` 对齐 4 → CTC argmax 去空白/重复 → 结合字典得文字。
- [ ] 组装 `OcrResult`：`text` 按行阅读顺序用 `\n` 拼接；`words` 含 text + 原图 bbox。
- [ ] `recognize()` 全程 `m_runMutex` 串行化；异常/失败 → `success=false` + reason，不抛异常。

**覆盖 AC**：AC-1、AC-4
**TR**：`--ocr-test rapidocr <图>` 成功且 words 带合法 bbox；对纯代码截图能还原文字。

---

## Task 4 — 引擎注册 / 回退 / 配置迁移 / 入口与 UI
**目标**：默认用 rapidocr，不可用时优雅回退并写回配置。

- [ ] `application.cpp`：先注册 `RapidOcrProvider` 再注册 `WindowsOcrProvider`；启动后若所选引擎不可用 → 按注册顺序找第一个可用的 → 设为 active 并写回配置（`Config::set`），日志记录原因。
- [ ] `config.cpp`：默认 `kOcrProvider = "rapidocr"`；`applyMigrations()` 增加 v2 迁移：旧值 `windows` 或空 → 改 `rapidocr`（一次性，版本号推进到 2）；用户显式选过的值不覆盖；空值回退 `rapidocr`。
- [ ] `main.cpp`：`--ocr-test` 接受引擎参数（默认 `rapidocr`），注册两个 provider，失败回退 `windows`，输出结果 + 耗时。
- [ ] `ocr_windows_provider.h/.cpp`：`displayName()` → "Windows 内置 OCR（中英文增强）"。
- [ ] `settings_dialog.cpp`：引擎说明文案更新（ONNX Runtime + PP-OCRv4 / 约 16MB / 离线 / 自动回退）；语言选项标签更新。

**覆盖 AC**：AC-2、AC-3、AC-5、AC-6、AC-U3
**TR**：配 `ocrProvider=xxx` 启动 → 日志显示回退、配置被写回实际引擎；旧 `windows` 配置首次启动变 `rapidocr`，改回后重启不被覆盖。

---

## Task 5 — Windows OCR 质量增强
**目标**：提升备用引擎识别质量。

- [ ] 在 `ocr_windows_provider.cpp` 增加预处理：`flattenImage`（展平背景光照）、`stretchContrast`、`binarizeOtsu`、`upscaleImage`。
- [ ] 多遍识别：原图 / 对比度增强 / 二值 / 放大，取置信度/字数最佳结果。
- [ ] 行聚类与 `mergeWord` / `buildTextFromWords`，改善断行。
- [ ] 解析语言参数，兼容中英文。

**覆盖 AC**：AC-5、AC-U1
**TR**：`--ocr-test windows` 仍成功；对低对比度截图识别字数提升（主观）。

---

## Task 6 — 贴图线性文本选择重构
**目标**：编辑器式线性选择替代矩形框选。

- [ ] `pin_window.h`：声明 `buildTextRows` / `textCaretAt` / `collectLinearSelection` / `selectedCharRects` / `splitWideGaps` / `ocrRows` / `ocrSegments` / `selectedSegments` 及所需成员（行字符布局缓存、选择起止光标）。
- [ ] `pin_window.cpp`：实现逐字符行布局（word bbox 按字数均分，word 间补空格；大间隙保留细空格不参与高亮/选中）。
- [ ] 命中：悬停文字/细空格 → `IBeamCursor`；大段空白 → 箭头 + 拖动窗口。
- [ ] `mousePressEvent`：在文字上按下 → 记录锚点光标，进入选择态；在空白按下 → 走原有窗口拖动。
- [ ] `mouseMoveEvent`：选择态下更新终点光标，重绘高亮。
- [ ] `mouseReleaseEvent`：有位移 → 复制 `collectLinearSelection`；无位移（单击）→ 复制所在段；清空选择态。
- [ ] `paintEvent`：用 `selectedCharRects()` 绘制选中高亮（不再画矩形选区）。
- [ ] 移除旧矩形框选相关逻辑（`collectSelectedText(QRect)` 可保留为内部辅助或删除，确保不被调用）。

**覆盖 AC**：AC-7、AC-8、AC-9、AC-U2
**TR**：贴图上拖拽可选连续文字并复制；空白处拖动移动窗口；单击复制段。

---

## Task 7 — 整体构建与回归验证
**目标**：全量编译 + 关键路径验证通过。

- [ ] `build` 下 `ninja` 全量编译无错误（含 MinGW SAL 桩处理，若 `onnxruntime_c_api.h` 在 MinGW 下报 `specstrings.h` 缺失，则在 `ocr/onnxruntime/include/` 补 `specstrings.h` 桩）。
- [ ] `--ocr-test rapidocr <图>`、`--ocr-test windows <图>` 各跑一次，确认输出。
- [ ] `--selftest` 通过。
- [ ] 手动：启动主程序 → 截一张图贴图 → 验证自动 OCR + 线性选择 + 空白拖动 + 单击复制。
- [ ] 手动：临时移走 DLL 验证降级回退 + 配置写回。

**覆盖 AC**：AC-1 ~ AC-11、AC-U1 ~ AC-U3
**TR**：所有 Rule 类 AC 通过，无编译错误、无崩溃。

---

## 验证完成标准
- spec.md 中所有 Rule 类 AC（AC-1 ~ AC-11）均通过。
- `ninja` 构建无错误。
- 不依赖任何网络请求（离线运行）。
- 进入 Spec Mode Review 阶段，生成 `review.md` 独立审查并修复发现。
