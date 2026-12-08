#include "services/ocr_windows_provider.h"

#include "infra/logger.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QStandardPaths>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace mypin {

namespace {

// PowerShell 桥接脚本：调用 Windows.Media.Ocr（WinRT）完成离线识别。
// 图像 PNG 数据经标准输入以 base64 传入，不写磁盘；输出单行 JSON：
// {"ok":true,"text":"...","error":"","language":"zh-Hans-CN"}
const char kScriptSource[] = R"PS1(param(
    [string]$Language = '',
    [switch]$Probe
)

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false

function Write-OcrResult([bool]$ok, [string]$text, [string]$err, [string]$lang) {
    $payload = [ordered]@{ ok = $ok; text = $text; error = $err; language = $lang }
    [Console]::Out.Write(($payload | ConvertTo-Json -Compress))
}

try {
    Add-Type -AssemblyName System.Runtime.WindowsRuntime | Out-Null
    $null = [Windows.Media.Ocr.OcrEngine, Windows.Foundation, ContentType = WindowsRuntime]
    $null = [Windows.Globalization.Language, Windows.Foundation, ContentType = WindowsRuntime]

    if ($Probe) {
        $tags = @()
        foreach ($item in [Windows.Media.Ocr.OcrEngine]::AvailableRecognizerLanguages) {
            $tags += $item.LanguageTag
        }
        $payload = [ordered]@{
            ok           = $true
            languages    = $tags
            maxDimension = [Windows.Media.Ocr.OcrEngine]::MaxImageDimension
        }
        [Console]::Out.Write(($payload | ConvertTo-Json -Compress))
        exit 0
    }

    $null = [Windows.Storage.Streams.InMemoryRandomAccessStream, Windows.Foundation, ContentType = WindowsRuntime]
    $null = [Windows.Graphics.Imaging.BitmapDecoder, Windows.Foundation, ContentType = WindowsRuntime]

    $asTaskGeneric = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
        $_.Name -eq 'AsTask' -and
        $_.GetParameters().Count -eq 1 -and
        $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
    })[0]

    function Await($WinRtTask, $ResultType) {
        $asTask = $asTaskGeneric.MakeGenericMethod($ResultType)
        $netTask = $asTask.Invoke($null, @($WinRtTask))
        $netTask.Wait(-1) | Out-Null
        $netTask.Result
    }

    $base64 = ''
    if ([Console]::IsInputRedirected) {
        $base64 = [Console]::In.ReadToEnd()
    }
    if ([string]::IsNullOrWhiteSpace($base64)) {
        Write-OcrResult $false '' 'no image data' $Language
        exit 0
    }

    $engine = $null
    $usedLang = ''
    if (-not [string]::IsNullOrWhiteSpace($Language)) {
        try {
            $languageObject = New-Object Windows.Globalization.Language($Language)
            $engine = [Windows.Media.Ocr.OcrEngine]::TryCreateFromLanguage($languageObject)
            if ($null -ne $engine) { $usedLang = $Language }
        } catch {
            $engine = $null
        }
    }
    if ($null -eq $engine) {
        $engine = [Windows.Media.Ocr.OcrEngine]::TryCreateFromUserProfileLanguages()
        if ($null -ne $engine) { $usedLang = $engine.RecognizerLanguage.LanguageTag }
    }
    if ($null -eq $engine) {
        Write-OcrResult $false '' 'no OCR engine available' $Language
        exit 0
    }

    $bytes = [Convert]::FromBase64String($base64.Trim())
    $stream = New-Object Windows.Storage.Streams.InMemoryRandomAccessStream
    $writer = New-Object Windows.Storage.Streams.DataWriter($stream)
    $writer.WriteBytes($bytes)
    $null = Await ($writer.StoreAsync()) ([uint32])
    $null = $writer.DetachStream()
    $stream.Seek(0)

    $decoder = Await ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($stream)) ([Windows.Graphics.Imaging.BitmapDecoder])
    $bitmap = Await ($decoder.GetSoftwareBitmapAsync()) ([Windows.Graphics.Imaging.SoftwareBitmap])
    $result = Await ($engine.RecognizeAsync($bitmap)) ([Windows.Media.Ocr.OcrResult])

    $lines = @()
    $words = @()
    foreach ($line in $result.Lines) {
        $builder = New-Object System.Text.StringBuilder
        $previous = $null
        foreach ($word in $line.Words) {
            if ($null -ne $previous) {
                $rect = $word.BoundingRect
                $prevRect = $previous.BoundingRect
                $gap = $rect.X - ($prevRect.X + $prevRect.Width)
                $threshold = [Math]::Max(2.0, $prevRect.Height * 0.22)
                if ($gap -gt $threshold) {
                    [void]$builder.Append(' ')
                }
            }
            [void]$builder.Append($word.Text)
            $rect = $word.BoundingRect
            $words += [ordered]@{
                text   = $word.Text
                x      = [int]$rect.X
                y      = [int]$rect.Y
                width  = [int]$rect.Width
                height = [int]$rect.Height
            }
            $previous = $word
        }
        $lines += $builder.ToString()
    }
    $text = $lines -join "`n"

    $stream.Dispose()
    $bitmap.Dispose()

    $payload = [ordered]@{
        ok       = $true
        text     = $text
        error    = ''
        language = $usedLang
        words    = $words
    }
    [Console]::Out.Write(($payload | ConvertTo-Json -Compress -Depth 4))
} catch {
    $detail = $_.Exception.ToString()
    $inner = $_.Exception.InnerException
    while ($null -ne $inner) {
        $detail = $detail + ' | inner: ' + $inner.Message
        $inner = $inner.InnerException
    }
    [Console]::Out.Write(([ordered]@{
        ok           = $false
        text         = ''
        error        = $detail
        language     = $Language
        languages    = @()
        maxDimension = 0
    } | ConvertTo-Json -Compress))
}
)PS1";

