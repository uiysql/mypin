#pragma once

#include <QString>

namespace mypin {

// 应用运行期使用的全部路径集中定义，避免各模块自行拼接目录。
QString dataDir();
QString cacheDir();
QString logDir();
QString pinImageDir();
QString tempDir();
QString ensureDir(const QString& path);

} // namespace mypin
