//
// Author: sora
// Mail: sora-wu@foxmail.com
//


#include <videoComp/playerController.h>
#include <videoComp/audioBufferDevice.h>
#include <videoComp/videoRenderAccess.h>
#include <DreamPlayer/DreamPlayerContext.h>

#include <QAudioSink>
#include <qcoreapplication.h>
#include <QMediaDevices>
#include <QFileInfo>
#include <QTimer>
#include <QDebug>

using namespace Dream;

namespace {
    QString formatTimeFromSeconds(int totalSeconds) {
        if (totalSeconds < 0) {
            return "00:00:00";
        }

        int hours = totalSeconds / 3600;
        int minutes = (totalSeconds % 3600) / 60;
        int seconds = totalSeconds % 60;

        QString formattedTime = QString("%1:%2:%3")
                                .arg(hours, 2, 10, QChar('0'))
                                .arg(minutes, 2, 10, QChar('0'))
                                .arg(seconds, 2, 10, QChar('0'));

        return formattedTime;
    }

    double roundToOneDecimal(double value) {
        return std::round(value * 10.0) / 10.0;
    }
}

PlayerController::PlayerController(QObject* parent) : QObject(parent) {
    player_ = DreamPlayerContext::createDreamPlayer();
    if (!player_) {
        qFatal() << "DreamPlayerContext::createDreamPlayer failed";
    }
    renderAccess_ = std::make_shared<VideoRenderAccess>(player_);
    const std::weak_ptr session = renderAccess_;
    player_->setOnPlaybackCompletedCallback([this, session](int errorCode) {
        QMetaObject::invokeMethod(this, [this, session, errorCode] {
            if (!player_ || !renderAccess_ || session.lock() != renderAccess_) {
                return;
            }
            onPlaybackCompleted(errorCode);
        }, Qt::QueuedConnection);
    });

    const QStringList argsList = QCoreApplication::arguments();
    const QString& url = argsList[1];
    open(url);

    QAudioFormat format;
    format.setSampleRate(AudioBufferDevice::SAMPLE_RATE);
    format.setChannelCount(AudioBufferDevice::CHANNEL_COUNT);
    format.setSampleFormat(QAudioFormat::Int16);
    QAudioDevice audioDevice = QMediaDevices::defaultAudioOutput();
    if (!audioDevice.isFormatSupported(format)) {
        qInfo() << "sample rate: " << format.sampleRate();
        qInfo() << "channel count: " << format.channelCount();
        qWarning() << "can not support this audio format or detect any audio device, will play without audio";

        player_->setMasterMode(SyncType::VideoMaster);
    }
    else {
        audioBufferDevice_ = new AudioBufferDevice(this);
        audioSink_ = new QAudioSink(audioDevice, format, this);
        audioBufferDevice_->setPlayer(player_);
        audioBufferDevice_->startPull();
        // 预缓存,这里的预缓存的等待时间需要和音频缓冲区大小适配，不能给出永远达不到的数据，否则必然打印prebuffer timeout
        if (!audioBufferDevice_->waitForBuffered(std::chrono::milliseconds(100))) {
            qWarning() << "prebuffer timeout";
        }
        audioSink_->setBufferSize(DreamPlayerContext::AUDIO_BUFFER_SIZE);
        audioSink_->start(audioBufferDevice_);
    }

    player_->setOnSeekCallback([this, session](uint32_t serial) {
        QMetaObject::invokeMethod(this, [this, session, serial] {
            if (!player_ || !renderAccess_ || session.lock() != renderAccess_) {
                return;
            }
            if (audioBufferDevice_) {
                audioBufferDevice_->onSeek(serial);
            }
            renderAccess_->setSerial(serial);
            seekActive_ = false;
        }, Qt::QueuedConnection);
    });

    timer_ = new QTimer(this);
    connect(timer_, &QTimer::timeout, this, &PlayerController::onTimerUpdate);
    timer_->start(250);

    duration_ = player_->getDuration();
    progressText_ = QString("%1/%2").arg(formatTimeFromSeconds(0), formatTimeFromSeconds(duration_));
}

PlayerController::~PlayerController() {
    stop();
}

QString PlayerController::mediaName() const {
    return mediaName_;
}

QString PlayerController::progressText() const {
    return progressText_;
}

bool PlayerController::isPlaying() const {
    // 在完成回调里，QML机制会调用到这，这时候player_可能被销毁
    return player_ && player_->isPlaying();
}

uint32_t PlayerController::volume() const {
    return volume_;
}