QString powershellExecutable()
{
    QString executable = QStandardPaths::findExecutable(QStringLiteral("powershell"));
    if (executable.isEmpty())
        executable = QStandardPaths::findExecutable(QStringLiteral("pwsh"));
    return executable;
}

QString writeScript(QString* error)
{
    const QString fileName = QStringLiteral("mypin_ocr_%1.ps1").arg(QCoreApplication::applicationPid());
    const QStringList candidates = { QDir::tempPath(), QDir::currentPath(), QDir::homePath() };
    QString lastError;
    for (const QString& directory : candidates) {
        if (directory.isEmpty())
            continue;
        const QString path = QDir(directory).filePath(fileName);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            lastError = QStringLiteral("%1: %2").arg(path, file.errorString());
            continue;
        }
        file.write(kScriptSource);
        file.close();
        return path;
    }
    if (error)
        *error = lastError;
    return QString();
}

// 识别进程可能返回多行异常堆栈，界面只展示首行摘要。
QString shortText(const QString& text)
{
    QString value = text.trimmed();
    const int newline = value.indexOf(QLatin1Char('\n'));
    if (newline > 0)
        value = value.left(newline).trimmed();
    if (value.size() > 200)
        value = value.left(200) + QStringLiteral("…");
    return value;
}

QJsonObject parseJsonObject(const QByteArray& raw){
    const int start = raw.indexOf('{');
    const int end = raw.lastIndexOf('}');
    if (start < 0 || end <= start)
        return QJsonObject();

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(raw.mid(start, end - start + 1), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return QJsonObject();
    return document.object();
}

// ---- Windows OCR 图像质量增强预处理 ----

// 光照展平：用缩放近似估计背景，逐像素做除法校正，消除阴影/亮斑不均。
QImage flattenImage(const QImage& src)
{
    QImage s = src.convertToFormat(QImage::Format_RGB32);
    const int bs = qBound(6, qMin(s.width(), s.height()) / 12, 64);
    if (bs < 2)
        return s;
    QImage bg = s.scaled(s.width() / bs, s.height() / bs, Qt::IgnoreAspectRatio,
                         Qt::SmoothTransformation)
                    .scaled(s.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage out(s.size(), QImage::Format_RGB32);
    for (int y = 0; y < s.height(); ++y) {
        const QRgb* a = reinterpret_cast<const QRgb*>(s.constScanLine(y));
        const QRgb* b = reinterpret_cast<const QRgb*>(bg.constScanLine(y));
        QRgb* o = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < s.width(); ++x) {
            const int r = qBound(0, qRed(a[x]) * 255 / (qRed(b[x]) + 1), 255);
            const int g = qBound(0, qGreen(a[x]) * 255 / (qGreen(b[x]) + 1), 255);
            const int bl = qBound(0, qBlue(a[x]) * 255 / (qBlue(b[x]) + 1), 255);
            o[x] = qRgb(r, g, bl);
        }
    }
    return out;
}

// 对比度拉伸：按 1%/99% 百分位截断后线性映射到 0..255。
QImage stretchContrast(const QImage& src)
{
    QImage s = src.convertToFormat(QImage::Format_RGB32);
    int hist[256] = { 0 };
    for (int y = 0; y < s.height(); ++y) {
        const QRgb* p = reinterpret_cast<const QRgb*>(s.constScanLine(y));
        for (int x = 0; x < s.width(); ++x)
            ++hist[qGray(p[x])];
    }
    const int total = s.width() * s.height();
    const int lowCount = total / 100;
    const int highCount = total - total / 100;
    int acc = 0, lo = 0, hi = 255;
    for (int i = 0; i < 256; ++i) {
        acc += hist[i];
        if (acc > lowCount) { lo = i; break; }
    }
    acc = 0;
    for (int i = 0; i < 256; ++i) {
        acc += hist[i];
        if (acc >= highCount) { hi = i; break; }
    }
    if (hi <= lo)
        return s;
    const int span = hi - lo;
    QImage out(s.size(), QImage::Format_RGB32);
    for (int y = 0; y < s.height(); ++y) {
        const QRgb* p = reinterpret_cast<const QRgb*>(s.constScanLine(y));
        QRgb* o = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < s.width(); ++x) {
            const int r = qBound(0, (qRed(p[x]) - lo) * 255 / span, 255);
            const int g = qBound(0, (qGreen(p[x]) - lo) * 255 / span, 255);
            const int b = qBound(0, (qBlue(p[x]) - lo) * 255 / span, 255);
            o[x] = qRgb(r, g, b);
        }
    }
    return out;
}

