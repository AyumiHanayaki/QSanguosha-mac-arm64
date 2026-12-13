// Headless AI-vs-AI simulation harness (bug hunting only, QSGS_SIM_HARNESS).
//
//   QSanguosha -sim --mode 08p --seed 1000 --count 10 [--timeout 300]
//              [--gs-rate 0.0] [--turn-cap 400] [--hegemony] [--2nd]
//              [--all-packages]
//
// Runs <count> complete games one after another in this process, all seats
// robots, game seed = seed, seed+1, ... Every game prints machine-readable
// lines starting with "SIM " on stdout (flushed immediately) so a driver can
// attribute any later crash/sanitizer report to the game that was running.
//
// The game is driven by the real Room / RoomThread / AI code, exactly like
// the standalone server; the harness only creates the room, fills it with
// robots, zeroes the AI delay and the start countdown, and waits.

#ifdef QSGS_SIM_HARNESS

#include "simharness.h"
#include "engine.h"
#include "settings.h"
#include "room.h"
#include "roomthread.h"
#include "serverplayer.h"
#include "skill.h"
#include "clientstruct.h"
#include "standard.h"
#include "qt6compat.h"
#include "mainwindow.h"
#include "server.h"
#include "client.h"
#include "clientplayer.h"

#include <QTimer>
#include <QRegularExpression>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QMutex>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <csignal>
#include <execinfo.h>
#include <QHash>
#include "lua.hpp"

