#include "services/ocr_rapid_provider.h"

#include "infra/logger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTransform>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <cstring>

#include <windows.h>
#include <onnxruntime_c_api.h>

namespace mypin {

namespace {

// OrtStatus 检查：成功返回 true；失败填充 err 并释放 status。
bool checkOrt(const OrtApi* api, OrtStatus* s, const char* ctx, QString& err)
{
    if (!s) return true;
    const char* msg = api ? api->GetErrorMessage(s) : nullptr;
    err = QStringLiteral("%1: %2")
              .arg(QString::fromUtf8(ctx), QString::fromUtf8(msg ? msg : "unknown error"));
    if (api) api->ReleaseStatus(s);
    return false;
}

QStringList dllSearchDirs()
{
    const QString app = QCoreApplication::applicationDirPath();
    QStringList dirs;
    dirs << app;
    dirs << QDir(app).absoluteFilePath("ocr/onnxruntime");
    dirs << QDir(app).absoluteFilePath("../ocr/onnxruntime");
    dirs << QDir::current().absoluteFilePath("ocr/onnxruntime");
    dirs.removeDuplicates();
    return dirs;
}

QStringList modelSearchDirs()
{
    const QString app = QCoreApplication::applicationDirPath();
    QStringList dirs;
    dirs << QDir(app).absoluteFilePath("ocr/models");
    dirs << QDir(app).absoluteFilePath("../ocr/models");
    dirs << QDir::current().absoluteFilePath("ocr/models");
    dirs << QDir::current().absoluteFilePath("models");
    dirs.removeDuplicates();
    return dirs;
}

QString findModelFile(const QString& name)
{
    for (const auto& d : modelSearchDirs()) {
        const QString p = QDir(d).absoluteFilePath(name);
        if (QFile::exists(p)) return p;
    }
    return QString();
}

} // namespace

// DB 后处理：从概率图得到文本框（原图坐标）。
// prob 布局 [H, W]（已去掉 batch/channel 维），对应 det 输入的 1/4 分辨率。
void RapidOcrProvider::dbPostprocess(const float* prob, int H, int W, int detW, int detH,
                                     int origW, int origH, std::vector<DetBox>& out)
{
    const float thresh = 0.3f;
    const float boxThresh = 0.5f;
    const float unclipRatio = 2.0f;
    const int N = H * W;
    if (N <= 0) return;

    std::vector<uint8_t> bitmap(N, 0);
    for (int i = 0; i < N; ++i)
        if (prob[i] >= thresh) bitmap[i] = 1;

    // 8 邻域连通域
    std::vector<int> labels(N, -1);
    std::vector<std::vector<int>> regions;
    auto idx = [W](int y, int x) { return y * W + x; };
    std::vector<int> stk;
    stk.reserve(1024);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const int c = idx(y, x);
            if (!bitmap[c] || labels[c] >= 0) continue;
            std::vector<int> comp;
            stk.clear();
            stk.push_back(c);
            labels[c] = static_cast<int>(regions.size());
            while (!stk.empty()) {
                const int p = stk.back();
                stk.pop_back();
                comp.push_back(p);
                const int py = p / W, px = p % W;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dy == 0 && dx == 0) continue;
                        const int ny = py + dy, nx = px + dx;
                        if (ny < 0 || ny >= H || nx < 0 || nx >= W) continue;
                        const int q = idx(ny, nx);
                        if (bitmap[q] && labels[q] < 0) {
                            labels[q] = labels[c];
                            stk.push_back(q);
                        }
                    }
                }
            }
            regions.push_back(std::move(comp));
        }
    }

    // prob 坐标 → det 输入坐标：按 prob 与 det 输入的实际尺寸比缩放
    // （标准 PP-OCR 导出为 ×4，部分版本输出全分辨率则为 ×1，此处自适应）。
    const float mapScaleX = W > 0 ? static_cast<float>(detW) / W : 1.0f;
    const float mapScaleY = H > 0 ? static_cast<float>(detH) / H : 1.0f;
    // det 输入坐标 → 原图坐标
    const float sx = detW > 0 ? static_cast<float>(origW) / detW : 1.0f;
    const float sy = detH > 0 ? static_cast<float>(origH) / detH : 1.0f;

    for (auto& comp : regions) {
        if (comp.empty()) continue;
        double sum = 0.0;
        int minx = W, miny = H, maxx = -1, maxy = -1;
        for (int p : comp) {
            sum += prob[p];
            const int x = p % W, y = p / W;
            if (x < minx) minx = x;
            if (y < miny) miny = y;
            if (x > maxx) maxx = x;
            if (y > maxy) maxy = y;
        }
        const float avg = static_cast<float>(sum / comp.size());
        if (avg < boxThresh) continue;

        // prob 坐标 → det 输入坐标
        float x0 = minx * mapScaleX, y0 = miny * mapScaleY;
        float x1 = (maxx + 1) * mapScaleX, y1 = (maxy + 1) * mapScaleY;
        const float bw = x1 - x0, bh = y1 - y0;
        if (bw < 1.0f || bh < 1.0f) continue;
        const float area = bw * bh;
        const float peri = 2.0f * (bw + bh);
        const float D = (peri > 0.0f) ? area * unclipRatio / peri : 0.0f;
        x0 -= D; y0 -= D; x1 += D; y1 += D;

        int rx0 = qBound(0, static_cast<int>(x0 * sx), origW - 1);
        int ry0 = qBound(0, static_cast<int>(y0 * sy), origH - 1);
        int rx1 = qBound(0, static_cast<int>(x1 * sx), origW - 1);
        int ry1 = qBound(0, static_cast<int>(y1 * sy), origH - 1);
        if (rx1 - rx0 < 4 || ry1 - ry0 < 4) continue;
        out.push_back({ QRect(rx0, ry0, rx1 - rx0, ry1 - ry0), avg });
    }

    // 同行合并：垂直重叠超过较小高度 40% 视为同一行。
    // 不再按水平间隙拆开：拆开的零碎小框识别率差、甚至被丢弃，导致那部分文字
    // 既识别不到也选不中；框内空白改由 segments（墨水分段）在贴图高亮时跳过。
    std::vector<RapidOcrProvider::DetBox> merged;
    for (auto& b : out) {
        bool placed = false;
        for (auto& m : merged) {
            const int yOverlap = qMin(m.box.bottom(), b.box.bottom()) - qMax(m.box.top(), b.box.top());
            const int minH = qMin(m.box.height(), b.box.height());
            if (minH > 0 && yOverlap > minH * 0.4) {
                m.box = m.box.united(b.box);
                m.score = (m.score + b.score) * 0.5f;
                placed = true;
                break;
            }
        }
        if (!placed) merged.push_back(b);
    }
    out = std::move(merged);

    // 按阅读顺序：从上到下，同行从左到右
    std::sort(out.begin(), out.end(), [](const RapidOcrProvider::DetBox& a, const RapidOcrProvider::DetBox& b) {
        const int ca = a.box.center().y(), cb = b.box.center().y();
        if (ca != cb) return ca < cb;
        return a.box.x() < b.box.x();
    });
}

