#include "services/ocr_rapid_provider.h"

#include "infra/logger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QPainter>
#include <QTransform>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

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

// 透明截图铺白底：否则 alpha 被丢弃后透明区域会变成黑色，识别率大幅下降。
// ★ 必须保留 devicePixelRatio：image.size() 是逻辑尺寸，若按它建新图而不设
// DPR，整幅图会被缩小 dpr 倍，检出的框坐标随之缩小，回传给贴图后会整体
// 向左上偏移（HiDPI 下明显错位）。
QImage flattenImage(const QImage& image)
{
    if (!image.hasAlphaChannel())
        return image;
    const qreal dpr = image.devicePixelRatio() > 0 ? image.devicePixelRatio() : 1.0;
    QImage flattened(image.size(), QImage::Format_RGB32);
    flattened.setDevicePixelRatio(dpr);
    flattened.fill(Qt::white);
    QPainter painter(&flattened);
    painter.drawImage(0, 0, image);
    painter.end();
    return flattened;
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

// 判断两个文字框是否属于同一行文字（或同一文字块的重复检出）。
// 只按“高度接近 + 垂直中心对齐”合并，避免把字号差异大的文字
// 或上下相邻的两行并成一个大框，导致识别时整块被压缩而漏字。
bool boxesShouldMerge(const QRect& a, const QRect& b)
{
    const int minH = qMin(a.height(), b.height());
    const int maxH = qMax(a.height(), b.height());
    if (minH <= 0)
        return false;

    // 一个框基本被另一个框包住：同一文字块在不同尺度/分块下的重复检出。
    const QRect inter = a.intersected(b);
    const qreal interArea = qreal(inter.width()) * qreal(inter.height());
    const qreal minArea = qMin(qreal(a.width()) * a.height(),
                               qreal(b.width()) * b.height());
    if (minArea > 0.0 && interArea / minArea > 0.7)
        return true;

    // 字号差异过大不合并，分别送入识别，各自按自身高度归一化。
    if (qreal(maxH) / qreal(minH) > 1.8)
        return false;

    const qreal centerDelta = qAbs(qreal(a.center().y()) - qreal(b.center().y()));
    return centerDelta <= qMax<qreal>(4.0, maxH * 0.35);
}

} // namespace

void RapidOcrProvider::mergeBoxes(std::vector<DetBox>& boxes)  // static：不依赖成员状态
{
    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 0; i < static_cast<int>(boxes.size()) && !changed; ++i) {
            for (int j = i + 1; j < static_cast<int>(boxes.size()); ++j) {
                if (!boxesShouldMerge(boxes[i].box, boxes[j].box))
                    continue;
                boxes[i].box = boxes[i].box.united(boxes[j].box);
                boxes[i].score = qMax(boxes[i].score, boxes[j].score);
                boxes.erase(boxes.begin() + j);
                changed = true;
                break;
            }
        }
    }
}

