#include "infra/task_scheduler.h"

#include "infra/logger.h"

#include <QAtomicInt>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <QThreadPool>

#include <exception>

namespace mypin {

struct TaskSharedState {
    QAtomicInt cancelled { 0 };
    std::function<void(int, const QString&)> progress;
};

TaskContext::TaskContext(std::shared_ptr<TaskSharedState> state)
    : m_state(std::move(state))
{
}

bool TaskContext::isCancelled() const
{
    return m_state && m_state->cancelled.loadAcquire() != 0;
}

void TaskContext::setProgress(int percent, const QString& text)
{
    if (m_state && m_state->progress)
        m_state->progress(qBound(0, percent, 100), text);
}

namespace {

class TaskRunnable : public QRunnable
{
public:
    QString name;
    quint64 id = 0;
    std::shared_ptr<TaskSharedState> state;
    std::function<void(TaskContext&)> job;
    QPointer<TaskScheduler> scheduler;

    void run() override
    {
        bool success = true;
        QString error;
        try {
            TaskContext context(state);
            job(context);
        } catch (const std::exception& ex) {
            success = false;
            error = QString::fromLocal8Bit(ex.what());
        } catch (...) {
            success = false;
            error = QStringLiteral("未知错误");
        }

        if (state && state->cancelled.loadAcquire() != 0) {
            success = false;
            if (error.isEmpty())
                error = QStringLiteral("任务已取消");
        }

        Logger::info(QStringLiteral("task %1 [%2] %3%4")
                         .arg(id)
                         .arg(name)
                         .arg(success ? QStringLiteral("finished") : QStringLiteral("failed"))
                         .arg(error.isEmpty() ? QString() : QStringLiteral(": ") + error));

        if (scheduler) {
            TaskScheduler* target = scheduler.data();
            QMetaObject::invokeMethod(
                target,
                [target, taskId = id, success, error]() {
                    if (target)
                        target->finishTask(taskId, success, error);
                },
                Qt::QueuedConnection);
        }
    }
};

} // namespace

TaskScheduler::TaskScheduler(QObject* parent)
    : QObject(parent)
{
    // 使用独立线程池，避免阻塞界面线程。
    m_pool = new QThreadPool(this);
    m_pool->setMaxThreadCount(qMax(2, QThread::idealThreadCount() - 1));
    m_pool->setExpiryTimeout(30000);
    setObjectName(QStringLiteral("TaskScheduler"));
}

quint64 TaskScheduler::submit(const QString& name, std::function<void(TaskContext&)> job)
{
    const quint64 id = m_nextId++;
    auto state = std::make_shared<TaskSharedState>();
    state->progress = [q = QPointer<TaskScheduler>(this), id](int percent, const QString& text) {
        if (!q)
            return;
        TaskScheduler* target = q.data();
        QMetaObject::invokeMethod(
            target,
            [target, id, percent, text]() {
                if (target)
                    target->reportProgress(id, percent, text);
            },
            Qt::QueuedConnection);
    };

    auto* runnable = new TaskRunnable();
    runnable->name = name;
    runnable->id = id;
    runnable->state = state;
    runnable->job = std::move(job);
    runnable->scheduler = this;
    runnable->setAutoDelete(true);

    m_states.insert(id, state);
    m_pool->start(runnable);
    return id;
}

void TaskScheduler::cancel(quint64 id)
{
    auto it = m_states.find(id);
    if (it == m_states.end())
        return;
    it.value()->cancelled.storeRelease(1);
}

bool TaskScheduler::isRunning(quint64 id) const
{
    return m_states.contains(id);
}

void TaskScheduler::reportProgress(quint64 id, int percent, const QString& text)
{
    emit progress(id, percent, text);
}

void TaskScheduler::finishTask(quint64 id, bool success, const QString& error)
{
    m_states.remove(id);
    emit finished(id, success, error);
}

} // namespace mypin