namespace {

// PP-OCRv4 标准归一化：(x/255 - mean) / std（ImageNet），RGB，NCHW 布局。
std::vector<float> toNchw(const QImage& rgb, int h, int w)
{
    static const float mean[3] = { 0.485f, 0.456f, 0.406f };
    static const float stdv[3] = { 0.229f, 0.224f, 0.225f };
    std::vector<float> data(static_cast<size_t>(3) * h * w);
    for (int y = 0; y < h; ++y) {
        const uchar* line = rgb.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const uchar* p = line + x * 3;
            for (int c = 0; c < 3; ++c)
                data[c * h * w + y * w + x] = (p[c] / 255.0f - mean[c]) / stdv[c];
        }
    }
    return data;
}

// 裁剪图墨水分​析结果：bounds 是文字外接矩形，runs 是若干段连续文字（词）的矩形。
struct InkAnalysis
{
    QRect bounds;
    QVector<QRect> runs;
};

// 分析裁剪图中的文字范围：去掉 det 外扩出来的空白，并把大间隙拆成多段，
// 这样贴图选中文字时只高亮真实文字，跳过字段中间的空白。
// 背景色取四条边像素的众数，与背景差异明显的像素视为墨水。
InkAnalysis analyzeInk(const QImage& img)
{
    InkAnalysis result;
    if (img.isNull() || img.width() < 3 || img.height() < 3)
        return result;
    const QImage s = img.convertToFormat(QImage::Format_RGB888);
    const int w = s.width(), h = s.height();

    int counts[16][16][16] = {};
    auto accumulate = [&](int x, int y) {
        const QRgb p = s.pixel(x, y);
        ++counts[qRed(p) >> 4][qGreen(p) >> 4][qBlue(p) >> 4];
    };
    for (int x = 0; x < w; ++x) { accumulate(x, 0); accumulate(x, h - 1); }
    for (int y = 0; y < h; ++y) { accumulate(0, y); accumulate(w - 1, y); }
    int br = 0, bg = 0, bb = 0, best = -1;
    for (int r = 0; r < 16; ++r) {
        for (int g = 0; g < 16; ++g) {
            for (int b = 0; b < 16; ++b) {
                if (counts[r][g][b] > best) {
                    best = counts[r][g][b];
                    br = r; bg = g; bb = b;
                }
            }
        }
    }
    const int bgR = (br << 4) | 8, bgG = (bg << 4) | 8, bgB = (bb << 4) | 8;

    std::vector<uint8_t> mask(static_cast<size_t>(w) * h, 0);
    int minx = w, miny = h, maxx = -1, maxy = -1, ink = 0;
    for (int y = 0; y < h; ++y) {
        const uchar* line = s.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const int dr = static_cast<int>(line[x * 3]) - bgR;
            const int dg = static_cast<int>(line[x * 3 + 1]) - bgG;
            const int db = static_cast<int>(line[x * 3 + 2]) - bgB;
            if (dr * dr + dg * dg + db * db < 3600) continue; // 与背景接近 → 空白
            mask[static_cast<size_t>(y) * w + x] = 1;
            ++ink;
            if (x < minx) minx = x;
            if (x > maxx) maxx = x;
            if (y < miny) miny = y;
            if (y > maxy) maxy = y;
        }
    }
    if (ink < 8 || maxx < minx || maxy < miny)
        return result;

    result.bounds = QRect(minx, miny, maxx - minx + 1, maxy - miny + 1);
    const int lineH = result.bounds.height();
    // 允许的最大段内间隙：笔画/字间小空隙不断开，词间空白则拆段。
    const int splitGap = qMax(3, qRound(lineH * 0.45));

    int runStart = -1;
    for (int x = minx; x <= maxx + 1; ++x) {
        bool hasInk = false;
        if (x <= maxx) {
            for (int y = miny; y <= maxy; ++y) {
                if (mask[static_cast<size_t>(y) * w + x]) { hasInk = true; break; }
            }
        }
        if (hasInk) {
            if (runStart < 0)
                runStart = x;
        } else if (runStart >= 0) {
            if (x - 1 >= runStart)
                result.runs.append(QRect(runStart, miny, x - runStart, lineH));
            runStart = -1;
        }
    }

    // 合并过窄的间隙，避免把单个字的笔画拆成多段。
    if (result.runs.size() > 1) {
        QVector<QRect> mergedRuns;
        for (const QRect& r : result.runs) {
            if (!mergedRuns.isEmpty()
                && r.left() - mergedRuns.last().right() <= splitGap) {
                mergedRuns.last() = mergedRuns.last().united(r);
            } else {
                mergedRuns.append(r);
            }
        }
        result.runs = mergedRuns;
    }
    return result;
}

} // namespace

