#include "app/application.h"
#include "infra/logger.h"
#include "infra/paths.h"
#include "services/ocr_service.h"
#include "services/ocr_rapid_provider.h"
#include "services/ocr_windows_provider.h"
#include "ui/theme.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QElapsedTimer>
#include <QImage>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTextStream>
#include <QTimer>

#include <cstdio>
#include <memory>

namespace {

// 开发者诊断：对指定图片执行一次识别，结果同时写入临时目录的日志文件。
int runOcrTest(const QString& engineArg, const QString& imagePath)
{
    mypin::OcrService service;
    service.addProvider(std::make_unique<mypin::RapidOcrProvider>());
    service.addProvider(std::make_unique<mypin::WindowsOcrProvider>());

    QString engine = engineArg;
    if (engine.isEmpty())
        engine = QStringLiteral("rapidocr");
    service.setActiveProvider(engine);
    if (!service.isAvailable()) {
        const QString fallback = service.firstAvailableProviderId();
        if (!fallback.isEmpty()) {
            std::fprintf(stderr, "engine '%s' unavailable (%s), fallback to '%s'\n",
                         engine.toUtf8().constData(),
                         service.providerUnavailableReason(engine).toUtf8().constData(),
                         fallback.toUtf8().constData());
            service.setActiveProvider(fallback);
            engine = fallback;
        }
    }

    const QImage image(imagePath);
    mypin::OcrResult result;
    qint64 elapsedMs = 0;
    if (image.isNull()) {
        result.error = QStringLiteral("无法读取图片：%1").arg(imagePath);
    } else {
        QElapsedTimer timer;
        timer.start();
        result = service.recognize(image, QStringLiteral("zh"));
        elapsedMs = timer.elapsed();
    }

    QStringList lines;
    lines.append(QStringLiteral("provider=%1").arg(service.activeProviderName()));
    lines.append(QStringLiteral("engine=%1").arg(engine));
    lines.append(QStringLiteral("available=%1").arg(service.isAvailable() ? "true" : "false"));
    lines.append(QStringLiteral("languages=%1").arg(service.activeLanguages().join(QLatin1Char(','))));
    lines.append(QStringLiteral("elapsed_ms=%1").arg(elapsedMs));
    lines.append(QStringLiteral("words=%1").arg(result.words.size()));
    lines.append(QStringLiteral("success=%1").arg(result.success ? "true" : "false"));
    lines.append(QStringLiteral("text:"));
    lines.append(result.text);
    for (const auto& w : result.words)
        lines.append(QStringLiteral("  word[%1,%2 %3x%4] %5")
                         .arg(w.boundingBox.x()).arg(w.boundingBox.y())
                         .arg(w.boundingBox.width()).arg(w.boundingBox.height())
                         .arg(w.text));
    lines.append(QStringLiteral("error=%1").arg(result.error));
    const QString report = lines.join(QLatin1Char('\n'));

    QTextStream out(stdout);
    out.setCodec("UTF-8");
    out << report << Qt::endl;

    QFile file(QDir::tempPath() + QStringLiteral("/mypin_ocr_test.log"));
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QTextStream stream(&file);
        stream.setCodec("UTF-8");
        stream << report << QLatin1Char('\n');
    }
    return result.success ? 0 : 1;
}

} // namespace

int main(int argc, char* argv[])
{
    // 在创建 QApplication 之前启用高 DPI 缩放与高分辨率图标。
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    // Qt5 默认把 150% 等分数缩放四舍五入为 200%，导致界面整体偏大；
    // 使用 PassThrough 保持系统实际缩放比例。
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("MyPin"));
    QCoreApplication::setApplicationName(QStringLiteral("MyPin"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));
    QApplication::setQuitOnLastWindowClosed(false);
    QApplication::setWindowIcon(mypin::theme::appIcon());

    QFont font(QStringLiteral("Microsoft YaHei UI"));
    font.setPointSize(8);
    app.setFont(font);

    mypin::Logger::instance().init(mypin::logDir());

    const int ocrTestIndex = app.arguments().indexOf(QStringLiteral("--ocr-test"));
    if (ocrTestIndex >= 0) {
        const QString a = app.arguments().value(ocrTestIndex + 1);
        const QString b = app.arguments().value(ocrTestIndex + 2);
        QString engine = QStringLiteral("rapidocr");
        QString image = a;
        if (a == QStringLiteral("rapidocr") || a == QStringLiteral("windows")) {
            engine = a;
            image = b;
        }
        return runOcrTest(engine, image);
    }

    if (app.arguments().contains(QStringLiteral("--selftest")))
        return mypin::Application::runSelfTest();

    // 无交互烟雾测试：初始化完整应用后短暂运行并退出。
    if (app.arguments().contains(QStringLiteral("--smoke"))) {
        mypin::Application controller;
        controller.start();
        QTimer::singleShot(1200, &app, &QCoreApplication::quit);
        const int code = app.exec();

        QFile file(QDir::tempPath() + QStringLiteral("/mypin_smoke.log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QTextStream stream(&file);
            stream << "smoke exit=" << code << '\n';
        }
        return code;
    }

    // 单实例：已有实例时激活后退出。
    QLocalSocket socket;
    socket.connectToServer(QStringLiteral("MyPin.Instance"));
    if (socket.waitForConnected(250)) {
        socket.write("activate");
        socket.waitForBytesWritten(250);
        return 0;
    }
    QLocalServer::removeServer(QStringLiteral("MyPin.Instance"));
    QLocalServer server;
    server.listen(QStringLiteral("MyPin.Instance"));

    mypin::Application controller;
    controller.start();
    return app.exec();
}