// DB 后处理：从概率图得到文本框（原图坐标）。
// prob 布局 [H, W]，可能是 1/4 分辨率或全分辨率，按实际尺寸比映射回原图。
void RapidOcrProvider::dbPostprocess(const float* prob, int H, int W, int detW, int detH,
                                     int origW, int origH, std::vector<DetBox>& out)
{
    Q_UNUSED(detW)
    Q_UNUSED(detH)
    const float thresh = 0.3f;
    const float boxThresh = 0.5f;
    const int N = H * W;
    if (N <= 0 || origW <= 0 || origH <= 0)
        return;

    const qreal scaleX = static_cast<qreal>(origW) / W;
    const qreal scaleY = static_cast<qreal>(origH) / H;

    std::vector<uint8_t> visited(N, 0);
    std::vector<int> stack;
    stack.reserve(1024);

    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const int start = y * W + x;
            if (visited[start] || prob[start] < thresh)
                continue;

            stack.clear();
            stack.push_back(start);
            visited[start] = 1;

            int minX = x, maxX = x, minY = y, maxY = y;
            double sum = 0.0;
            int count = 0;

            while (!stack.empty()) {
                const int current = stack.back();
                stack.pop_back();
                const int cx = current % W;
                const int cy = current / W;
                sum += prob[current];
                ++count;
                minX = qMin(minX, cx);
                maxX = qMax(maxX, cx);
                minY = qMin(minY, cy);
                maxY = qMax(maxY, cy);

                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0)
                            continue;
                        const int nx = cx + dx;
                        const int ny = cy + dy;
                        if (nx < 0 || ny < 0 || nx >= W || ny >= H)
                            continue;
                        const int next = ny * W + nx;
                        if (!visited[next] && prob[next] >= thresh) {
                            visited[next] = 1;
                            stack.push_back(next);
                        }
                    }
                }
            }

            if (count < 4)
                continue;
            const float score = static_cast<float>(sum / count);
            if (score < boxThresh)
                continue;

            // 与参考实现一致：按连通域尺寸外扩，纵向多留一些边距，
            // 让同一行被拆开的字符/词块在后续合并时能连成整行。
            QRect box(minX, minY, maxX - minX + 1, maxY - minY + 1);
            // 横向多留一点边距，避免行首/行尾的暗色字符（如深灰的 "c"）
            // 因检测概率偏低落在连通域之外，导致只识别到后面的 "d"。
            const int padX = qBound(8, box.width() / 3, 48);
            const int padY = qMax(3, box.height() / 2);
            box.adjust(-padX, -padY, padX, padY);

            QRect mapped(qRound(box.x() * scaleX), qRound(box.y() * scaleY),
                         qRound(box.width() * scaleX), qRound(box.height() * scaleY));
            mapped = mapped.intersected(QRect(0, 0, origW, origH));
            if (mapped.width() < 2 || mapped.height() < 2)
                continue;

            out.push_back({ mapped, score });
        }
    }

    std::sort(out.begin(), out.end(), [](const DetBox& a, const DetBox& b) {
        if (a.box.top() != b.box.top())
            return a.box.top() < b.box.top();
        return a.box.left() < b.box.left();
    });

    // 同一行文字块合并，避免长 URL/命令被空格拆成多段后识别不完整；
    // 字号差异过大的块保持分离，交给识别阶段各自归一化。
    mergeBoxes(out);

    std::sort(out.begin(), out.end(), [](const DetBox& a, const DetBox& b) {
        if (a.box.top() != b.box.top())
            return a.box.top() < b.box.top();
        return a.box.left() < b.box.left();
    });
}

namespace {

// PP-OCRv4 标准归一化：(x/255 - 0.5) / 0.5，RGB，NCHW 布局。
std::vector<float> toNchw(const QImage& image, int h, int w)
{
    // 注意：QImage::scaled(SmoothTransformation) 可能把 RGB888 转成 RGB32，
    // 这里必须重新统一为 RGB888，否则按 3 字节步长读取 4 字节像素会错位，
    // 导致检测输入整体损坏、大量文字漏检。
    const QImage rgb = image.convertToFormat(QImage::Format_RGB888);
    std::vector<float> data(static_cast<size_t>(3) * h * w);
    for (int y = 0; y < h; ++y) {
        const uchar* line = rgb.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const uchar* p = line + x * 3;
            for (int c = 0; c < 3; ++c)
                data[c * h * w + y * w + x] = (p[c] / 255.0f - 0.5f) / 0.5f;
        }
    }
    return data;
}

// 裁剪图墨水分​析结果：bounds 是文字外接矩形，runs 是若干段连续文字（词）的矩形，
// spaceGaps 是宽度足以判定为空格的空白列区间（裁剪图坐标），mask 为墨水掩码。
struct InkAnalysis
{
    QRect bounds;
    QVector<QRect> runs;
    QVector<QPair<int, int>> spaceGaps;
    std::vector<uint8_t> mask;
    int maskWidth = 0;
    int maskHeight = 0;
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
            // 阈值不能太高：终端里命令/提示符常用暗灰色，与深色背景的
            // 色差较小（如 #303030 vs #1E1E1E）。阈值过大会把这类文字
            // 当成背景，导致文字能识别却无法被选中。
            if (dr * dr + dg * dg + db * db < 900) continue; // 与背景接近 → 空白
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

