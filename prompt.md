# mypin OCR 引擎升级改动说明
---

## 一、任务背景与目标

**背景**：原有文字识别只依赖 Windows 10/11 内置 OCR（`WindowsOcrProvider`，默认 `zh-Hans-CN` 模型）。在识别代码片段、英文、中英文混排时，拉丁字符和符号误识别严重，影响贴图文字选择与复制。

**目标**：

1. 引入一个完全本地、无需 Python/OpenCV、体积可控的 OCR 引擎，提升代码与中英文混排的准确率。
2. 保持离线、不上传截图、不发起网络请求。
3. 新引擎不可用时自动回退到 Windows 内置 OCR，不能因为缺少依赖导致功能不可用。
4. 改善贴图上的文字选择体验：支持像编辑器一样按起点→终点线性选择部分文字，大段空白不参与选择。

**最终方案**：用 **ONNX Runtime C API 直接推理 PP-OCRv4**（det + rec 两个模型，约 16MB），新增 `RapidOcrProvider`，并把它设为默认引擎，Windows OCR 作为兜底。

---

## 二、开发方向

- **引擎层**：在现有 `OcrProvider` 接口下新增实现，不改动上层调用方式；通过 `OcrService::addProvider` 注册，按 id 切换。
- **依赖策略**：ONNX Runtime 采用**运行时动态加载 DLL**（`LoadLibraryW` + `OrtGetApiBase`），避免 MinGW 链接 MSVC 的 `.lib` 导入库；头文件只用于编译期类型声明。
- **健壮性优先**：所有资源探测（DLL、模型、字典）失败都要给出明确原因，并让上层能感知 `isAvailable()` 后回退。
- **识别质量**：在 Windows OCR 侧补充多遍识别与图像预处理；在贴图交互侧补充行聚类与逐字符线性选择，按在文字上选文字、按在无文字处拖动窗口。
- **配置兼容**：默认引擎从 `windows` 切到 `rapidocr`，但只做一次版本迁移，不能覆盖用户之后的手动选择。

---

## 三、具体改动清单

### 1. 构建与资源

- `CMakeLists.txt`
  - 新增 `src/services/ocr_rapid_provider.{h,cpp}` 到 `MYPIN_SOURCES`。
  - 把 `ocr/onnxruntime/include` 加入 `target_include_directories`。
- `.gitignore`
  - 例外放行 `ocr/onnxruntime/*.dll`：ONNX Runtime DLL 与模型是运行时依赖，无法由源码重建，需随程序分发。
- 新增 `ocr/` 目录（未跟踪资源）
  - `ocr/models/ch_PP-OCRv4_det_infer.onnx`（检测）
  - `ocr/models/ch_PP-OCRv4_rec_infer.onnx`（识别）
  - `ocr/models/ch_ppocr_mobile_v2.0_cls_infer.onnx`（方向分类，当前未接入）
  - `ocr/onnxruntime/onnxruntime.dll`、`onnxruntime_providers_shared.dll`
  - `ocr/onnxruntime/include/onnxruntime_c_api.h`、`specstrings.h`（MinGW 用 SAL 宏桩）
  - `ocr/README.md`：目录结构、查找顺序、编译与设置说明。

### 2. 新增 `RapidOcrProvider`（`src/services/ocr_rapid_provider.{h,cpp}`）

- 实现 `OcrProvider` 接口：`id() == "rapidocr"`，显示名“ONNX Runtime · PP-OCRv4 中英文”，语言 `zh-Hans`/`en`。
- **动态加载**：按顺序查找 `onnxruntime.dll`（exe 目录、`ocr/onnxruntime/`、`../ocr/onnxruntime/`），`GetProcAddress("OrtGetApiBase")` 取 API。
- **模型查找**：按 `ocr/models/`、`../ocr/models/`、`models/` 顺序查找 det/rec 模型。
- **会话初始化**：`CreateEnv` → `CreateSessionOptions`（2 线程、`ORT_ENABLE_ALL`）→ CPU MemoryInfo → 两个 Session → 查询输入输出名。
- **字典加载**：从 rec 模型 metadata 的 `character` 键读取字符集，前补 CTC blank、后补空格。
- **检测（DB 后处理）**：输入归一化到 `(x/255-0.5)/0.5`；概率阈值 0.3，8 邻域连通域，按平均分 ≥ 0.5 过滤，框外扩后映射回原图；同一行文字块按垂直重叠合并。
- **识别（CTC）**：裁剪行图 → 高 48、宽按比例并限制在 `[320,2400]` 且对齐 4 → 推理 → 逐时间步取 argmax，去 blank、去重复。
- **后处理**：按行聚类、行内按 x 排序并按间距补空格；`normalizeCodeLine` 修正代码/命令常见误识别（`git` 子命令粘连、引号前空格、全角标点、`${{ }}`、`GITHUB_TOKEN` 等）；`run:` 后紧跟 `git` 命令时补回 `run: |`。
- **线程安全**：`ensureProbe` 用 `m_probeMutex` 做一次性探测，`recognize` 用 `m_runMutex` 串行化推理。

