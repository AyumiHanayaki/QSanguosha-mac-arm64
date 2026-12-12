#include "audio.h"
#include "settings.h"

// Qt Multimedia implementation of the Audio interface (replaces FMOD Ex,
// which has no build for current platforms). It mirrors the FMOD behaviour
// the game relied on:
//  - every play() starts a new "channel", so the same effect can overlap;
//  - play(file, false) is skipped while the last play of that file is running;
//  - effect volume is Config.EffectVolume at the moment play() is called;
//  - the background music loops forever; playBGM() does not stop a previous
//    BGM by itself (callers do that with stopBGM()), exactly as with FMOD;
//  - stop() stops every channel, BGM included;
//  - after quit() all calls are no-ops (FMOD calls failed on a NULL system).

#include <QAudioOutput>
#include <QCoreApplication>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QMediaPlayer>
#include <QPointer>
#include <QThread>
#include <QUrl>

namespace {

// FMOD_System_Init(System, 100, ...): at most 100 simultaneous channels.
const int MaxChannels = 100;

bool Initialized = false;
QList<QPointer<QMediaPlayer> > Channels;                // all live players, oldest first
QHash<QString, QPointer<QMediaPlayer> > LastEffectChannel; // per file, like Sound::channel
QPointer<QMediaPlayer> BGMChannel;

void releaseChannel(QMediaPlayer *player)
{
    Channels.removeAll(QPointer<QMediaPlayer>(player));
    player->deleteLater(); // the QAudioOutput is a child of the player
}

QMediaPlayer *createChannel(const QString &filename, float volume, int loops)
{
    if (Channels.size() >= MaxChannels) {
        // FMOD_CHANNEL_FREE reuses a channel when all are busy; drop the oldest.
        QPointer<QMediaPlayer> oldest = Channels.takeFirst();
        if (oldest) {
            oldest->stop();
            oldest->deleteLater();
        }
    }

    QMediaPlayer *player = new QMediaPlayer(qApp);
    QAudioOutput *output = new QAudioOutput(player);
    output->setVolume(volume);
    player->setAudioOutput(output);
    player->setLoops(loops);

    QObject::connect(player, &QMediaPlayer::mediaStatusChanged, player,
        [player](QMediaPlayer::MediaStatus status) {
            if (status == QMediaPlayer::EndOfMedia || status == QMediaPlayer::InvalidMedia)
                releaseChannel(player);
        });
    QObject::connect(player, &QMediaPlayer::errorOccurred, player,
        [player](QMediaPlayer::Error, const QString &) {
            releaseChannel(player);
        });

    Channels << player;
    player->setSource(QUrl::fromLocalFile(QFileInfo(filename).absoluteFilePath()));
    player->play();
    return player;
}

bool isPlaying(const QPointer<QMediaPlayer> &player)
{
    return player && player->playbackState() == QMediaPlayer::PlayingState;
}

// QMediaPlayer must live in the GUI thread; FMOD could be called from anywhere.
template <typename Func>
bool runInGuiThread(Func func)
{
    if (qApp == NULL || QThread::currentThread() == qApp->thread())
        return false;
    QMetaObject::invokeMethod(qApp, func, Qt::QueuedConnection);
    return true;
}

} // namespace

void Audio::init()
{
    Initialized = true;
}

void Audio::quit()
{
    if (runInGuiThread([] { Audio::quit(); })) return;
    if (!Initialized) return;

    foreach (const QPointer<QMediaPlayer> &player, Channels) {
        if (player) {
            player->stop();
            player->deleteLater();
        }
    }
    Channels.clear();
    LastEffectChannel.clear();
    BGMChannel = NULL;
    Initialized = false;
}

void Audio::play(const QString &filename, bool superpose)
{
    if (runInGuiThread([filename, superpose] { Audio::play(filename, superpose); })) return;
    if (!Initialized) return;

    if (!superpose && isPlaying(LastEffectChannel.value(filename)))
        return;

    LastEffectChannel[filename] = createChannel(filename, Config.EffectVolume, 1);
}

void Audio::stop()
{
    if (runInGuiThread([] { Audio::stop(); })) return;
    if (!Initialized) return;

    QList<QPointer<QMediaPlayer> > channels = Channels;
    foreach (const QPointer<QMediaPlayer> &player, channels) {
        if (player) {
            player->stop();
            releaseChannel(player);
        }
    }

    stopBGM();
}

void Audio::playBGM(const QString &filename)
{
    if (runInGuiThread([filename] { Audio::playBGM(filename); })) return;
    if (!Initialized) return;

    BGMChannel = createChannel(filename, 1.0f, QMediaPlayer::Infinite);
}

void Audio::setBGMVolume(float volume)
{
    if (runInGuiThread([volume] { Audio::setBGMVolume(volume); })) return;
    if (BGMChannel && BGMChannel->audioOutput())
        BGMChannel->audioOutput()->setVolume(volume);
}

void Audio::stopBGM()
{
    if (runInGuiThread([] { Audio::stopBGM(); })) return;
    if (BGMChannel) {
        BGMChannel->stop();
        releaseChannel(BGMChannel);
        BGMChannel = NULL;
    }
}

QString Audio::getVersion()
{
    // Shown in the "About fmod" dialog; the backend is now Qt Multimedia.
    return QString("Qt Multimedia %1").arg(qVersion());
}
