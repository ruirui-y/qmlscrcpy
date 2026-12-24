#include "base/log.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QWaitCondition>

#include <deque>
#include <thread>
#include <utility>

namespace qsc::base
{

Q_LOGGING_CATEGORY(lcInput, "qsc.input")
Q_LOGGING_CATEGORY(lcSession, "qsc.session")
Q_LOGGING_CATEGORY(lcStream, "qsc.stream")
Q_LOGGING_CATEGORY(lcApp, "qsc.app", QtInfoMsg)
Q_LOGGING_CATEGORY(lcRender, "qsc.render")

namespace
{

// 日志文件名前缀和日期格式，清理旧文件时按这个解析
const char *const kFilePrefix = "LOG_";
const char *const kFileSuffix = ".log";
const char *const kDateFormat = "yyyy_MM_dd";

// 队列锁只保护消息移交和计数，写文件与控制台回调都在锁外。
struct LogEntry
{
    QtMsgType type;
    QDateTime time;
    QString thread;
    QString message;
    QByteArray category;
    QByteArray file;
    QByteArray function;
    int line;
};

constexpr size_t kQueueLimit = 4096;
QMutex g_mutex;
QWaitCondition g_ready;
std::deque<LogEntry> g_pending;
std::thread g_writer;
bool g_running = false;
LogTimings g_timings;
quint64 g_omitted = 0;
thread_local bool g_in_writer = false;
LogConfig g_config;
QtMessageHandler g_previous = nullptr;                                                          // 原来的处理器，转发给它控制台照样有输出

// Qt 的 message type 转成日志里的级别名
const char *LevelName(QtMsgType type)
{
    switch (type)
    {
    case QtDebugMsg:
        return "DEBUG";
    case QtInfoMsg:
        return "INFO";
    case QtWarningMsg:
        return "WARN";
    case QtCriticalMsg:
        return "ERROR";
    case QtFatalMsg:
        return "FATAL";
    default:
        return "LOG";
    }
}

// Qt 的 message type 转成可比较的级别数值
int LevelValue(QtMsgType type)
{
    switch (type)
    {
    case QtDebugMsg:
        return static_cast<int>(LogLevel::Debug);
    case QtInfoMsg:
        return static_cast<int>(LogLevel::Info);
    case QtWarningMsg:
        return static_cast<int>(LogLevel::Warning);
    default:
        return static_cast<int>(LogLevel::Critical);
    }
}

// 线程标识：主线程写 gui，其它线程写线程 id 的十六进制
QString ThreadName()
{
    if (QCoreApplication::instance() != nullptr && QThread::currentThread() == QCoreApplication::instance()->thread())
    {
        return QStringLiteral("gui");
    }
    return QStringLiteral("t%1").arg(reinterpret_cast<quintptr>(QThread::currentThreadId()), 0, 16);
}

// 删掉比"今天 - keep_days"更老的日志；文件名解析不出日期的（用户自己放的文件）不动
void RemoveOldFiles(const QString &dir_path, int keep_days)
{
    if (keep_days <= 0)
    {
        return;
    }

    const QDate oldest_kept = QDate::currentDate().addDays(-keep_days);
    QDir dir(dir_path);                                                                         // remove 不是 const 成员，这里不能用 const 对象
    const QStringList names = dir.entryList(QStringList() << QStringLiteral("LOG_*.log"), QDir::Files);
    for (const QString &name : names)
    {
        // 从 LOG_2026_11_12.log 里截出 2026_11_12
        const QString date_text = name.mid(static_cast<int>(qstrlen(kFilePrefix)),
                                           static_cast<int>(qstrlen(kDateFormat)));
        const QDate file_date = QDate::fromString(date_text, QString::fromLatin1(kDateFormat));
        if (!file_date.isValid() || file_date >= oldest_kept)
        {
            continue;
        }
        dir.remove(name);
    }
}

// 保证当前打开的是"今天"那个文件；跨天就换一份，顺便清旧文件
void EnsureFile(QFile &file, QDate &file_date, const QDate &today)
{
    if (file.isOpen() && file_date == today)
    {
        return;
    }

    if (file.isOpen())
    {
        file.close();
    }

    const QDir dir(g_config.dir_path);
    QDir().mkpath(g_config.dir_path);
    RemoveOldFiles(g_config.dir_path, g_config.keep_days);

    const QString file_name = QStringLiteral("%1%2%3")
                                  .arg(QString::fromLatin1(kFilePrefix))
                                  .arg(today.toString(QString::fromLatin1(kDateFormat)))
                                  .arg(QString::fromLatin1(kFileSuffix));
    file.setFileName(dir.filePath(file_name));
    file_date = today;
    file.open(QIODevice::WriteOnly | QIODevice::Append);
}

// 先按生产线程的时刻写入文件，再转发给原处理器。后者也可能等待调试器或控制台。
void WriteBatch(QFile &file, QDate &date, const std::deque<LogEntry> &batch)
{
    QElapsedTimer timer;
    timer.start();
    if (!g_config.dir_path.isEmpty())
    {
        for (const auto &entry : batch)
        {
            if (LevelValue(entry.type) < static_cast<int>(g_config.level))
            {
                continue;
            }
            EnsureFile(file, date, entry.time.date());
            if (file.isOpen())
            {
                const auto line = QStringLiteral("%1 %2 [%3] %4 %5\n")
                                      .arg(entry.time.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")))
                                      .arg(QString::fromLatin1(LevelName(entry.type)), -5)
                                      .arg(entry.thread)
                                      .arg(QString::fromLatin1(entry.category), -12)
                                      .arg(entry.message);
                file.write(line.toUtf8());
            }
        }
        if (file.isOpen())
        {
            file.flush();
        }
    }
    const auto file_us = timer.nsecsElapsed() / 1000;
    if (g_previous)
    {
        for (const auto &entry : batch)
        {
            const QMessageLogContext context(entry.file.isNull() ? nullptr : entry.file.constData(), entry.line,
                                             entry.function.isNull() ? nullptr : entry.function.constData(),
                                             entry.category.constData());
            g_previous(entry.type, context, entry.message);
        }
    }
    const auto output_us = timer.nsecsElapsed() / 1000 - file_us;
    QMutexLocker locker(&g_mutex);
    g_timings.file_us = qMax(g_timings.file_us, file_us);
    g_timings.output_us = qMax(g_timings.output_us, output_us);
}

void WriterLoop()
{
    g_in_writer = true;
    QFile file;
    QDate date;
    std::deque<LogEntry> batch;
    for (;;)
    {
        {
            QMutexLocker locker(&g_mutex);
            while (g_running && g_pending.empty())
            {
                g_ready.wait(&g_mutex);
            }
            if (g_pending.empty())
            {
                break;
            }
            batch.swap(g_pending);
            if (g_omitted)
            {
                batch.push_back({QtWarningMsg, QDateTime::currentDateTime(), QStringLiteral("log"),
                                 QStringLiteral("[log] 队列已满，省略 %1 条消息").arg(g_omitted),
                                 "default", {}, {}, 0});
                g_omitted = 0;
            }
        }
        WriteBatch(file, date, batch);
        batch.clear();
    }
}

void MessageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (g_in_writer || message == QStringLiteral("QObject::disconnect: Unexpected nullptr parameter"))
    {
        return;
    }
    // QMessageLogContext 里的指针可能只活到本次调用结束。
    LogEntry entry{type, QDateTime::currentDateTime(), ThreadName(), message,
                   context.category ? context.category : "default", context.file, context.function, context.line};
    QMutexLocker locker(&g_mutex);
    if (!g_running)
    {
        return;
    }
    // 给告警和错误预留空间，逐帧追踪刷屏时仍能看到出错原因。
    constexpr size_t kReserved = 64;
    const size_t limit = type == QtInfoMsg || type == QtDebugMsg ? kQueueLimit - kReserved : kQueueLimit;
    if (g_pending.size() >= limit && type != QtFatalMsg)
    {
        ++g_omitted;
        return;
    }
    g_pending.push_back(std::move(entry));
    if (g_pending.size() == 1)
    {
        g_ready.wakeOne();
    }
    if (type == QtFatalMsg)
    {
        // Qt 在 handler 返回后立即终止进程。
        g_running = false;
        locker.unlock();
        g_writer.join();
    }
}

} // namespace

LogTimings TakeLogTimings()
{
    QMutexLocker locker(&g_mutex);
    const auto result = g_timings;
    g_timings = {};
    return result;
}

// 主线程在启动时安装，退出前先恢复原处理器，等待队列排空。
void Init(const LogConfig &config)
{
    ShutdownLogging();
    QMutexLocker locker(&g_mutex);
    g_config = config;
    g_timings = {};
    g_running = true;
    g_previous = qInstallMessageHandler(MessageHandler);
    g_writer = std::thread(WriterLoop);
}

void ShutdownLogging()
{
    QMutexLocker locker(&g_mutex);
    if (!g_running)
    {
        return;
    }
    qInstallMessageHandler(g_previous);
    g_running = false;
    g_ready.wakeOne();
    locker.unlock();
    g_writer.join();
}

// 配置里的字符串转成日志级别
LogLevel ParseLevel(const QString &text)
{
    const QString lowered = text.trimmed().toLower();
    if (lowered == QStringLiteral("debug"))
    {
        return LogLevel::Debug;
    }
    if (lowered == QStringLiteral("warning") || lowered == QStringLiteral("warn"))
    {
        return LogLevel::Warning;
    }
    if (lowered == QStringLiteral("critical") || lowered == QStringLiteral("error"))
    {
        return LogLevel::Critical;
    }
    return LogLevel::Info;
}

} // namespace qsc::base
