#include <cstring>

#include "mainwindow.h"
#include "settings.h"
#include "banpair.h"
#include "server.h"
#include "audio.h"
#include "serverplayer.h"
#include "engine.h"
#ifdef QSGS_SIM_HARNESS
#include "sim/simharness.h"
#endif

#if defined(WIN32) && defined(VS2010)
#include "breakpad/client/windows/handler/exception_handler.h"

using namespace google_breakpad;

static bool callback(const wchar_t *dump_path, const wchar_t *id,
    void *, EXCEPTION_POINTERS *,
    MDRawAssertionInfo *,
    bool succeeded) {
    if (succeeded)
        qWarning("Dump file created in %s, dump guid is %ws\n", dump_path, id);
    else
        qWarning("Dump failed\n");
    return succeeded;
}

int main(int argc, char *argv[]) {
    ExceptionHandler eh(L"./dmp", NULL, callback, NULL,
        ExceptionHandler::HANDLER_ALL);
#else
int main(int argc, char *argv[])
{
#endif
    if (argc > 1 && strcmp(argv[1], "-server") == 0) {
        new QCoreApplication(argc, argv);
#ifdef QSGS_SIM_HARNESS
    } else if (argc > 1 && strcmp(argv[1], "-sim") == 0) {
        new QCoreApplication(argc, argv);
#endif
    } else if (argc > 1 && strcmp(argv[1], "-manual") == 0) {
        new QCoreApplication(argc, argv);
        Sanguosha = new Engine(true);
        return 0;
    } else {
        new QApplication(argc, argv);
    }

    QCoreApplication::addLibraryPath(QCoreApplication::applicationDirPath() + "/plugins");

#ifdef Q_OS_MAC
    // Pin the name used by QStandardPaths::AppDataLocation so game records go
    // to ~/Library/Application Support/QSanguosha (no organizationName is set,
    // so no extra path component). QSettings uses explicit names in Settings.
    QCoreApplication::setApplicationName("QSanguosha");
#ifdef QT_NO_DEBUG
    {
        // Game data (lua/, image/, audio/, ...) lives in the bundle's
        // Contents/Resources; fall back to the old layout (data next to the
        // executable in Contents/MacOS) if it is not there.
        QDir resources(QCoreApplication::applicationDirPath() + "/../Resources");
        if (resources.exists("lua/config.lua"))
            QDir::setCurrent(resources.absolutePath());
        else
            QDir::setCurrent(QCoreApplication::applicationDirPath());
    }
#endif
#endif

#ifdef Q_OS_LINUX
    QDir dir(QString("lua"));
    if (dir.exists() && (dir.exists(QString("config.lua")))) {
        // things look good and use current dir
    } else {
        QDir::setCurrent(QCoreApplication::applicationFilePath().replace("games", "share"));
    }
#endif

    // initialize random seed for later use
    qsrand(QTime(0, 0, 0).secsTo(QTime::currentTime()));

    QTranslator qt_translator, translator;
    qt_translator.load("qt_zh_CN.qm");
    translator.load("sanguosha.qm");

    QCoreApplication::installTranslator(&qt_translator);
    QCoreApplication::installTranslator(&translator);

    Sanguosha = new Engine;
    Config.init();
    // -server/-sim run on a plain QCoreApplication: QApplication::setFont
    // there dereferences uninitialised GUI state and crashes under Qt 6.
    if (qobject_cast<QApplication *>(QCoreApplication::instance()))
        QApplication::setFont(Config.AppFont);
    BanPair::loadBanPairs();

#ifdef QSGS_SIM_HARNESS
    if (QCoreApplication::arguments().contains("-sim"))
        return qsgsRunSimulation();
#endif

    if (QCoreApplication::arguments().contains("-server")) {
        Server *server = new Server(QCoreApplication::instance());
        printf("Server is starting on port %u\n", Config.ServerPort);

        if (server->listen())
            printf("Starting successfully\n");
        else {
            delete server;
            printf("Starting failed!\n");
        }

        return QCoreApplication::exec();
    }

    QFile file("qss/sanguosha.qss");
    if (file.open(QIODevice::ReadOnly)) {
        QTextStream stream(&file);
        qApp->setStyleSheet(stream.readAll());
    }

#ifdef AUDIO_SUPPORT
    Audio::init();
#endif

    MainWindow *main_window = new MainWindow;

    Sanguosha->setParent(main_window);
    main_window->show();

#ifdef QSGS_SIM_HARNESS
    if (qApp->arguments().contains("-simgui"))
        qsgsStartSimulationGui(main_window);
#endif

    foreach (QString arg, qApp->arguments()) {
        if (arg.startsWith("-connect:")) {
            arg.remove("-connect:");
            Config.HostAddress = arg;
            Config.setValue("HostAddress", arg);

            main_window->startConnection();
            break;
        }
    }

    return qApp->exec();
}