namespace {

QMutex g_outMutex;

void out(const QString &line)
{
    QMutexLocker locker(&g_outMutex);
    QByteArray b = line.toUtf8();
    fwrite(b.constData(), 1, b.size(), stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

struct SimState {
    std::atomic<int> turns{0};
    std::atomic<int> gsFinished{0};      // GodSalvation uses that finished resolving
    std::atomic<int> gsForced{0};        // ... of which forced (virtual card)
    std::atomic<int> gsGiven{0};         // real GodSalvation cards handed to a player
    std::atomic<int> gsRecover{0};       // HpRecover events caused by GodSalvation
    std::atomic<int> luaErrors{0};
    std::atomic<qint64> lastProgressMs{0};
    std::atomic<bool> finished{false};
    double gsRate = 0.0;
    int turnCap = 400;
    QString winner;
    QString currentGeneral;
    QMutex mutex;
};

SimState *g_state = nullptr;
Room *g_room = nullptr;          // the room of the game in progress (-sim)
QElapsedTimer g_clock;

// Global, invisible trigger skill: counts GodSalvation resolutions and, in
// the GodSalvation subset, makes it occur far more often than by chance.
class SimMonitor : public TriggerSkill
{
public:
    SimMonitor() : TriggerSkill("#qsgs_sim_monitor")
    {
        events << TurnStart << EventPhaseStart << CardFinished << HpRecover;
        global = true;
    }

    int getPriority(TriggerEvent) const override
    {
        return -10;
    }

    bool trigger(TriggerEvent event, Room *room, ServerPlayer *player, QVariant &data) const override
    {
        SimState *st = g_state;
        if (!st) return false;
        st->lastProgressMs = g_clock.elapsed();

        if (event == TurnStart) {
            int t = ++st->turns;
            {
                QMutexLocker locker(&st->mutex);
                st->currentGeneral = player ? player->getGeneralName() : QString();
            }
            if (t > st->turnCap) {
                out(QString("SIM TURNCAP turns=%1").arg(t));
                room->gameOver(".");
            }
        } else if (event == CardFinished) {
            CardUseStruct use = data.value<CardUseStruct>();
            if (use.card && use.card->isKindOf("GodSalvation")) {
                ++st->gsFinished;
                if (use.card->getSkillName(false) == "_qsgs_sim")
                    ++st->gsForced;
            }
        } else if (event == HpRecover) {
            RecoverStruct r = data.value<RecoverStruct>();
            if (r.card && r.card->isKindOf("GodSalvation"))
                ++st->gsRecover;
        } else if (event == EventPhaseStart) {
            if (st->gsRate > 0 && player && player->isAlive()
                && player->getPhase() == Player::Play
                && (qrand() % 10000) < int(st->gsRate * 10000)) {
                // Half the time hand the player a real GodSalvation from the
                // piles (the AI decides whether and when to use it, like the
                // user's game); otherwise force a virtual one right now.
                int give = -1;
                if (qrand() % 2 == 0) {
                    QList<int> ids = room->getDrawPile() + room->getDiscardPile();
                    foreach (int id, ids) {
                        if (Sanguosha->getEngineCard(id)->isKindOf("GodSalvation")) {
                            give = id;
                            break;
                        }
                    }
                }
                if (give != -1) {
                    ++st->gsGiven;
                    room->obtainCard(player, give, false);
                } else {
                    Card *gs = Sanguosha->cloneCard("god_salvation", Card::NoSuit, 0);
                    gs->setSkillName("_qsgs_sim");
                    room->useCard(CardUseStruct(gs, player, QList<ServerPlayer *>()));
                }
            }
        }
        return false;
    }
};

QString argValue(const QStringList &args, const QString &key, const QString &def)
{
    int i = args.indexOf(key);
    if (i >= 0 && i + 1 < args.length())
        return args.at(i + 1);
    return def;
}

// Room::writeToConsole() both emits room_message and qWarning()s the text,
// and the AI writes its role-evaluation trace through it on every intention
// update ("<general> <level> <role> L:<n> R:<n> ..."). That trace is normal
// upstream chatter, not an error; drop it so the logs stay readable.
bool isAiChatter(const QString &msg)
{
    static const QRegularExpression intention("^\\S+ -?\\d+ \\S+ L:-?\\d+ R:-?\\d+ ");
    return intention.match(msg).hasMatch() || msg.endsWith(" Modified Success!")
        || msg.contains(", Powered by Lua");
}

void messageHandler(QtMsgType type, const QMessageLogContext &, const QString &msg)
{
    // qDebug chatter (e.g. godLottery) is not interesting; keep the rest.
    if (type == QtDebugMsg || type == QtInfoMsg) return;
    if (type == QtWarningMsg && isAiChatter(msg)) return;
    const char *t = type == QtWarningMsg ? "WARNING" : type == QtCriticalMsg ? "CRITICAL" : "FATAL";
    out(QString("SIM QT %1 %2").arg(t, QString(msg).replace('\n', " | ")));

    // Where did it come from? The first few times per message: the C++ return
    // addresses (module+offset, resolve with addr2line) and, when raised on
    // the room thread, the Lua traceback of the room's Lua state.
    static QMutex btMutex;
    static QHash<QString, int> btCount;
    bool want;
    {
        QMutexLocker locker(&btMutex);
        want = ++btCount[msg] <= 3;
    }
    if (want) {
        void *frames[24];
        int n = backtrace(frames, 24);
        char **sym = backtrace_symbols(frames, n);
        QStringList fl;
        for (int i = 2; i < n && sym; i++) fl << QString::fromLocal8Bit(sym[i]);
        free(sym);
        out(QString("SIM QT CBT %1").arg(fl.join(" ; ")));
        Room *room = g_room;
        if (room && room->getThread() && QThread::currentThread() == room->getThread()) {
            lua_State *L = room->getLuaState();
            if (L && lua_checkstack(L, 4)) {
                luaL_traceback(L, L, nullptr, 0);
                out(QString("SIM QT LUABT %1").arg(QString::fromUtf8(lua_tostring(L, -1)).replace('\n', " | ")));
                lua_pop(L, 1);
            }
        }
    }
    if (type == QtFatalMsg) abort();
}

} // namespace

void qsgsSimSeedThread(const QObject *room, unsigned int salt)
{
    if (!room) return;
    QVariant v = room->property("sim_seed");
    if (!v.isValid()) return;
    unsigned int seed = v.toUInt() * 2654435761u + salt * 40503u;
    qsrand(seed);
    srand(seed); // Lua's math.random uses the C library rand()
}

static void applySimConfig(const QStringList &args, const QString &mode)
{
    qInstallMessageHandler(messageHandler);

    // --- configuration (in memory; the settings file is redirected by the driver)
    Config.GameMode = mode;
    Config.OriginAIDelay = 0;
    Config.AIDelay = 0;
    Config.AlterAIDelayAD = false;
    Config.AIDelayAD = 0;
    Config.CountDownSeconds = 0;
    Config.EnableAI = true;
    Config.RandomSeat = true;
    Config.EnableCheat = false;
    Config.FreeChoose = false;
    Config.SurrenderAtDeath = false;
    Config.EnableLuckCard = false;
    Config.Enable2ndGeneral = args.contains("--2nd");
    Config.EnableHegemony = args.contains("--hegemony");
    Config.EnableBasara = args.contains("--basara");
    if (Config.EnableHegemony) Config.Enable2ndGeneral = true;
    if (args.contains("--all-packages")) {
        // All general packages on. Mode-specific card packs (3v3/1v1/boss)
        // stay out of normal modes; the engine adds them itself where needed.
        Config.BanPackages = QStringList() << "test" << "GreenHand" << "GreenHandCard"
            << "Special3v3" << "Special1v1" << "BossMode" << "New3v3Card"
            << "New3v3_2013Card" << "New1v1Card";
        Config.setValue("BanPackages", Config.BanPackages);
    }
    // Outside -server, Engine::getBanPackages() reads the engine's own set,
    // which only the server dialog fills (Server::config). Mirror it here,
    // otherwise every package (test, GreenHand, mode card packs...) is on.
    foreach (const QString &pack, Config.BanPackages)
        Sanguosha->addBanPackage(pack);
    out(QString("SIM BANPACKAGES %1").arg(Sanguosha->getBanPackages().join("+")));
    ServerInfo.parse(Sanguosha->getSetupString());

    static SimMonitor *monitor = nullptr;
    if (!monitor) {
        monitor = new SimMonitor;
        Sanguosha->addSkills(QList<const Skill *>() << monitor);
    }

}

int qsgsRunSimulation()
{
    QStringList args = QCoreApplication::arguments();
    const QString mode = argValue(args, "--mode", "08p");
    const uint firstSeed = argValue(args, "--seed", "1").toUInt();
    const int count = argValue(args, "--count", "1").toInt();
    // --timeout: seconds without any game progress (trigger activity) before
    // the game counts as hung; --wall: hard cap on a whole game.
    const int timeoutSec = argValue(args, "--timeout", "120").toInt();
    const int wallSec = argValue(args, "--wall", "1800").toInt();
    const double gsRate = argValue(args, "--gs-rate", "0").toDouble();
    const int turnCap = argValue(args, "--turn-cap", "400").toInt();

    applySimConfig(args, mode);

    g_clock.start();
    out(QString("SIM PROCESS mode=%1 seed=%2 count=%3 gsrate=%4 pid=%5")
        .arg(mode).arg(firstSeed).arg(count).arg(gsRate).arg(getpid()));

    int exitCode = 0;
    for (int g = 0; g < count; g++) {
        const uint seed = firstSeed + g;
        SimState *st = new SimState;
        st->gsRate = gsRate;
        st->turnCap = turnCap;
        st->lastProgressMs = g_clock.elapsed();
        g_state = st;

        qsrand(seed * 2654435761u);
        srand(seed * 2654435761u);

        out(QString("SIM START seed=%1 mode=%2").arg(seed).arg(mode));
        QElapsedTimer gameClock;
        gameClock.start();

        Room *room = new Room(QCoreApplication::instance(), mode);
        if (!room->getLuaState()) {
            out(QString("SIM ERROR seed=%1 lua state failed").arg(seed));
            return 3;
        }
        room->setProperty("sim_seed", seed);
        room->setProperty("to_test", "qsgs_sim"); // no countdown, no delays
        g_room = room;

        QObject::connect(room, &Room::room_message, room, [st, seed](const QString &msg) {
            if (isAiChatter(msg)) return;
            ++st->luaErrors;
            out(QString("SIM ROOMMSG seed=%1 %2").arg(seed).arg(QString(msg).replace('\n', " | ")));
        }, Qt::DirectConnection);
        QObject::connect(room, &Room::game_over, room, [st](const QString &winner) {
            QMutexLocker locker(&st->mutex);
            st->winner = winner;
            st->finished = true;
        }, Qt::DirectConnection);

        room->addRobotCommand(nullptr, -1);
        if (!room->isFull()) {
            out(QString("SIM ERROR seed=%1 room not full").arg(seed));
            return 3;
        }
        // Mini scenarios are single-player puzzles: MiniSceneRule (GameStart)
        // rotates the seat list until a non-robot is first and spins forever
        // when every seat is a robot. Stand in for the human with an
        // auto-played seat, as a real player who pressed "trust" would be
        // (the -simgui path does the same via ClientInstance->trust()).
        if (mode.startsWith("_mini_"))
            room->getPlayers().first()->setState("trust");
        room->start();

        bool timedOut = false;
        while (!st->finished) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(2);
            qint64 elapsed = gameClock.elapsed();
            qint64 idle = g_clock.elapsed() - st->lastProgressMs.load();
            if (idle > qint64(timeoutSec) * 1000 || elapsed > qint64(wallSec) * 1000) {
                timedOut = true;
                break;
            }
        }

        // Let the game thread unwind after game_over.
        RoomThread *rt = room->getThread();
        if (!timedOut && rt && !rt->wait(30000)) timedOut = true;

        QString general;
        {
            QMutexLocker locker(&st->mutex);
            general = st->currentGeneral;
        }
        if (timedOut) {
            out(QString("SIM TIMEOUT seed=%1 mode=%2 ms=%3 turns=%4 idle_ms=%5 current=%6")
                .arg(seed).arg(mode).arg(gameClock.elapsed()).arg(st->turns.load())
                .arg(g_clock.elapsed() - st->lastProgressMs.load()).arg(general));
            exitCode = 124;
            // The game thread is stuck; leave it to the driver (stack dump), then exit.
            // Under a gdb-launched replay: stop here so gdb dumps every thread.
            if (args.contains("--trap-on-timeout")) {
                fflush(stdout);
                raise(SIGTRAP);
            }
            if (args.contains("--hold-on-timeout")) {
                out("SIM HOLDING");
                QThread::sleep(60);
            }
            fflush(stdout);
            _exit(exitCode);
        }

        QStringList generals;
        foreach (ServerPlayer *p, room->getPlayers()) {
            QString gen = p->getGeneralName();
            if (p->getGeneral2()) gen += "/" + p->getGeneral2Name();
            generals << QString("%1:%2:%3").arg(gen, p->getRole(), p->isAlive() ? "alive" : "dead");
        }
        out(QString("SIM END seed=%1 mode=%2 winner=%3 turns=%4 ms=%5 gs=%6 gs_forced=%7 gs_given=%8 gs_recover=%9 roommsg=%10 players=%11")
            .arg(seed).arg(mode).arg(st->winner).arg(st->turns.load()).arg(gameClock.elapsed())
            .arg(st->gsFinished.load()).arg(st->gsForced.load()).arg(st->gsGiven.load())
            .arg(st->gsRecover.load()).arg(st->luaErrors.load()).arg(generals.join(",")));

        // Like the real server, finished rooms are not deleted (their thread
        // stays parked); g_state is leaked on purpose for the same reason.
        g_state = nullptr;
        g_room = nullptr;
    }
    out("SIM PROCESS DONE");
    fflush(stdout);
    _exit(exitCode); // skip global destructors (rooms are still parked)
}

// ------------------------------------------------------------------ -simgui
void qsgsStartSimulationGui(MainWindow *mainWindow)
{
    QStringList args = QCoreApplication::arguments();
    const QString mode = argValue(args, "--mode", "08p");
    const uint seed = argValue(args, "--seed", "1").toUInt();
    // --timeout: seconds without any game progress (trigger activity) before
    // the game counts as hung; --wall: hard cap on a whole game.
    const int timeoutSec = argValue(args, "--timeout", "120").toInt();
    const int wallSec = argValue(args, "--wall", "1800").toInt();
    const double gsRate = argValue(args, "--gs-rate", "0").toDouble();
    const int turnCap = argValue(args, "--turn-cap", "400").toInt();
    const ushort port = ushort(argValue(args, "--port", "29527").toUInt());

    applySimConfig(args, mode);
    Config.ServerPort = port;
    Config.setValue("ServerPort", port);
    Config.HostAddress = QString("127.0.0.1:%1").arg(port);
    Config.EnableBgMusic = false;
    Config.EnableEffects = false;
    Config.EnableLastWord = false;
    ServerInfo.parse(Sanguosha->getSetupString());

    qsrand(seed * 2654435761u);
    srand(seed * 2654435761u);

    g_clock.start();
    SimState *st = new SimState;
    st->gsRate = gsRate;
    st->turnCap = turnCap;
    st->lastProgressMs = g_clock.elapsed();
    g_state = st;

    out(QString("SIM PROCESS gui mode=%1 seed=%2 gsrate=%3 pid=%4").arg(mode).arg(seed).arg(gsRate).arg(getpid()));
    out(QString("SIM START seed=%1 mode=%2").arg(seed).arg(mode));

    Server *server = new Server(mainWindow);
    if (!server->listen()) {
        out(QString("SIM ERROR seed=%1 server listen failed on port %2").arg(seed).arg(port));
        fflush(stdout);
        _exit(3);
    }
    Room *room = server->findChild<Room *>();
    if (!room) {
        out(QString("SIM ERROR seed=%1 no room").arg(seed));
        _exit(3);
    }
    room->setProperty("sim_seed", seed);
    room->setProperty("to_test", "qsgs_sim");
    // Client::gameOver() disconnects from the server by design; with nobody
    // left online, Room::reportDisconnection() reports it and emits a second
    // game_over(""). Neither is an error, and the second must not overwrite
    // the real winner.
    const QString disconnected = Room::tr("disconnected");
    QObject::connect(room, &Room::room_message, room, [st, seed, disconnected](const QString &msg) {
        if (isAiChatter(msg)) return;
        if (st->finished && msg.endsWith(disconnected)) return;
        ++st->luaErrors;
        out(QString("SIM ROOMMSG seed=%1 %2").arg(seed).arg(QString(msg).replace('\n', " | ")));
    }, Qt::DirectConnection);
    QObject::connect(room, &Room::game_over, room, [st](const QString &winner) {
        QMutexLocker locker(&st->mutex);
        if (st->finished) return;
        st->winner = winner;
        st->finished = true;
    }, Qt::DirectConnection);

    mainWindow->startConnection();

    QElapsedTimer *gameClock = new QElapsedTimer;
    gameClock->start();
    QTimer *poll = new QTimer(mainWindow);
    QObject::connect(poll, &QTimer::timeout, mainWindow, [=]() {
        static bool seated = false;
        static bool trusted = false;
        static qint64 finishedAt = -1;
        if (!seated && ClientInstance && Self && ClientInstance->getPlayerCount() >= 1) {
            seated = true;
            ClientInstance->addRobot(-1);   // fill the rest with robots; the room starts when full
        }
        // Auto-play the human seat only once the room thread runs, as the real
        // UI does (its trust button is enabled at game start). Before Room::run()
        // releases the players' SEMA_MUTEX, Room::trustCommand blocks the
        // server's (= this GUI process's) main thread forever.
        if (seated && !trusted && room->isRunning()) {
            trusted = true;
            ClientInstance->trust();
        }
        if (st->finished && finishedAt < 0)
            finishedAt = gameClock->elapsed();
        // give the client 3 s to render the end of the game (game-over dialog etc.)
        if (finishedAt >= 0 && gameClock->elapsed() - finishedAt > 3000) {
            QStringList generals;
            foreach (ServerPlayer *p, room->getPlayers()) {
                QString gen = p->getGeneralName();
                if (p->getGeneral2()) gen += "/" + p->getGeneral2Name();
                generals << QString("%1:%2:%3").arg(gen, p->getRole(), p->isAlive() ? "alive" : "dead");
            }
            out(QString("SIM END seed=%1 mode=%2 winner=%3 turns=%4 ms=%5 gs=%6 gs_forced=%7 gs_given=%8 gs_recover=%9 roommsg=%10 players=%11")
                .arg(seed).arg(mode).arg(st->winner).arg(st->turns.load()).arg(finishedAt)
                .arg(st->gsFinished.load()).arg(st->gsForced.load()).arg(st->gsGiven.load())
                .arg(st->gsRecover.load()).arg(st->luaErrors.load()).arg(generals.join(",")));
            out("SIM PROCESS DONE");
            fflush(stdout);
            _exit(0);
        }
        qint64 idle = g_clock.elapsed() - st->lastProgressMs.load();
        if (idle > qint64(timeoutSec) * 1000 || gameClock->elapsed() > qint64(wallSec) * 1000) {
            QString general;
            {
                QMutexLocker locker(&st->mutex);
                general = st->currentGeneral;
            }
            out(QString("SIM TIMEOUT seed=%1 mode=%2 ms=%3 turns=%4 idle_ms=%5 current=%6 seated=%7")
                .arg(seed).arg(mode).arg(gameClock->elapsed()).arg(st->turns.load())
                .arg(g_clock.elapsed() - st->lastProgressMs.load()).arg(general).arg(seated));
            // Under a gdb-launched replay: stop here so gdb dumps every thread.
            if (args.contains("--trap-on-timeout")) {
                fflush(stdout);
                raise(SIGTRAP);
            }
            if (args.contains("--hold-on-timeout")) {
                out("SIM HOLDING");
                QThread::sleep(60);
            }
            fflush(stdout);
            _exit(124);
        }
    });
    poll->start(50);
}

#endif // QSGS_SIM_HARNESS