RapidOcrProvider::RapidOcrProvider() = default;

RapidOcrProvider::~RapidOcrProvider()
{
    QMutexLocker probe(&m_probeMutex);
    teardown();
}

bool RapidOcrProvider::isAvailable() const
{
    ensureProbe();
    return m_available;
}

QString RapidOcrProvider::unavailableReason() const
{
    ensureProbe();
    return m_available ? QString() : m_reason;
}

void RapidOcrProvider::teardown()
{
    if (m_api) {
        if (m_detSession) { m_api->ReleaseSession(m_detSession); m_detSession = nullptr; }
        if (m_clsSession) { m_api->ReleaseSession(m_clsSession); m_clsSession = nullptr; }
        if (m_recSession) { m_api->ReleaseSession(m_recSession); m_recSession = nullptr; }
        if (m_cpuInfo) { m_api->ReleaseMemoryInfo(m_cpuInfo); m_cpuInfo = nullptr; }
        if (m_env) { m_api->ReleaseEnv(m_env); m_env = nullptr; }
        m_allocator = nullptr; // 默认分配器单例，不释放
    }
    if (m_dll) {
        FreeLibrary(reinterpret_cast<HMODULE>(m_dll));
        m_dll = nullptr;
    }
    m_api = nullptr;
    m_detInNames.clear(); m_detOutNames.clear();
    m_clsInNames.clear(); m_clsOutNames.clear();
    m_recInNames.clear(); m_recOutNames.clear();
    m_dict.clear();
}