// Otsu 大津法二值化，输出黑字白底。
QImage binarizeOtsu(const QImage& src)
{
    QImage s = src.convertToFormat(QImage::Format_RGB32);
    int hist[256] = { 0 };
    for (int y = 0; y < s.height(); ++y) {
        const QRgb* p = reinterpret_cast<const QRgb*>(s.constScanLine(y));
        for (int x = 0; x < s.width(); ++x)
            ++hist[qGray(p[x])];
    }
    const int total = s.width() * s.height();
    double sum = 0.0;
    for (int i = 0; i < 256; ++i)
        sum += i * hist[i];
    double sumB = 0.0, varMax = 0.0;
    int wB = 0, threshold = 127;
    for (int t = 0; t < 256; ++t) {
        wB += hist[t];
        if (wB == 0)
            continue;
        const int wF = total - wB;
        if (wF == 0)
            break;
        sumB += t * hist[t];
        const double mB = sumB / wB;
        const double mF = (sum - sumB) / wF;
        const double var = static_cast<double>(wB) * wF * (mB - mF) * (mB - mF);
        if (var > varMax) {
            varMax = var;
            threshold = t;
        }
    }
    QImage out(s.size(), QImage::Format_RGB32);
    for (int y = 0; y < s.height(); ++y) {
        const QRgb* p = reinterpret_cast<const QRgb*>(s.constScanLine(y));
        QRgb* o = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < s.width(); ++x) {
            const int v = (qGray(p[x]) > threshold) ? 255 : 0;
            o[x] = qRgb(v, v, v);
        }
    }
    return out;
}

