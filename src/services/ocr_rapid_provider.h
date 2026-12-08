#pragma once

#include "services/ocr_service.h"

#include <QMutex>
#include <QImage>
#include <QRect>
#include <QVector>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <string>
#include <vector>

// 前向声明，避免在头文件引入 onnxruntime_c_api.h（隔离 MinGW/SAL 依赖）。
struct OrtEnv;
struct OrtSession;
struct OrtSessionOptions;
struct OrtApi;
struct OrtMemoryInfo;
struct OrtAllocator;

namespace mypin {

// 本地 ONNX Runtime 推理 PP-OCRv4（检测 + 方向分类 + 识别）的 OCR 提供方。
// 运行时通过 LoadLibraryW 动态加载 onnxruntime.dll，不链接 MSVC .lib；
// DLL / 模型 / 字典任一缺失时 isAvailable() 为 false，驱动上层回退。
class RapidOcrProvider : public OcrProvider
{
public:
    RapidOcrProvider();
    ~RapidOcrProvider() override;

    QString id() const override { return QStringLiteral("rapidocr"); }
    QString displayName() const override { return QStringLiteral("ONNX Runtime · PP-OCRv4 中英文"); }
    bool isAvailable() const override;
    QString unavailableReason() const override;
    QStringList languages() const override { return { QStringLiteral("zh-Hans"), QStringLiteral("en") }; }
    OcrResult recognize(const QImage& image, const QString& language) override;

private:
    void ensureProbe() const;
    void teardown();

    bool loadRuntime();                 // 加载 DLL + 取 OrtApi
    bool loadModel(const QString& dir, const QString& file, OrtSession*& out,
                   std::vector<std::string>& inNames, std::vector<std::string>& outNames,
                   const char* tag);
    bool loadDict();

    // 推理管线
    struct DetBox { QRect box; float score; };
    static void mergeBoxes(std::vector<DetBox>& boxes);
    bool detectScaled(const QImage& img, double scale, int maxSide,
                      std::vector<DetBox>& outBoxes, QString& err);
    bool runDetect(const QImage& img, std::vector<DetBox>& outBoxes, QString& err);
    bool runRecognize(const QImage& img, const std::vector<DetBox>& boxes,
                      OcrResult& result, QString& err);
    int runCls(const QImage& line, QString& err);       // 返回 0/180 旋转判定（0 或 1）
    QString runRecOne(const QImage& line, QString& err, float* confidence,
                      QVector<double>* charX);
    static void dbPostprocess(const float* prob, int H, int W, int detW, int detH,
                              int origW, int origH, std::vector<DetBox>& out);

    mutable QMutex m_probeMutex;
    mutable bool m_probed = false;
    mutable bool m_available = false;
    mutable QString m_reason;

    QMutex m_runMutex;   // 串行化推理（Ort 会话非线程安全）

    void* m_dll = nullptr;                 // HMODULE
    const OrtApi* m_api = nullptr;
    OrtEnv* m_env = nullptr;
    OrtSession* m_detSession = nullptr;
    OrtSession* m_clsSession = nullptr;
    OrtSession* m_recSession = nullptr;
    OrtAllocator* m_allocator = nullptr;
    OrtMemoryInfo* m_cpuInfo = nullptr;

    std::vector<std::string> m_detInNames, m_detOutNames;
    std::vector<std::string> m_clsInNames, m_clsOutNames;
    std::vector<std::string> m_recInNames, m_recOutNames;

    QStringList m_dict;   // [0]=blank, 中间为字符, 末尾=space
};

} // namespace mypin
