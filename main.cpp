// ZOYI ZT703S/ZT706S PC GUI.
// Scaffolding + dark window. link toolbar, SCPI console, *IDN?.

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QMetaEnum>
#include <QMutex>
#include <QMutexLocker>
#include <QPalette>
#include <QSettings>
#include <QStyleFactory>
#include <QThread>
#include <QTimer>
#include <QtPlugin>

#include <algorithm>
#include <vector>

#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#endif

#include "ui/mainwindow.h"
#include "ui/theme.h"

namespace {

// --timing: where the GUI thread's time goes, per receiver class and event type. Self time:
// events sent from inside an event (a paint inside a repaint request) count for themselves.
class TimingApp : public QApplication {
public:
    using QApplication::QApplication;

    void startTiming()
    {
        m_on = true;
        m_clock.start();
        auto *t = new QTimer(this);
        t->setInterval(2000);
        connect(t, &QTimer::timeout, this, [this] { report(); });
        t->start();
    }

    bool notify(QObject *receiver, QEvent *event) override
    {
        if (!m_on || QThread::currentThread() != thread())
            return QApplication::notify(receiver, event);
        const QEvent::Type type = event->type();
        const char *cls = receiver->metaObject()->className();
        m_child.push_back(0);
        QElapsedTimer t;
        t.start();
        const bool r = QApplication::notify(receiver, event);
        const qint64 total = t.nsecsElapsed();
        const qint64 self = total - m_child.back();
        m_child.pop_back();
        if (!m_child.empty())
            m_child.back() += total;
        Stat &st = m_stats[QString::fromLatin1(cls) + QLatin1Char(' ')
                           + QString::fromLatin1(QMetaEnum::fromType<QEvent::Type>().valueToKey(type))];
        ++st.n;
        st.selfNs += self;
        st.maxNs = std::max(st.maxNs, self);
        return r;
    }

private:
    struct Stat {
        int n = 0;
        qint64 selfNs = 0, maxNs = 0;
    };

    void report()
    {
        const double span = m_clock.nsecsElapsed() / 1e6;
        m_clock.restart();
        std::vector<std::pair<QString, Stat>> v;
        for (auto it = m_stats.cbegin(); it != m_stats.cend(); ++it)
            v.emplace_back(it.key(), it.value());
        m_stats.clear();
        std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.second.selfNs > b.second.selfNs; });
        qint64 all = 0;
        for (const auto &e : v)
            all += e.second.selfNs;
        std::fprintf(stderr, "[timing] gui events %.1f s: %.0f%% of the GUI thread in events\n", span / 1e3,
                     100.0 * all / 1e6 / span);
        for (size_t i = 0; i < v.size() && i < 10; ++i) {
            const Stat &st = v[i].second;
            if (st.selfNs < 1000000)
                break;
            std::fprintf(stderr, "[timing]   %-48s %5d  self %7.1f ms (%3.0f%%)  avg %6.2f max %6.1f ms\n",
                         v[i].first.toLocal8Bit().constData(), st.n, st.selfNs / 1e6, 100.0 * st.selfNs / 1e6 / span,
                         st.selfNs / 1e6 / st.n, st.maxNs / 1e6);
        }
    }

    bool m_on = false;
    QElapsedTimer m_clock;
    std::vector<qint64> m_child; // time spent in nested events, per level
    QHash<QString, Stat> m_stats;
};

} // namespace

// Static Qt: pull the Windows platform plugin in. It is linked first in the
// Makefile link line; this reference is what loads it out of the archive.
// The Qt 5 build for Windows 7 links the shared official Qt instead.
#if defined(_WIN32) && !defined(ZOYI_SHARED_QT)
Q_IMPORT_PLUGIN(QWindowsIntegrationPlugin)
#endif

namespace {

// Dark palette matching the QSS theme.
QPalette darkPalette()
{
    QPalette p;
    const QColor bg     {QStringLiteral("#0b1120")}; // --bg
    const QColor panel  {QStringLiteral("#132034")}; // --panel
    const QColor panel2 {QStringLiteral("#0d1726")}; // --panel2
    const QColor fg     {QStringLiteral("#e2e8f0")}; // --fg
    const QColor dim    {QStringLiteral("#64748b")}; // --dim
    const QColor accent {QStringLiteral("#38bdf8")}; // --accent / --ch2

    p.setColor(QPalette::Window,          bg);
    p.setColor(QPalette::WindowText,      fg);
    p.setColor(QPalette::Disabled, QPalette::WindowText, dim);
    p.setColor(QPalette::Base,            panel2);
    p.setColor(QPalette::AlternateBase,   panel);
    p.setColor(QPalette::Text,            fg);
    p.setColor(QPalette::Disabled, QPalette::Text, dim);
    p.setColor(QPalette::Button,          panel);
    p.setColor(QPalette::ButtonText,      fg);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, dim);
    p.setColor(QPalette::ToolTipBase,     panel2);
    p.setColor(QPalette::ToolTipText,     fg);
    p.setColor(QPalette::Highlight,       accent);
    p.setColor(QPalette::HighlightedText, bg);
    p.setColor(QPalette::Link,            accent);
    p.setColor(QPalette::BrightText,      fg);
    return p;
}

} // namespace