bool RapidOcrProvider::loadRuntime()
{
    for (const auto& dir : dllSearchDirs()) {
        const QString dep = QDir(dir).absoluteFilePath("onnxruntime_providers_shared.dll");
        if (QFile::exists(dep))
            LoadLibraryW(reinterpret_cast<LPCWSTR>(dep.utf16()));
        const QString path = QDir(dir).absoluteFilePath("onnxruntime.dll");
        if (!QFile::exists(path)) continue;
        HMODULE h = LoadLibraryW(reinterpret_cast<LPCWSTR>(path.utf16()));
        if (!h) continue;
        using GetApiBaseFn = const OrtApiBase* (*)();
        auto fn = reinterpret_cast<GetApiBaseFn>(GetProcAddress(h, "OrtGetApiBase"));
        if (!fn) { FreeLibrary(h); continue; }
        const OrtApiBase* base = fn();
        if (!base) { FreeLibrary(h); continue; }
        const OrtApi* api = base->GetApi(ORT_API_VERSION);
        if (!api) { FreeLibrary(h); continue; }
        m_dll = h;
        m_api = api;
        return true;
    }
    return false;
}

bool RapidOcrProvider::loadModel(const QString& /*dir*/, const QString& file, OrtSession*& out,
                                 std::vector<std::string>& inNames, std::vector<std::string>& outNames,
                                 const char* tag)
{
    const QString path = findModelFile(file);
    if (path.isEmpty()) {
        m_reason = QStringLiteral("找不到模型文件: %1").arg(file);
        return false;
    }
    OrtSessionOptions* opts = nullptr;
    if (!checkOrt(m_api, m_api->CreateSessionOptions(&opts), "CreateSessionOptions", m_reason))
        return false;
    m_api->SetIntraOpNumThreads(opts, 2);
    m_api->SetSessionGraphOptimizationLevel(opts, ORT_ENABLE_ALL);
    const std::wstring wpath = path.toStdWString();
    if (!checkOrt(m_api, m_api->CreateSession(m_env, wpath.c_str(), opts, &out), tag, m_reason)) {
        m_api->ReleaseSessionOptions(opts);
        return false;
    }
    m_api->ReleaseSessionOptions(opts);

    size_t ic = 0, oc = 0;
    if (!checkOrt(m_api, m_api->SessionGetInputCount(out, &ic), "input count", m_reason)) return false;
    if (!checkOrt(m_api, m_api->SessionGetOutputCount(out, &oc), "output count", m_reason)) return false;
    for (size_t i = 0; i < ic; ++i) {
        char* n = nullptr;
        if (!checkOrt(m_api, m_api->SessionGetInputName(out, i, m_allocator, &n), "input name", m_reason))
            return false;
        inNames.emplace_back(n);
        m_api->AllocatorFree(m_allocator, n);
    }
    for (size_t i = 0; i < oc; ++i) {
        char* n = nullptr;
        if (!checkOrt(m_api, m_api->SessionGetOutputName(out, i, m_allocator, &n), "output name", m_reason))
            return false;
        outNames.emplace_back(n);
        m_api->AllocatorFree(m_allocator, n);
    }
    return true;
}

bool RapidOcrProvider::loadDict()
{
    OrtModelMetadata* meta = nullptr;
    if (!checkOrt(m_api, m_api->SessionGetModelMetadata(m_recSession, &meta), "model metadata", m_reason))
        return false;
    char* val = nullptr;
    if (!checkOrt(m_api, m_api->ModelMetadataLookupCustomMetadataMap(meta, m_allocator, "character", &val),
                  "metadata character", m_reason)) {
        m_api->ReleaseModelMetadata(meta);
        return false;
    }
    m_api->ReleaseModelMetadata(meta);
    if (!val) {
        m_reason = QStringLiteral("rec 模型缺少 character 字典元数据");
        return false;
    }
    const QString chars = QString::fromUtf8(val);
    m_api->AllocatorFree(m_allocator, val);

    m_dict.clear();
    m_dict.append(QString()); // CTC blank (index 0)
    // "character" 元数据是换行符分隔的字符列表（首字符为单引号），按行拆分。
    const QStringList parts = chars.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& p : parts)
        m_dict.append(p);
    m_dict.append(QStringLiteral(" ")); // 末尾空格
    if (m_dict.size() < 10) {
        m_reason = QStringLiteral("字典过小(%1)，可能解析失败").arg(m_dict.size());
        return false;
    }
    return true;
}