### 3. 应用与配置

- `src/app/application.cpp`
  - 注册 `RapidOcrProvider`（在 Windows OCR 之前）。
  - 启动时读取配置引擎；若不可用，遍历可用引擎自动回退，并把实际引擎写回配置。
- `src/infra/config.cpp`
  - 默认 `kOcrProvider` 改为 `rapidocr`。
  - 新增配置版本 2 迁移：仅当旧值为 `windows` 时改为 `rapidocr`，只迁移一次，之后不覆盖用户选择。
  - 空值兜底也改为 `rapidocr`。
- `src/main.cpp`
  - `--ocr-test` 增加引擎参数（默认 `rapidocr`），同时注册两个 provider；指定引擎不可用时回退 `windows`。
- `src/ui/settings_dialog.cpp`
  - 文案改为默认 ONNX Runtime + PP-OCRv4、约 16MB、缺失时回退 Windows OCR。
  - 语言选项文案改为“自动（中英文优先）”“简体中文（中英文混排）”。
- `src/services/ocr_windows_provider.h`
  - 显示名改为“Windows 内置 OCR（中英文增强）”。

### 4. Windows OCR 识别质量增强（`src/services/ocr_windows_provider.cpp`）

- 抽出 `flattenImage`：透明通道铺白底。
- 新增 `stretchContrast`（灰度 + 1% 截断拉伸）、`binarizeOtsu`（Otsu 二值化，深色背景反相为白底黑字）、`upscaleImage`（限制最大边长）。
- **多遍识别**：
  1. 原图；
  2. 按原图文字中位高度自适应放大（目标约 38px 字高，倍数 1~4，限制总像素 1600 万）+ 对比度拉伸；
  3. 前两遍都无内容时，用 Otsu 二值化兜底。
- **结果选择**：按内容长度/行数比较选主结果；放大后允许内容略少以避免原图拆行结果胜出。
- **合并**：`mergeWord` 同位置以主结果优先，其余遍只补齐漏字；`buildTextFromWords` 用“垂直重叠 + 中心线距离”聚类重建行，避免一行被拆成多行。
- **语言解析**：`auto` 优先 `zh-Hans-CN`；新增精确匹配 `en-US`、`zh-Hans-CN`，再退化到前缀匹配。

### 5. 贴图文字选择（`src/ui/pin_window.{h,cpp}`）

- 新增 `splitWideGaps`：把 OCR 返回的整行按“连续两个及以上空格”拆成多个文字段，并按字符位置估算各段 bbox。
- 新增 `ocrRows()`：用“垂直重叠 ≥ 0.4 或中心线距离 ≤ 容差”聚类行，行从上到下、行内从左到右排序。
- 新增 `ocrSegments()`：用平均字符宽度估算空格宽度，相邻文字块间距超过约 1.2 个空格时拆成不同段。
- 新增 `selectedSegments()` / `collectSelectedText()`：按整段外接矩形命中并收集文字，作为单击复制的兜底。
- **线性文本选择**（替代原矩形框选）：
  - 新增 `buildTextRows()`：按行把文字块展开成逐字符布局（按字符数等分 bbox），词间空隙补空格字符。
  - 新增 `textCaretAt()`：鼠标点 → “行 + 字符光标位置”，取垂直最近行、按字符中心判断插入点。
  - 新增 `collectLinearSelection()`：按阅读顺序取起点光标到终点光标的连续文字，跨行用换行连接，反向拖动自动交换。
  - 新增 `selectedCharRects()`：返回选中字符矩形，`paintEvent` 逐字符填充高亮，效果与编辑器选中文本一致。
  - `mousePressEvent`：按在文字上即开始选择（不再要求点中具体文字块）；按在无文字位置仍拖动窗口。
  - `mouseReleaseEvent`：复制线性选中文字；仅单击（未拖出范围）时回退为复制所在文字段。
  - 悬停光标：命中文字显示工字形，否则箭头。