    // 收集所有内部空白列区间（含字内笔画间隙），供识别后按宽度分布
    // 区分“字内间隙”和“词间空格”，补回被 rec 模型丢弃的空格。
    int gapStart = -1;
    for (int x = minx; x <= maxx; ++x) {
        bool hasInk = false;
        for (int y = miny; y <= maxy; ++y) {
            if (mask[static_cast<size_t>(y) * w + x]) { hasInk = true; break; }
        }
        if (!hasInk) {
            if (gapStart < 0)
                gapStart = x;
        } else if (gapStart >= 0) {
            result.spaceGaps.append(qMakePair(gapStart, x - 1));
            gapStart = -1;
        }
    }

    result.mask = std::move(mask);
    result.maskWidth = w;
    result.maskHeight = h;
    return result;
}

// 用墨水掩码生成黑字白底图，供彩色/低对比度文字在识别失败时重试。
QImage binarizeFromMask(const InkAnalysis& ink)
{
    if (ink.mask.empty() || ink.maskWidth <= 0 || ink.maskHeight <= 0)
        return QImage();
    QImage out(ink.maskWidth, ink.maskHeight, QImage::Format_RGB888);
    for (int y = 0; y < ink.maskHeight; ++y) {
        uchar* line = out.scanLine(y);
        for (int x = 0; x < ink.maskWidth; ++x) {
            const uchar v = ink.mask[static_cast<size_t>(y) * ink.maskWidth + x] ? 0 : 255;
            line[x * 3] = v;
            line[x * 3 + 1] = v;
            line[x * 3 + 2] = v;
        }
    }
    return out;
}

// 这些标点前不应有空格（- + = _ 例外，如 "init -b"、"a + b"）。
bool isNoSpaceBefore(QChar c)
{
    static const QString punct = QStringLiteral(
        ":;,.!?/\\()[]{}<>\"'：，。、；！？（）《》");
    return punct.contains(c);
}

// 中文标点后不需要空格（与英文逗号/句号不同）。
bool isCjkPunctuation(QChar c)
{
    static const QString punct = QStringLiteral("：，。、；！？（）《》");
    return punct.contains(c);
}

// URL/路径内部不应插入空格。
bool isTightPunctuation(QChar c)
{
    static const QString punct = QStringLiteral(
        ":;,.!?/\\-_=+()[]{}<>\"'：，。、；！？（）《》");
    return punct.contains(c);
}

