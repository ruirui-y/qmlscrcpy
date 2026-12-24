#include <QtTest>
#include <QSemaphore>
#include <QTemporaryDir>
#include <thread>

#include "base/log.h"

namespace
{
QSemaphore entered;
QSemaphore resume;

void SlowOutput(QtMsgType, const QMessageLogContext &, const QString &text)
{
    if (text == QStringLiteral("block-output"))
    {
        entered.release();
        resume.tryAcquire(1, 3000);
    }
}
} // namespace

class LoggingTest : public QObject
{
    Q_OBJECT

private slots:
    void SlowOutputAndShutdown();
    void ConcurrentProducers();
};

void LoggingTest::SlowOutputAndShutdown()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto previous = qInstallMessageHandler(SlowOutput);
    qsc::base::Init({qsc::base::LogLevel::Info, dir.path(), 1});
    QElapsedTimer timer;
    timer.start();
    qInfo("block-output");
    const bool started = entered.tryAcquire(1, 2000);
    qInfo("queued-from-gui");
    const auto elapsed = timer.elapsed();
    QThread::msleep(100);
    resume.release();
    qsc::base::ShutdownLogging();
    qInstallMessageHandler(previous);
    QVERIFY(started);
    QVERIFY(elapsed < 2000);
    const auto timings = qsc::base::TakeLogTimings();
    QVERIFY(timings.output_us >= 80000);
    QCOMPARE(qsc::base::TakeLogTimings().output_us, 0);
    QByteArray contents;
    for (const auto &name : QDir(dir.path()).entryList(QDir::Files))
    {
        QFile file(dir.filePath(name));
        QVERIFY(file.open(QIODevice::ReadOnly));
        contents += file.readAll();
    }
    QVERIFY(contents.contains("[gui]"));
    QVERIFY(contents.contains("block-output"));
    QVERIFY(contents.indexOf("queued-from-gui") > contents.indexOf("block-output"));
}

void LoggingTest::ConcurrentProducers()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto previous = qInstallMessageHandler(SlowOutput);
    qsc::base::Init({qsc::base::LogLevel::Warning, dir.path(), 1});
    qInfo("below-threshold");
    auto send = [](int id)
    {
        for (int i = 0; i < 250; ++i)
        {
            qWarning("producer-%d-%d", id, i);
        }
    };
    std::thread first(send, 1);
    std::thread second(send, 2);
    first.join();
    second.join();
    qsc::base::ShutdownLogging();
    qsc::base::ShutdownLogging();
    qInstallMessageHandler(previous);
    QByteArray contents;
    for (const auto &name : QDir(dir.path()).entryList(QDir::Files))
    {
        QFile file(dir.filePath(name));
        QVERIFY(file.open(QIODevice::ReadOnly));
        contents += file.readAll();
    }
    QCOMPARE(contents.count("producer-"), 500);
    QVERIFY(!contents.contains("below-threshold"));
    QVERIFY(!contents.contains("[gui]"));
}

QTEST_GUILESS_MAIN(LoggingTest)
#include "tst_logging.moc"