namespace {

// -mwindows swallows Qt's warnings (they go to a nonexistent console), and
// they are exactly the evidence cross-thread and lifecycle bugs print
// ("Timers cannot be started from another thread" et al). Mirror every
// message to stderr and to %TEMP%\zoyi_gui-qt.log (macOS:
// ~/Library/Logs/io.github.fletto2.zoyi-gui/, where uninstallers find it).
QMutex g_msgMutex;

void logMessage(QtMsgType type, const QMessageLogContext &, const QString &message)
{
    QMutexLocker lock(&g_msgMutex);
    const char *tag = "msg";
    switch (type) {
    case QtDebugMsg:    tag = "debug"; break;
    case QtInfoMsg:     tag = "info";  break;
    case QtWarningMsg:  tag = "WARN";  break;
    case QtCriticalMsg: tag = "CRIT";  break;
    case QtFatalMsg:    tag = "FATAL"; break;
    }
    const QString line = QStringLiteral("[%1] qt-%2: %3\n")
                             .arg(QDateTime::currentDateTime()
                                      .toString(QStringLiteral("HH:mm:ss.zzz")),
                                  QLatin1String(tag), message);
#ifdef Q_OS_MACOS
    const QString dir = QDir::homePath() + QStringLiteral("/Library/Logs/io.github.fletto2.zoyi-gui");
    QDir().mkpath(dir);
#else
    const QString dir = QDir::tempPath();
#endif
    QFile f(dir + QStringLiteral("/zoyi_gui-qt.log"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        f.write(line.toUtf8());
    std::fputs(line.toLocal8Bit().constData(), stderr);
    if (type == QtFatalMsg)
        std::abort();
}

#ifdef _WIN32
// Crash dump: an unhandled fault writes %TEMP%\zoyi_gui-crash.dmp
// (MiniDumpNormal plus the thread list) and a line on stderr, so a crash
// outside gdb still leaves a stack to read. Open the dump with gdb or
// WinDbg next to build/zoyi_gui.exe (built with -g).
LONG WINAPI writeCrashDump(EXCEPTION_POINTERS *info)
{
    wchar_t dir[MAX_PATH];
    const DWORD len = GetTempPathW(MAX_PATH, dir);
    if (len == 0 || len > MAX_PATH - 20)
        return EXCEPTION_CONTINUE_SEARCH;
    wchar_t path[MAX_PATH];
    lstrcpyW(path, dir);
    lstrcatW(path, L"zoyi_gui-crash.dmp");
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei;
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = info;
        mei.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                          MINIDUMP_TYPE(MiniDumpNormal | MiniDumpWithThreadInfo),
                          &mei, nullptr, nullptr);
        CloseHandle(file);
    }
    std::fprintf(stderr, "! CRASH 0x%08lx at %p, dump in %%TEMP%%\\zoyi_gui-crash.dmp\n",
                 info->ExceptionRecord->ExceptionCode,
                 info->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

#ifdef Q_OS_MACOS
// Up to 0.1.28 the settings were in com.zoyi.zt703s.plist, which uninstallers
// do not connect with the app. Move them to the plist named after the bundle ID.
void moveOldSettings()
{
    QSettings old(QStringLiteral("zoyi"), QStringLiteral("zt703s"));
    old.setFallbacksEnabled(false); // only our keys, not the system-wide ones
    const QStringList keys = old.allKeys();
    if (keys.isEmpty())
        return;
    QSettings now;
    now.setFallbacksEnabled(false);
    for (const QString &key : keys)
        if (!now.contains(key))
            now.setValue(key, old.value(key));
    now.sync();
    if (now.status() == QSettings::NoError)
        old.clear();
}
#endif

} // namespace

int main(int argc, char **argv)
{
    // GUI-subsystem stderr is block-buffered when redirected: logs were
    // lost on every crash/kill. Unbuffered from the start.
    std::setvbuf(stderr, nullptr, _IONBF, 0);
#ifdef _WIN32
    SetUnhandledExceptionFilter(writeCrashDump);
#endif
    qInstallMessageHandler(logMessage);

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Qt 6 always scales for high DPI; Qt 5 only when asked.
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
    TimingApp app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("zt703s")); // settings key, kept from the old name
    QApplication::setOrganizationName(QStringLiteral("zoyi"));
#ifdef Q_OS_MACOS
    // Settings in io.github.fletto2.zoyi-gui.plist, matching Info.plist.in.
    QApplication::setApplicationName(QStringLiteral("zoyi-gui"));
    QApplication::setOrganizationDomain(QStringLiteral("fletto2.github.io"));
    moveOldSettings();
#endif
    // Fusion renders every QSS rule; the native Windows and macOS styles fight them.
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QApplication::setPalette(darkPalette());
    theme::loadFonts();
    QApplication::setFont(theme::sansFont());
    app.setStyleSheet(theme::stylesheet());

    // zoyi_gui [-v] [--timing] [--mcp[=PORT]] [COMxx | ws://host[:5026]/scpi | tcp://host[:5025] | ble://<addr-or-name>]
    // -v mirrors console traffic to stderr; --timing prints link and GUI timing to stderr every 2 s; --mcp starts the MCP server (default port 8765);
    // a serial port or wireless target auto-connects at startup.
    QString autoPort;
    bool verbose = false;
    bool timing = false;
    int mcpPort = 0;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("-v") || arg == QLatin1String("--verbose"))
            verbose = true;
        else if (arg == QLatin1String("--timing"))
            timing = true;
        else if (arg == QLatin1String("--mcp"))
            mcpPort = 8765;
        else if (arg.startsWith(QLatin1String("--mcp="))) {
            bool ok = false;
            const int port = arg.mid(6).toInt(&ok);
            mcpPort = ok && port > 0 && port < 65536 ? port : 8765;
            if (mcpPort != port)
                std::fprintf(stderr, "--mcp: bad port '%s', using 8765\n", argv[i] + 6);
        }
        else if (!arg.startsWith(QLatin1Char('-')))
            autoPort = arg;
    }

    if (timing)
        app.startTiming();
    MainWindow win(autoPort, verbose, mcpPort, timing);
    win.show();
    return app.exec();
}