// 放大图像（默认 2 倍），提升小字识别率。
QImage upscaleImage(const QImage& src, double factor = 2.0)
{
    const int nw = qMax(1, qRound(src.width() * factor));
    const int nh = qMax(1, qRound(src.height() * factor));
    return src.scaled(nw, nh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

// 从结构化词块重建文本：按行聚类（垂直重叠>40% 视为同行），行内按 x 排序并按间隙插空格。
QString buildTextFromWords(const QVector<OcrWord>& words)
{
    if (words.isEmpty())
        return QString();
    QVector<OcrWord> sorted = words;
    std::sort(sorted.begin(), sorted.end(), [](const OcrWord& a, const OcrWord& b) {
        if (a.boundingBox.top() != b.boundingBox.top())
            return a.boundingBox.top() < b.boundingBox.top();
        return a.boundingBox.left() < b.boundingBox.left();
    });
    QVector<QVector<OcrWord>> rows;
    for (const OcrWord& w : sorted) {
        bool placed = false;
        for (QVector<OcrWord>& row : rows) {
            const OcrWord& last = row.last();
            const int overlap = qMin(last.boundingBox.bottom(), w.boundingBox.bottom())
                                - qMax(last.boundingBox.top(), w.boundingBox.top());
            const int minH = qMin(last.boundingBox.height(), w.boundingBox.height());
            if (minH > 0 && overlap > minH * 0.4) {
                row.append(w);
                placed = true;
                break;
            }
        }
        if (!placed)
            rows.append(QVector<OcrWord>{ w });
    }
    QStringList lines;
    for (QVector<OcrWord>& row : rows) {
        std::sort(row.begin(), row.end(), [](const OcrWord& a, const OcrWord& b) {
            return a.boundingBox.left() < b.boundingBox.left();
        });
        QString line;
        const OcrWord* prev = nullptr;
        for (const OcrWord& w : row) {
            if (prev) {
                const int gap = w.boundingBox.left() - prev->boundingBox.right();
                const int threshold = qMax(2, qRound(prev->boundingBox.height() * 0.22));
                if (gap > threshold)
                    line += QLatin1Char(' ');
            }
            line += w.text;
            prev = &w;
        }
        lines << line;
    }
    return lines.join(QLatin1Char('\n'));
}

bool runPowerShell(const QStringList& arguments, const QByteArray& stdinData, int timeoutMs,
                   QByteArray* output, QString* error)
{
    const QString executable = powershellExecutable();
    if (executable.isEmpty()) {
        *error = QStringLiteral("未找到 Windows PowerShell，无法调用系统识别引擎。");
        return false;
    }

    QProcess process;
    process.setProgram(executable);
    process.setArguments(arguments);
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    process.start();
    if (!process.waitForStarted(8000)) {
        *error = QStringLiteral("无法启动识别进程：%1").arg(process.errorString());
        return false;
    }

    if (!stdinData.isEmpty()) {
        process.write(stdinData);
        while (process.bytesToWrite() > 0) {
            if (!process.waitForBytesWritten(30000)) {
                process.kill();
                process.waitForFinished(2000);
                *error = QStringLiteral("无法把图像数据传给识别进程。");
                return false;
            }
        }
    }
    process.closeWriteChannel();

    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished(2000);
        *error = QStringLiteral("识别超时，请缩小截图区域后重试。");
        return false;
    }

    *output = process.readAllStandardOutput();
    if (output->isEmpty()) {
        const QString stderrText = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
        *error = stderrText.isEmpty() ? QStringLiteral("识别进程没有返回结果。")
                                      : QStringLiteral("识别进程出错：%1").arg(stderrText);
        return false;
    }
    return true;
}

} // namespace

bool WindowsOcrProvider::isAvailable() const
{
    ensureProbe();
    return m_available;
}

QString WindowsOcrProvider::unavailableReason() const
{
    ensureProbe();
    if (m_reason.isEmpty())
        return QStringLiteral("Windows 内置 OCR 引擎不可用。");
    return m_reason;
}

QStringList WindowsOcrProvider::languages() const
{
    ensureProbe();
    return m_languages;
}