- **大段空白不参与选择**：
  - `buildTextRows()` 把词间空隙分为普通间距与大段空白（超过 `max(普通间距×4, 行高×1.5)`，如分栏/制表位）；大段空白只保留一个窄条空格，其余空白不高亮、不选中。
  - `textHitAt()` 改为按实际字符矩形判断命中，按在大段空白里视为无文字，改为拖动窗口。

---

## 四、遇到的问题与解决（不含网络问题）

| 问题 | 现象/原因 | 解决方式 |
| --- | --- | --- |
| Windows OCR 对代码/英文误识别多 | 内置 `zh-Hans-CN` 模型对拉丁字符、符号不敏感 | 引入 PP-OCRv4 ONNX 本地推理作为默认引擎 |
| MinGW 无法链接 ONNX Runtime | 官方只提供 MSVC 导入库，MinGW 直接链接失败 | 运行时 `LoadLibraryW` + `OrtGetApiBase` 动态取 API，无链接期依赖 |
| `onnxruntime_c_api.h` 在 MinGW 下编译失败 | 头文件依赖 Windows SAL 宏 | 提供 `specstrings.h` 宏桩，并把 include 目录加入工程 |
| 透明截图识别成黑底 | 透明区域被当作黑色参与识别 | `flattenImage` 统一铺白底 |
| 小字、低对比度文字漏识别 | 原图分辨率或对比度不足 | 自适应放大 + 对比度拉伸 + Otsu 二值化多遍识别 |
| 同一行被拆成多行、空格丢失 | 检测框/识别结果按块返回，简单按中心 y 聚类不稳 | 垂直重叠 + 中心线距离聚类；行内按间距补空格；`buildTextFromWords` 重建 |
| 多遍结果互相污染 | 不同遍的拆行、噪声混入最终文本 | 文本只用主结果重建，文字块用合并结果 |
| 贴图只能整行选中 | 选择以 OCR word/整行为单位，粒度太粗 | `splitWideGaps` + `ocrSegments` 细化到文字段 |
| 框选必须精确点中文字才能开始 | 原逻辑要求 `wordIndexAt >= 0`，否则拖动窗口 | 改为线性文本选择：按在文字上即开始，按在无文字处拖动窗口 |
| 无法只选一部分文字 | 矩形框选以整段为最小单位 | 逐字符布局 + 光标位置，按起点→终点阅读顺序选择连续文字 |
| 大段空白被整块选中/高亮 | 词间空格矩形覆盖整个空隙，行外接矩形也包含空白 | 大段空白只保留窄条空格；命中判断改为实际字符矩形 |
| 单击选不中文字 | 零尺寸选区被 `isEmpty()` 判空 | 线性选择为空时回退为复制所在文字段 |
| 默认引擎切换覆盖用户设置 | 直接改默认值会破坏已手动配置的引擎 | 配置版本 2 迁移，只迁移一次且仅迁移 `windows` |
| 缺少 DLL/模型导致无 OCR | 新引擎依赖外部文件 | `isAvailable()` 探测 + 启动时自动回退并写回配置 |
| 字典与输出类别数不一致 | 模型类别数与字典长度可能不同 | 记录日志，按 `labels.size()` 安全解码 |
| 代码行 OCR 常见符号错误 | 空格粘连、全角标点、`${{ }}` 被拆散 | `normalizeCodeLine` 规则化修正 |

---

## 五、验证方式

```bash
# 构建
cmake --build build

# 用新引擎识别单张图片
mypin.exe --ocr-test path/to/image.png rapidocr

# 用 Windows 引擎对照
mypin.exe --ocr-test path/to/image.png windows

# 自检
mypin.exe --selftest
```

重点验证：

1. 缺少 `onnxruntime.dll` 或模型时，程序仍能启动并回退到 Windows OCR，设置页显示原因。
2. 代码截图（含 `git` 命令、URL、YAML）识别结果空格与符号正确。
3. 贴图文字支持线性选择：按在文字上拖动可只选一部分，跨行按阅读顺序连接；单击复制所在文字段；按在无文字或大段空白处拖动窗口。
4. 旧配置（`ocrProvider=windows`）升级后只迁移一次，手动改回后不被覆盖。

---

## 六、注意事项

- `ocr/` 下的模型与 DLL 是二进制运行时依赖，需随发布包分发；源码仓库仅通过 `.gitignore` 例外放行 DLL。
- `ch_ppocr_mobile_v2.0_cls_infer.onnx`（方向分类）当前未接入，竖排/旋转文本可能识别效果有限。
- `RapidOcrProvider` 目前只支持中英文（`zh-Hans`/`en`），其他语言请使用 Windows OCR。
- 推理串行执行（`m_runMutex`），大批量识别时注意耗时。