uint32_t PlayerController::duration() const {
    return duration_;
}

double PlayerController::speed() const {
    return speed_;
}

void PlayerController::setSpeed(double speed) {
    if (!player_) {
        return;
    }
    if (speed_ != speed) {
        speed_ = roundToOneDecimal(speed);
        qInfo() << "speed:" << speed_;
        player_->setSpeed(speed);
        emit speedChanged();
    }
}

uint32_t PlayerController::currentProgress() const {
    return currentProgress_;
}

void PlayerController::setCurrentProgress(uint32_t newCurrentProgress) {
    if (currentProgress_ == newCurrentProgress) {
        return;
    }

    qInfo() << "new currentProgress" << newCurrentProgress;
    currentProgress_ = newCurrentProgress;
    emit currentProgressChanged();
}

void PlayerController::open(const QString& path) {
    if (!player_) {
        return;
    }
    if (!player_->open(path.toLocal8Bit().constData())) {
        qFatal() << "open file failed, path:" << path;
    }

    const QFileInfo fileInfo(path);
    mediaName_ = fileInfo.fileName();
    seekTarget_ = player_->getCurrentTime();
}

void PlayerController::play() {
    if (!player_) {
        return;
    }
    player_->play();
    if (audioBufferDevice_) {
        audioBufferDevice_->play();
    }
    emit isPlayingChanged();
}

void PlayerController::pause() {
    if (!player_) {
        return;
    }
    player_->pause();
    if (audioBufferDevice_) {
        audioBufferDevice_->pause();
    }

    emit isPlayingChanged();
}

void PlayerController::togglePlay() {
    if (!player_) {
        return;
    }

    player_->isPlaying() ? pause() : play();
}

void PlayerController::seek(int second, bool isRelative) {
    if (!player_) {
        return;
    }

    if (seekActive_) {
        return;
    }

    seekTarget_ = player_->getCurrentTime();
    play();

    double duration = player_->getDuration();
    seekTarget_ = std::clamp(seekTarget_ + second, 0.0, duration);
    if (!isRelative) {
        seekTarget_ = second;
    }
    seekActive_ = true;
    player_->seek(seekTarget_);

    const uint32_t targetProgress = static_cast<uint32_t>(seekTarget_);
    if (currentProgress_ != targetProgress) {
        currentProgress_ = targetProgress;
        emit currentProgressChanged();
    }
}

void PlayerController::setVolume(uint32_t newVolume) {
    if (!audioBufferDevice_ || volume_ == newVolume) {
        return;
    }

    if (audioBufferDevice_) {
        audioBufferDevice_->setVolume(static_cast<float>(newVolume) / 100);
    }
    volume_ = newVolume;
    emit volumeChanged();
}

void PlayerController::stop() {
    if (!player_) {
        return;
    }

    // 替身
    DreamPlayer* player = player_;
    player_ = nullptr;

    renderAccess_->closeAndWait();
    renderAccess_.reset();
    emit videoSourceChanged();

    if (timer_) {
        timer_->stop();
        delete timer_;
        timer_ = nullptr;
    }
    seekActive_ = false;

    if (audioSink_) {
        audioSink_->stop();
        delete audioSink_;
        audioSink_ = nullptr;
    }

    if (audioBufferDevice_) {
        audioBufferDevice_->stopPull();
    }

    player->stop();

    delete audioBufferDevice_;
    audioBufferDevice_ = nullptr;

    if (player->isPlaying()) {
        emit isPlayingChanged();
    }

    DreamPlayerContext::destroyDreamPlayer(&player);
}

void PlayerController::onTimerUpdate() {
    if (!player_) {
        return;
    }

    const uint32_t cur = seekActive_ ? static_cast<uint32_t>(seekTarget_) : static_cast<uint32_t>(player_->getCurrentTime());
    QString newText = QString("%1/%2").arg(formatTimeFromSeconds(cur), formatTimeFromSeconds(duration_));

    if (progressText_ != newText) {
        progressText_ = newText;
        emit progressTextChanged();
    }

    if (player_ && !seekActive_ && currentProgress_ != cur) {
        currentProgress_ = cur;
        emit currentProgressChanged();
    }
}

// 因为是QueuedConnection回调，不能保证player_还存在，所以需要特判
void PlayerController::onPlaybackCompleted(int errorCode) {
    (void)errorCode;

    if (!player_) {
        emit isPlayingChanged();
        return;
    }

    onTimerUpdate();
    emit isPlayingChanged();
}