// 依据空白列区间和识别字符的横向位置补回空格。
// charX 为每个识别字符在裁剪图中的相对横坐标（0~1）。
QString restoreSpaces(const QString& text, const QVector<qreal>& charX,
                      const InkAnalysis& ink, int cropWidth)
{
    if (text.isEmpty() || cropWidth <= 0 || charX.size() != text.size())
        return text;
    if (ink.spaceGaps.isEmpty())
        return text;

    // 字内笔画间隙通常只有 1~3px，词间空格明显更宽。用空白宽度中位数
    // 的倍数作为阈值，避免把字内间隙误判成空格。
    QVector<int> widths;
    widths.reserve(ink.spaceGaps.size());
    for (const auto& gap : ink.spaceGaps)
        widths.append(gap.second - gap.first + 1);
    std::sort(widths.begin(), widths.end());
    const int median = widths.at(widths.size() / 2);
    const int threshold = qMax(4, qRound(median * 2.5));

    QVector<int> insertAt;
    for (const auto& gap : ink.spaceGaps) {
        if (gap.second - gap.first + 1 < threshold)
            continue;
        const qreal center = (gap.first + gap.second) * 0.5 / cropWidth;
        int index = 0;
        while (index < charX.size() && charX[index] < center)
            ++index;
        if (index <= 0 || index >= text.size())
            continue;
        const QChar before = text.at(index - 1);
        const QChar after = text.at(index);
        if (before == QLatin1Char(' ') || after == QLatin1Char(' '))
            continue;
        if (isNoSpaceBefore(after) || isCjkPunctuation(before))
            continue;
        // URL/路径内部不在标点旁插空格，避免把 https://a.com 拆开。
        if (text.contains(QStringLiteral("://")) && isTightPunctuation(before))
            continue;
        insertAt.append(index);
    }
    std::sort(insertAt.begin(), insertAt.end());
    insertAt.erase(std::unique(insertAt.begin(), insertAt.end()), insertAt.end());
    QString result = text;
    for (int i = insertAt.size() - 1; i >= 0; --i)
        result.insert(insertAt[i], QLatin1Char(' '));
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
    const QImage img = flattenImage(image).convertToFormat(QImage::Format_RGB888);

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

bool RapidOcrProvider::detectScaled(const QImage& img, double scale, int maxSide,
                                    std::vector<DetBox>& outBoxes, QString& err)
{
    // det 输入尺寸：最长边限制 maxSide，避免大图过度缩小丢失小字；短边不足 736
    // 时放大，否则小截图/小字在检测阶段直接漏掉（与参考实现一致）。
    const int w = img.width(), h = img.height();
    if (w <= 0 || h <= 0) {
        err = QStringLiteral("图像尺寸无效");
        return false;
    }
    QImage detImage = img;
    if (scale > 1.001) {
        detImage = detImage.scaled(qMax(1, qRound(w * scale)),
                                   qMax(1, qRound(h * scale)),
                                   Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    if (qMax(detImage.width(), detImage.height()) > maxSide)
        detImage = detImage.scaled(maxSide, maxSide, Qt::KeepAspectRatio,
                                   Qt::SmoothTransformation);
    const int minSide = qMin(detImage.width(), detImage.height());
    if (minSide > 0 && minSide < 736) {
        const qreal ratio = 736.0 / minSide;
        detImage = detImage.scaled(qRound(detImage.width() * ratio),
                                   qRound(detImage.height() * ratio),
                                   Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    const int rw = qMax(32, ((detImage.width() + 31) / 32) * 32);
    const int rh = qMax(32, ((detImage.height() + 31) / 32) * 32);
    if (rw != detImage.width() || rh != detImage.height())
        detImage = detImage.scaled(rw, rh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    auto data = toNchw(detImage, rh, rw);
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

    dbPostprocess(prob, pH, pW, rw, rh, detImage.width(), detImage.height(), outBoxes);

    // 框坐标从检测输入尺寸映射回原始 img。
    const qreal backX = qreal(w) / detImage.width();
    const qreal backY = qreal(h) / detImage.height();
    for (auto& b : outBoxes) {
        b.box = QRect(qRound(b.box.x() * backX), qRound(b.box.y() * backY),
                      qRound(b.box.width() * backX), qRound(b.box.height() * backY));
    }

    for (auto* v : outVals) if (v) m_api->ReleaseValue(v);
    return true;
}

bool RapidOcrProvider::runDetect(const QImage& img, std::vector<DetBox>& outBoxes, QString& err)
{
    const int w = img.width(), h = img.height();
    if (w <= 0 || h <= 0) {
        err = QStringLiteral("图像尺寸无效");
        return false;
    }
    const int longSide = qMax(w, h);
    const int shortSide = qMin(w, h);

    std::vector<DetBox> all;
    // 基础检测：整图缩放到长边 2000 以内。
    if (!detectScaled(img, 1.0, 2000, all, err))
        return false;

    if (longSide > 2000) {
        // 大图整图缩放会抹掉小字：追加原生分辨率分块检测，再合并去重。
        const int tile = 2000;
        const int step = 1600; // 400px 重叠，避免切断跨块文字
        const int maxTiles = 24;
        int tileCount = 0;
        for (int y = 0; y < h && tileCount < maxTiles; y += step) {
            const int th = qMin(tile, h - y);
            if (th < 32)
                break;
            for (int x = 0; x < w && tileCount < maxTiles; x += step) {
                const int tw = qMin(tile, w - x);
                if (tw < 32)
                    break;
                std::vector<DetBox> local;
                QString tileErr;
                if (detectScaled(img.copy(QRect(x, y, tw, th)), 1.0, 2000, local, tileErr)) {
                    for (auto& b : local) {
                        b.box.translate(x, y);
                        all.push_back(b);
                    }
                } else {
                    Logger::warn(QStringLiteral("RapidOCR tile detect failed: %1").arg(tileErr));
                }
                ++tileCount;
                if (x + tw >= w)
                    break;
            }
            if (y + th >= h)
                break;
        }
    } else if (shortSide >= 736) {
        // 中等尺寸图：基础检测是原生分辨率。只有检测到小字（大小混排）时
        // 才在像素预算内放大再检测一次，补回小字漏检；纯大字号图跳过以省时。
        bool hasSmallText = all.empty();
        for (const auto& b : all) {
            if (b.box.height() <= 28) {
                hasSmallText = true;
                break;
            }
        }
        const double pixels = double(w) * h;
        double scale = hasSmallText ? std::sqrt(6000000.0 / pixels) : 1.0;
        if (scale > 2.0)
            scale = 2.0;
        if (scale >= 1.3) {
            std::vector<DetBox> detail;
            QString detailErr;
            if (detectScaled(img, scale, 5000, detail, detailErr))
                all.insert(all.end(), detail.begin(), detail.end());
            else
                Logger::warn(QStringLiteral("RapidOCR detail detect failed: %1").arg(detailErr));
        }
    }

    // 多尺度/分块会重复检出同一文字块，按同一行规则合并。
    mergeBoxes(all);
    std::sort(all.begin(), all.end(), [](const DetBox& a, const DetBox& b) {
        if (a.box.top() != b.box.top())
            return a.box.top() < b.box.top();
        return a.box.left() < b.box.left();
    });
    outBoxes.swap(all);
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

QString RapidOcrProvider::runRecOne(const QImage& line, QString& err, float* confidence,
                                    QVector<qreal>* charX)
{
    if (confidence)
        *confidence = 0.0f;
    if (charX)
        charX->clear();
    const int h = 48;
    int w = static_cast<int>(std::round(static_cast<double>(line.width()) / line.height() * h));
    // 不能把短词（如标签页里的 "cd"）强行拉伸到 320 宽：那会严重变形字形，
    // 导致短文字被误识别或识别为空。按真实宽高比缩放，只保留最小可推理宽度。
    w = qBound(16, w, 2400);
    w = (w / 4) * 4;
    if (w < 16) w = 16;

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
                    float confSum = 0.0f;
                    int confCount = 0;
                    for (int t = 0; t < T; ++t) {
                        const float* row = logits + static_cast<size_t>(t) * C;
                        int best = 0;
                        float bv = row[0];
                        for (int c = 1; c < C; ++c) {
                            if (row[c] > bv) { bv = row[c]; best = c; }
                        }
                        if (best >= dictSize) continue;
                        if (best != 0) {
                            confSum += bv;
                            ++confCount;
                        }
                        if (best != 0 && best != last) {
                            text += m_dict[best];
                            if (charX)
                                charX->append(T > 0 ? qreal(t + 0.5) / T : 0.0);
                        }
                        last = best;
                    }
                    // 用累计置信度（而非均值）比较方向：错误方向通常只能识别出
                    // 少量字符，累计值明显更低；正确方向能覆盖整行文字。
                    if (confidence)
                        *confidence = confCount > 0 ? confSum : 0.0f;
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
        // 方向分类模型对小字/特定字体可能误判为 180°。此时同时识别正反两个
        // 方向，按识别置信度择优，避免整行被错误旋转后识别为空。
        const bool clsRotated = !m_clsInNames.empty() && runCls(line, err) == 1;
        float confidence = 0.0f;
        QVector<qreal> charX;
        QString text = runRecOne(line, err, &confidence, &charX);
        bool rotatedChosen = false;
        if (clsRotated || text.trimmed().isEmpty()) {
            float rotatedConfidence = 0.0f;
            const QString rotatedText = runRecOne(
                line.transformed(QTransform().rotate(180)), err, &rotatedConfidence, nullptr);
            if (rotatedConfidence > confidence) {
                text = rotatedText;
                confidence = rotatedConfidence;
                rotatedChosen = true;
            }
        }

        // 彩色/低对比度文字在原始 RGB 上可能识别失败：用墨水掩码二值化后重试，
        // 黑字白底可消除颜色与背景干扰。
        const qreal meanConfidence = text.isEmpty() ? 0.0 : confidence / text.size();
        if (!rotatedChosen && (text.trimmed().isEmpty() || meanConfidence < 0.55)) {
            const QImage binary = binarizeFromMask(ink);
            if (!binary.isNull()) {
                float binaryConfidence = 0.0f;
                QVector<qreal> binaryX;
                const QString binaryText = runRecOne(binary, err, &binaryConfidence, &binaryX);
                if (binaryConfidence > confidence) {
                    text = binaryText;
                    confidence = binaryConfidence;
                    charX = binaryX;
                }
            }
        }

        // rec 模型经常不输出空格：按墨迹空白列与字符横向位置补回。
        if (!rotatedChosen)
            text = restoreSpaces(text, charX, ink, crop.width());
        if (text.trimmed().isEmpty()) continue;
        OcrWord w;
        w.text = text;
        w.boundingBox = boxRect;
        w.segments = segments;
        result.words.append(w);
    }

    // 按行合并文字块，行内按 x 排序并按间距补空格，避免同一行被拆成多行。
    struct Line
    {
        QVector<int> indices;
        QRect bounds;
    };
    QVector<Line> lines;
    for (int i = 0; i < result.words.size(); ++i) {
        const QRect& rect = result.words[i].boundingBox;
        int bestLine = -1;
        qreal bestScore = 0.0;
        for (int l = 0; l < lines.size(); ++l) {
            const QRect& bounds = lines[l].bounds;
            const int minHeight = qMin(bounds.height(), rect.height());
            if (minHeight <= 0)
                continue;
            const QRect intersection = bounds.intersected(rect);
            const qreal overlap = qreal(intersection.height()) / minHeight;
            const qreal centerDelta = qAbs(bounds.center().y() - rect.center().y());
            const qreal tolerance = qMax<qreal>(4.0, minHeight * 0.5);
            if (overlap >= 0.4 || centerDelta <= tolerance) {
                const qreal score = overlap + (centerDelta <= tolerance ? 0.5 : 0.0);
                if (score > bestScore) {
                    bestScore = score;
                    bestLine = l;
                }
            }
        }
        if (bestLine >= 0) {
            lines[bestLine].indices.append(i);
            lines[bestLine].bounds = lines[bestLine].bounds.united(rect);
        } else {
            Line line;
            line.indices.append(i);
            line.bounds = rect;
            lines.append(line);
        }
    }

    std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) {
        return a.bounds.top() < b.bounds.top();
    });

    QStringList textLines;
    for (Line& line : lines) {
        std::sort(line.indices.begin(), line.indices.end(), [&result](int a, int b) {
            return result.words[a].boundingBox.left() < result.words[b].boundingBox.left();
        });
        QString text;
        int previousRight = -1;
        for (int index : line.indices) {
            const OcrWord& word = result.words[index];
            if (previousRight >= 0) {
                const int gap = word.boundingBox.left() - previousRight;
                if (gap > qMax(2, qRound(word.boundingBox.height() * 0.6)))
                    text += QLatin1Char(' ');
            }
            text += word.text;
            previousRight = word.boundingBox.right();
        }
        textLines.append(text);
    }
    result.text = textLines.join(QLatin1Char('\n'));
    return true;
}

} // namespace mypin