void RapidOcrProvider::ensureProbe() const
{
    QMutexLocker locker(&m_probeMutex);
    if (m_probed) return;
    m_probed = true;
    auto* self = const_cast<RapidOcrProvider*>(this);

    if (!self->loadRuntime()) {
        m_reason = QStringLiteral("未找到 onnxruntime.dll（查找: exe同级 / ocr/onnxruntime / ../ocr/onnxruntime）");
        return;
    }
    if (!checkOrt(self->m_api, self->m_api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "mypin", &self->m_env),
                  "CreateEnv", m_reason)) { self->teardown(); return; }
    if (!checkOrt(self->m_api, self->m_api->GetAllocatorWithDefaultOptions(&self->m_allocator),
                  "GetAllocatorWithDefaultOptions", m_reason)) { self->teardown(); return; }
    if (!checkOrt(self->m_api, self->m_api->CreateCpuMemoryInfo(OrtDeviceAllocator, OrtMemTypeDefault, &self->m_cpuInfo),
                  "CreateCpuMemoryInfo", m_reason)) { self->teardown(); return; }

    if (!self->loadModel(QString(), "ch_PP-OCRv4_det_infer.onnx", self->m_detSession,
                         self->m_detInNames, self->m_detOutNames, "det session")) { self->teardown(); return; }
    if (!self->loadModel(QString(), "ch_ppocr_mobile_v2.0_cls_infer.onnx", self->m_clsSession,
                         self->m_clsInNames, self->m_clsOutNames, "cls session")) { self->teardown(); return; }
    if (!self->loadModel(QString(), "ch_PP-OCRv4_rec_infer.onnx", self->m_recSession,
                         self->m_recInNames, self->m_recOutNames, "rec session")) { self->teardown(); return; }

    if (!self->loadDict()) { self->teardown(); return; }

    m_available = true;
    Logger::info(QStringLiteral("RapidOcrProvider ready (dict=%1, det in=%2 out=%3)")
                     .arg(m_dict.size()).arg(self->m_detInNames.size()).arg(self->m_detOutNames.size()));
}

OcrResult RapidOcrProvider::recognize(const QImage& image, const QString& /*language*/)
{
    ensureProbe();
    OcrResult r;
    r.provider = id();
    if (!m_available) {
        r.error = m_reason;
        return r;
    }
    QMutexLocker locker(&m_runMutex);
    const QImage img = image.convertToFormat(QImage::Format_RGB888);

    std::vector<DetBox> boxes;
    QString err;
    if (!runDetect(img, boxes, err)) {
        r.error = err;
        Logger::warn(QStringLiteral("RapidOCR detect failed: %1").arg(err));
        return r;
    }
    if (boxes.empty()) {
        r.success = true;
        return r;
    }
    if (!runRecognize(img, boxes, r, err)) {
        r.error = err;
        Logger::warn(QStringLiteral("RapidOCR recognize failed: %1").arg(err));
        return r;
    }
    r.success = true;
    return r;
}