void WindowsOcrProvider::ensureProbe() const
{
    QMutexLocker locker(&m_mutex);
    if (m_probed)
        return;
    m_probed = true;

    QString scriptError;
    const QString script = writeScript(&scriptError);
    if (script.isEmpty()) {
        m_reason = QStringLiteral("无法把识别桥接脚本写入本地目录：%1").arg(scriptError);
        return;
    }

    QByteArray output;
    QString error;
    const QStringList arguments = { QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                                    QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                                    QStringLiteral("-File"), script, QStringLiteral("-Probe") };
    if (!runPowerShell(arguments, QByteArray(), 20000, &output, &error)) {
        m_reason = error;
        return;
    }

    const QJsonObject json = parseJsonObject(output);
    if (json.isEmpty()) {
        m_reason = QStringLiteral("无法解析系统识别引擎的探测结果。");
        return;
    }
    if (!json.value(QStringLiteral("ok")).toBool()) {
        m_reason = shortText(json.value(QStringLiteral("error"))
                                 .toString(QStringLiteral("系统识别引擎不可用。")));
        return;
    }

    const QJsonValue languagesValue = json.value(QStringLiteral("languages"));
    if (languagesValue.isArray()) {
        for (const QJsonValue& value : languagesValue.toArray())
            m_languages.append(value.toString());
    } else if (languagesValue.isString()) {
        m_languages.append(languagesValue.toString());
    }

    const int maxDimension = json.value(QStringLiteral("maxDimension")).toInt(10000);
    if (maxDimension > 0)
        m_maxDimension = maxDimension;

    m_available = true;
    Logger::info(QStringLiteral("Windows OCR ready: languages=%1, maxDimension=%2")
                     .arg(m_languages.join(QLatin1Char(',')))
                     .arg(m_maxDimension));
}

QString WindowsOcrProvider::resolveLanguage(const QString& requested) const
{
    const QString trimmed = requested.trimmed();
    if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0)
        return QString();

    for (const QString& tag : m_languages) {
        if (tag.compare(trimmed, Qt::CaseInsensitive) == 0)
            return tag;
    }

    const auto matchPrefix = [this](const QString& prefix) {
        for (const QString& tag : m_languages) {
            if (tag.startsWith(prefix, Qt::CaseInsensitive))
                return tag;
        }
        return QString();
    };

    if (trimmed.startsWith(QStringLiteral("zh"), Qt::CaseInsensitive)) {
        for (const QString& tag : m_languages) {
            if (tag.compare(QStringLiteral("zh-Hans-CN"), Qt::CaseInsensitive) == 0)
                return tag;
        }
        return matchPrefix(QStringLiteral("zh-Hans"));
    }
    if (trimmed.startsWith(QStringLiteral("en"), Qt::CaseInsensitive))
        return matchPrefix(QStringLiteral("en"));
    if (trimmed.startsWith(QStringLiteral("ru"), Qt::CaseInsensitive))
        return matchPrefix(QStringLiteral("ru"));

    // 请求的语言未安装时交给引擎按当前用户语言回退。
    return QString();
}

