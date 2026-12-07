#pragma once

#include <QHash>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

class QThreadPool;

namespace mypin {

struct TaskSharedState;

// 任务上下文：长任务通过它轮询取消标记、上报进度。
class TaskContext
{
public:
    explicit TaskContext(std::shared_ptr<TaskSharedState> state);
    bool isCancelled() const;
    void setProgress(int percent, const QString& text = QString());

private:
    std::shared_ptr<TaskSharedState> m_state;
};

// 统一任务调度：线程池 + 取消 + 进度 + 错误汇总。
class TaskScheduler : public QObject
{
    Q_OBJECT
public:
    explicit TaskScheduler(QObject* parent = nullptr);

    quint64 submit(const QString& name, std::function<void(TaskContext&)> job);
    void cancel(quint64 id);
    bool isRunning(quint64 id) const;

    void reportProgress(quint64 id, int percent, const QString& text);
    void finishTask(quint64 id, bool success, const QString& error);

signals:
    void progress(quint64 id, int percent, const QString& text);
    void finished(quint64 id, bool success, const QString& error);

private:
    quint64 m_nextId = 1;
    QThreadPool* m_pool = nullptr;
    QHash<quint64, std::shared_ptr<TaskSharedState>> m_states;
};

} // namespace mypin