bool RapidOcrProvider::runDetect(const QImage& img, std::vector<DetBox>& outBoxes, QString& err)
{
    // det 输入最长边上限。PP-OCR 常用 960，但高分屏截图缩到 960 后小字会丢失，
    // 这里放宽到 1536 以提高小字召回（模型为全卷积，可接受更大输入）。
    const int limit = 1536;
    const int w = img.width(), h = img.height();
    float scale = 1.0f;
    const int maxSide = qMax(w, h);
    if (maxSide > limit) scale = static_cast<float>(limit) / maxSide;
    int rw = qMax(32, ((static_cast<int>(w * scale) + 31) / 32) * 32);
    int rh = qMax(32, ((static_cast<int>(h * scale) + 31) / 32) * 32);
    const QImage resized = img.scaled(rw, rh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    auto data = toNchw(resized, rh, rw);
    int64_t shape[] = { 1, 3, rh, rw };
    OrtValue* inVal = nullptr;
    if (!checkOrt(m_api, m_api->CreateTensorWithDataAsOrtValue(
                      m_cpuInfo, data.data(), data.size() * sizeof(float), shape, 4,
                      ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inVal), "det input tensor", err))
        return false;

    std::vector<const char*> inC(m_detInNames.size()), outC(m_detOutNames.size());
    for (size_t i = 0; i < m_detInNames.size(); ++i) inC[i] = m_detInNames[i].c_str();
    for (size_t i = 0; i < m_detOutNames.size(); ++i) outC[i] = m_detOutNames[i].c_str();
    std::vector<OrtValue*> outVals(m_detOutNames.size(), nullptr);

    if (!checkOrt(m_api, m_api->Run(m_detSession, nullptr, inC.data(), &inVal, 1,
                                    outC.data(), outC.size(), outVals.data()), "det run", err)) {
        m_api->ReleaseValue(inVal);
        return false;
    }
    m_api->ReleaseValue(inVal);

    OrtValue* out = outVals.empty() ? nullptr : outVals[0];
    if (!out) {
        err = QStringLiteral("det 无输出");
        return false;
    }
    void* raw = nullptr;
    if (!checkOrt(m_api, m_api->GetTensorMutableData(out, &raw), "det output data", err)) {
        for (auto* v : outVals) if (v) m_api->ReleaseValue(v);
        return false;
    }
    const float* prob = static_cast<const float*>(raw);

    OrtTensorTypeAndShapeInfo* info = nullptr;
    int pH = 1, pW = 1;
    if (checkOrt(m_api, m_api->GetTensorTypeAndShape(out, &info), "det shape", err)) {
        size_t dn = 0;
        m_api->GetDimensionsCount(info, &dn);
        std::vector<int64_t> dims(dn);
        m_api->GetDimensions(info, dims.data(), dn);
        if (dn >= 2) { pH = static_cast<int>(dims[dn - 2]); pW = static_cast<int>(dims[dn - 1]); }
        m_api->ReleaseTensorTypeAndShapeInfo(info);
    }

    dbPostprocess(prob, pH, pW, rw, rh, img.width(), img.height(), outBoxes);

    for (auto* v : outVals) if (v) m_api->ReleaseValue(v);
    return true;
}

int RapidOcrProvider::runCls(const QImage& line, QString& err)
{
    const int h = 48, w = 192;
    const QImage resized = line.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                               .convertToFormat(QImage::Format_RGB888);
    auto data = toNchw(resized, h, w);
    int64_t shape[] = { 1, 3, h, w };
    OrtValue* inVal = nullptr;
    if (!checkOrt(m_api, m_api->CreateTensorWithDataAsOrtValue(
                      m_cpuInfo, data.data(), data.size() * sizeof(float), shape, 4,
                      ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inVal), "cls input tensor", err))
        return 0;

    std::vector<const char*> inC(m_clsInNames.size()), outC(m_clsOutNames.size());
    for (size_t i = 0; i < m_clsInNames.size(); ++i) inC[i] = m_clsInNames[i].c_str();
    for (size_t i = 0; i < m_clsOutNames.size(); ++i) outC[i] = m_clsOutNames[i].c_str();
    std::vector<OrtValue*> outVals(m_clsOutNames.size(), nullptr);

    int dir = 0;
    if (checkOrt(m_api, m_api->Run(m_clsSession, nullptr, inC.data(), &inVal, 1,
                                   outC.data(), outC.size(), outVals.data()), "cls run", err)) {
        if (outVals[0]) {
            void* raw = nullptr;
            if (checkOrt(m_api, m_api->GetTensorMutableData(outVals[0], &raw), "cls output", err)) {
                const float* p = static_cast<const float*>(raw);
                dir = (p[1] > p[0]) ? 1 : 0;
            }
        }
    }
    m_api->ReleaseValue(inVal);
    for (auto* v : outVals) if (v) m_api->ReleaseValue(v);
    return dir;
}

QString RapidOcrProvider::runRecOne(const QImage& line, QString& err)
{
    const int h = 48;
    int w = static_cast<int>(std::round(static_cast<double>(line.width()) / line.height() * h));
    w = qBound(320, w, 2400);
    w = (w / 4) * 4;
    if (w < 320) w = 320;

    const QImage resized = line.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                               .convertToFormat(QImage::Format_RGB888);
    auto data = toNchw(resized, h, w);
    int64_t shape[] = { 1, 3, h, w };
    OrtValue* inVal = nullptr;
    if (!checkOrt(m_api, m_api->CreateTensorWithDataAsOrtValue(
                      m_cpuInfo, data.data(), data.size() * sizeof(float), shape, 4,
                      ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inVal), "rec input tensor", err))
        return QString();

    std::vector<const char*> inC(m_recInNames.size()), outC(m_recOutNames.size());
    for (size_t i = 0; i < m_recInNames.size(); ++i) inC[i] = m_recInNames[i].c_str();
    for (size_t i = 0; i < m_recOutNames.size(); ++i) outC[i] = m_recOutNames[i].c_str();
    std::vector<OrtValue*> outVals(m_recOutNames.size(), nullptr);

    QString text;
    if (checkOrt(m_api, m_api->Run(m_recSession, nullptr, inC.data(), &inVal, 1,
                                   outC.data(), outC.size(), outVals.data()), "rec run", err)) {
        OrtValue* out = outVals.empty() ? nullptr : outVals[0];
        if (out) {
            void* raw = nullptr;
            if (checkOrt(m_api, m_api->GetTensorMutableData(out, &raw), "rec output", err)) {
                const float* logits = static_cast<const float*>(raw);
                OrtTensorTypeAndShapeInfo* info = nullptr;
                if (checkOrt(m_api, m_api->GetTensorTypeAndShape(out, &info), "rec shape", err)) {
                    size_t dn = 0;
                    m_api->GetDimensionsCount(info, &dn);
                    std::vector<int64_t> dims(dn);
                    m_api->GetDimensions(info, dims.data(), dn);
                    m_api->ReleaseTensorTypeAndShapeInfo(info);
                    const int T = (dims.size() >= 2) ? static_cast<int>(dims[1]) : 0;
                    const int C = (dims.size() >= 3) ? static_cast<int>(dims[2]) : m_dict.size();
                    const int dictSize = m_dict.size();
                    int last = -1;
                    for (int t = 0; t < T; ++t) {
                        const float* row = logits + static_cast<size_t>(t) * C;
                        int best = 0;
                        float bv = row[0];
                        for (int c = 1; c < C; ++c) {
                            if (row[c] > bv) { bv = row[c]; best = c; }
                        }
                        if (best >= dictSize) continue;
                        if (best != 0 && best != last)
                            text += m_dict[best];
                        last = best;
                    }
                }
            }
        }
    }
    m_api->ReleaseValue(inVal);
    for (auto* v : outVals) if (v) m_api->ReleaseValue(v);
    return text;
}

bool RapidOcrProvider::runRecognize(const QImage& img, const std::vector<DetBox>& boxes,
                                    OcrResult& result, QString& err)
{
    QStringList lines;
    for (const auto& b : boxes) {
        QRect r = b.box.intersected(QRect(0, 0, img.width(), img.height()));
        if (r.width() < 4 || r.height() < 4) continue;
        // 识别仍用 det 原始裁剪图（保留边距，识别更准）；返回的 bbox / 分段
        // 则收紧到真实文字范围，贴图选中时不会把四周和中间的空白一起高亮。
        const QImage crop = img.copy(r);
        const InkAnalysis ink = analyzeInk(crop);
        QRect boxRect = r;
        QVector<QRect> segments;
        if (!ink.bounds.isEmpty()) {
            boxRect = QRect(r.x() + ink.bounds.x(), r.y() + ink.bounds.y(),
                            ink.bounds.width(), ink.bounds.height());
            for (const QRect& run : ink.runs) {
                segments.append(QRect(r.x() + run.x(), r.y() + run.y(),
                                      run.width(), run.height()));
            }
        }

        QImage line = crop;
        if (!m_clsInNames.empty()) {
            if (runCls(line, err) == 1)
                line = line.transformed(QTransform().rotate(180));
        }
        const QString text = runRecOne(line, err);
        if (text.trimmed().isEmpty()) continue;
        lines.append(text);
        OcrWord w;
        w.text = text;
        w.boundingBox = boxRect;
        w.segments = segments;
        result.words.append(w);
    }
    result.text = lines.join('\n');
    return true;
}

} // namespace mypin