OcrResult WindowsOcrProvider::recognize(const QImage& image, const QString& language)
{
    OcrResult result;
    result.provider = id();

    if (image.isNull()) {
        result.error = QStringLiteral("图像为空，无法识别。");
        return result;
    }

    ensureProbe();
    if (!m_available) {
        result.error = m_reason.isEmpty() ? QStringLiteral("系统识别引擎不可用。") : m_reason;
        return result;
    }

    // 基础图：把 alpha 通道展平到白底，避免透明背景影响识别。
    // ★ 保留 devicePixelRatio，否则 HiDPI 下整图会被缩小 dpr 倍，
    //   bbox 还原回原图坐标时错位（与 RapidOcrProvider::flattenImage 同理）。
    QImage base = image;
    if (base.hasAlphaChannel()) {
        const qreal dpr = base.devicePixelRatio() > 0 ? base.devicePixelRatio() : 1.0;
        QImage flattened(base.size(), QImage::Format_RGB32);
        flattened.setDevicePixelRatio(dpr);
        flattened.fill(Qt::white);
        QPainter painter(&flattened);
        painter.drawImage(0, 0, base);
        painter.end();
        base = flattened;
    } else {
        base = base.convertToFormat(QImage::Format_RGB32);
    }

    const QString lang = resolveLanguage(language);
    const QString script = writeScript(nullptr);
    if (script.isEmpty()) {
        result.error = QStringLiteral("无法把识别桥接脚本写入本地目录。");
        return result;
    }

    // 单遍识别：variant 为送入引擎的图，original 用于把 bbox 还原到原图坐标。
    auto runOnce = [this, &script, &lang](const QImage& variant, const QImage& original) -> OcrResult {
        OcrResult r;
        r.provider = id();
        QImage src = variant;
        if (src.width() > m_maxDimension || src.height() > m_maxDimension)
            src = src.scaled(m_maxDimension, m_maxDimension, Qt::KeepAspectRatio,
                             Qt::SmoothTransformation);
        QByteArray png;
        {
            QBuffer buffer(&png);
            buffer.open(QIODevice::WriteOnly);
            if (!src.save(&buffer, "PNG")) {
                r.error = QStringLiteral("无法编码图像数据，识别已取消。");
                return r;
            }
        }
        QByteArray output;
        QString error;
        const QStringList arguments = {
            QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
            QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
            QStringLiteral("-File"), script,
            QStringLiteral("-Language"), lang,
        };
        if (!runPowerShell(arguments, png.toBase64(), 60000, &output, &error)) {
            r.error = error;
            return r;
        }
        const QJsonObject json = parseJsonObject(output);
        if (json.isEmpty()) {
            r.error = QStringLiteral("无法解析识别结果。");
            return r;
        }
        if (!json.value(QStringLiteral("ok")).toBool()) {
            r.error = shortText(json.value(QStringLiteral("error"))
                                    .toString(QStringLiteral("识别失败。")));
            return r;
        }
        // bbox 还原到原始输入图像坐标（src 可能因 maxDimension / 放大被缩放）。
        const qreal sx = src.width() > 0 ? (qreal)original.width() / src.width() : 1.0;
        const qreal sy = src.height() > 0 ? (qreal)original.height() / src.height() : 1.0;
        const QJsonValue wordsValue = json.value(QStringLiteral("words"));
        if (wordsValue.isArray()) {
            for (const QJsonValue& value : wordsValue.toArray()) {
                const QJsonObject obj = value.toObject();
                OcrWord word;
                word.text = obj.value(QStringLiteral("text")).toString();
                word.boundingBox = QRect(
                    qRound(obj.value(QStringLiteral("x")).toDouble() * sx),
                    qRound(obj.value(QStringLiteral("y")).toDouble() * sy),
                    qRound(obj.value(QStringLiteral("width")).toDouble() * sx),
                    qRound(obj.value(QStringLiteral("height")).toDouble() * sy));
                if (!word.text.isEmpty() && word.boundingBox.width() > 0 && word.boundingBox.height() > 0)
                    r.words.append(word);
            }
        }
        // 用结构化词块重新聚类成行，改善断行；词块缺失时回退引擎原始文本。
        r.text = buildTextFromWords(r.words);
        if (r.text.isEmpty())
            r.text = json.value(QStringLiteral("text")).toString();
        r.text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        r.success = !r.text.trimmed().isEmpty();
        if (!r.success)
            r.error = QStringLiteral("未识别到文字，请扩大选区或提高清晰度后重试。");
        return r;
    };

    // 多遍候选：原图 / 对比度增强 / 二值化 / 放大，取词数与字数最佳者。
    QVector<QImage> variants;
    variants.reserve(4);
    variants << base << stretchContrast(base) << binarizeOtsu(base) << upscaleImage(base, 2.0);

    OcrResult best = runOnce(variants[0], image);
    int bestScore = best.success ? best.words.size() * 1000 + best.text.trimmed().size() : -1;
    // 快速路径：原图已识别充分（≥4 个词块）时不再跑增强遍，避免无谓耗时。
    if (best.words.size() < 4) {
        for (int i = 1; i < variants.size(); ++i) {
            OcrResult r = runOnce(variants[i], image);
            if (!r.success)
                continue;
            const int score = r.words.size() * 1000 + r.text.trimmed().size();
            if (score > bestScore) {
                bestScore = score;
                best = r;
            }
        }
    }
    return best;
}

} // namespace mypin
