# OCR 运行时资源

本目录存放 mypin 本地 OCR 引擎（ONNX Runtime · PP-OCRv4）所需的运行时文件。
全部资源均可从**国内源**获取，无需访问 GitHub。

## 目录结构

```
ocr/
  onnxruntime/
    onnxruntime.dll                      # ONNX Runtime C API 运行时（CPU, x64）
    onnxruntime_providers_shared.dll     # provider 共享库（运行时依赖）
    include/
      onnxruntime_c_api.h                # C API 头文件
      ...                                # 其余头文件
  models/
    ch_PP-OCRv4_det_infer.onnx           # 文本检测模型
    ch_PP-OCRv4_rec_infer.onnx           # 文本识别模型
    ch_ppocr_mobile_v2.0_cls_infer.onnx  # 方向分类模型
```

## 查找顺序（运行时）

**DLL**（`RapidOcrProvider` 动态加载）：
1. 可执行文件同级目录
2. `ocr/onnxruntime/`
3. `../ocr/onnxruntime/`

**模型**：
1. `ocr/models/`
2. `../ocr/models/`
3. `models/`

任一缺失时引擎自动标记为不可用，并回退到 Windows 内置 OCR。

## 国内获取方式

### 模型（ModelScope 魔搭）

基础路径：`https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/master/onnx/PP-OCRv4/`

| 文件 | 子路径 |
|---|---|
| `ch_PP-OCRv4_det_infer.onnx` | `PP-OCRv4/det/ch_PP-OCRv4_det_infer.onnx` |
| `ch_PP-OCRv4_rec_infer.onnx` | `PP-OCRv4/rec/ch_PP-OCRv4_rec_infer.onnx` |
| `ch_ppocr_mobile_v2.0_cls_infer.onnx` | `PP-OCRv4/cls/ch_ppocr_mobile_v2.0_cls_infer.onnx` |

> 仓库文件清单可查：`https://www.modelscope.cn/api/v1/models/RapidAI/RapidOCR/repo/files?Recursive=true`

### ONNX Runtime（NuGet，国内 CDN 实测 ~12MB/s）

包：`Microsoft.ML.OnnxRuntime` 1.17.0

下载 URL：
```
https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/1.17.0/microsoft.ml.onnxruntime.1.17.0.nupkg
```

`.nupkg` 即 zip 压缩包，解压后：
- `runtimes/win-x64/native/onnxruntime.dll` 及 `onnxruntime_providers_shared.dll` → `ocr/onnxruntime/`
- `build/native/include/*.h` → `ocr/onnxruntime/include/`

> Windows PowerShell：`Copy-Item xxx.nupkg xxx.zip; Expand-Archive xxx.zip .\out`（`Expand-Archive` 不识别 `.nupkg` 扩展名）。

## 说明

- 不链接 MSVC `.lib`：程序通过 `LoadLibraryW` 动态加载 `onnxruntime.dll`，因此 MinGW 工具链可直接编译。
- 完全离线运行：加载后不发起任何网络请求。
