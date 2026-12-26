#include "audioprocessor.h"

#include "appsettings.h"
#include "processmanager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QTextStream>
#include <QTimer>

AudioProcessor::AudioProcessor(IProcessRunner* runner, QObject* parent)
    : QObject(parent), m_runner(runner), m_nugenLaunchTimer(new QTimer(this)), m_progressTimer(new QTimer(this))
{
    m_nugenLaunchTimer->setSingleShot(true);
    connect(m_nugenLaunchTimer, &QTimer::timeout, this,
            [this]()
            {
                if (m_state != State::Normalizing)
                {
                    return;
                }
                emit logMessage(QStringLiteral("Запуск AMBCmd для обработки файла: ") + m_pendingTempInputPath,
                                LogCategory::APP);
                emit progressUpdated(-1, QStringLiteral("Нормализация аудиофайла"));
                m_runner->startProcess(m_pendingAmbCmdPath, {QStringLiteral("-a"), m_pendingTempInputPath});
            });

    if (!m_runner)
    {
        m_runner = new ProcessManager(this);
        m_ownsRunner = true;
    }

    connect(m_runner, &IProcessRunner::processFinished, this, &AudioProcessor::onProcessFinished);
    connect(m_runner, &IProcessRunner::processOutput, this, &AudioProcessor::onProcessOutput);
    connect(m_runner, &IProcessRunner::processStdErr, this, &AudioProcessor::onProcessOutput);

    connect(m_progressTimer, &QTimer::timeout, this, &AudioProcessor::onConversionProgress);
}

AudioProcessor::~AudioProcessor()
{
    if (m_nugenLaunchTimer)
    {
        m_nugenLaunchTimer->stop();
    }
    if (m_progressTimer)
    {
        m_progressTimer->stop();
    }
    if (m_ownsRunner && m_runner)
    {
        m_runner->killProcess();
    }
    cleanupProgressFile();

    if (m_didLaunchNugen && m_manageNugenGui)
    {
        terminateNugenAmbProcess();
        m_didLaunchNugen = false;
    }
}

void AudioProcessor::cancel()
{
    if (m_nugenLaunchTimer)
    {
        m_nugenLaunchTimer->stop();
    }
    if (m_progressTimer)
    {
        m_progressTimer->stop();
    }

    const bool wasNormalizing = (m_state == State::Normalizing);
    const QString origWav = m_originalWavPath;
    m_state = State::Idle;
    m_pendingAmbCmdPath.clear();
    m_pendingTempInputPath.clear();

    if (m_runner)
    {
        m_runner->killProcess();
    }
    cleanupProgressFile();

    if (m_didLaunchNugen && m_manageNugenGui)
    {
        terminateNugenAmbProcess();
        m_didLaunchNugen = false;
    }

    if (wasNormalizing && !origWav.isEmpty())
    {
        QFile::remove(getTempNugenWavPath(origWav));
        QFile::remove(getCorrectedNugenWavPath(origWav));
    }
}

QString AudioProcessor::getTempNugenWavPath(const QString& inputWav)
{
    const QFileInfo info(inputWav);
    return info.dir().filePath(QStringLiteral("temp_audio_for_nugen.wav"));
}

QString AudioProcessor::getCorrectedNugenWavPath(const QString& inputWav)
{
    const QFileInfo info(inputWav);
    return info.dir().filePath(QStringLiteral("temp_audio_for_nugen_corrected.wav"));
}

QString AudioProcessor::getFinalCorrectedWavPath(const QString& inputWav)
{
    const QFileInfo info(inputWav);
    return info.dir().filePath(info.completeBaseName() + QStringLiteral("_corrected.wav"));
}

bool AudioProcessor::prepareNugenFiles(const QString& inputWav, QString& tempInputWav)
{
    tempInputWav = getTempNugenWavPath(inputWav);
    if (QFile::exists(tempInputWav))
    {
        QFile::remove(tempInputWav);
    }
    return QFile::copy(inputWav, tempInputWav);
}

bool AudioProcessor::finalizeNugenFiles(const QString& inputWav, QString& finalWavPath, QString* errorString)
{
    const QString tempPath = getTempNugenWavPath(inputWav);
    const QString correctedTemp = getCorrectedNugenWavPath(inputWav);
    finalWavPath = getFinalCorrectedWavPath(inputWav);

    bool ok = false;
    if (QFileInfo::exists(correctedTemp))
    {
        if (QFile::exists(finalWavPath))
        {
            QFile::remove(finalWavPath);
        }
        if (QFile::rename(correctedTemp, finalWavPath))
        {
            ok = true;
        }
        else if (errorString)
        {
            *errorString = QStringLiteral("Не удалось переименовать нормализованный файл.");
        }
    }
    else if (errorString)
    {
        *errorString = QStringLiteral("Нормализованный файл не найден.");
    }

    QFile::remove(tempPath);
    QFile::remove(correctedTemp);
    return ok;
}

void AudioProcessor::terminateNugenAmbProcess()
{
    QProcess::execute(QStringLiteral("taskkill"), {QStringLiteral("/F"), QStringLiteral("/IM"),
                                                   QStringLiteral("NUGEN Audio AMB.exe"), QStringLiteral("/T")});
}

AudioProbeInfo AudioProcessor::probeAudioInfo(const QString& audioPath, IProcessRunner* runner)
{
    AudioProbeInfo info;
    const QString ffprobePath = AppSettings::instance().ffprobePath();
    if (ffprobePath.isEmpty() || !runner || audioPath.isEmpty())
    {
        return info;
    }

    const QStringList ffprobeArgs = {QStringLiteral("-v"),
                                     QStringLiteral("error"),
                                     QStringLiteral("-select_streams"),
                                     QStringLiteral("a:0"),
                                     QStringLiteral("-show_entries"),
                                     QStringLiteral("stream=codec_name,channels,sample_fmt,bits_per_raw_sample"),
                                     QStringLiteral("-show_entries"),
                                     QStringLiteral("format=duration"),
                                     QStringLiteral("-print_format"),
                                     QStringLiteral("json"),
                                     audioPath};
    QByteArray jsonData;
    if (runner->executeAndWait(ffprobePath, ffprobeArgs, jsonData) && !jsonData.isEmpty())
    {
        const QJsonObject root = QJsonDocument::fromJson(jsonData).object();
        const QJsonObject format = root[QStringLiteral("format")].toObject();
        const QJsonValue durVal = format[QStringLiteral("duration")];
        info.durationSec = durVal.isString() ? durVal.toString().toDouble() : durVal.toDouble();

        const QJsonArray streams = root[QStringLiteral("streams")].toArray();
        if (!streams.isEmpty())
        {
            const QJsonObject stream = streams.first().toObject();
            info.codecName = stream[QStringLiteral("codec_name")].toString();
            info.channels = stream[QStringLiteral("channels")].toInt();
            info.sampleFmt = stream[QStringLiteral("sample_fmt")].toString();
            const QJsonValue bitsVal = stream[QStringLiteral("bits_per_raw_sample")];
            info.bitsPerRawSample = bitsVal.isString() ? bitsVal.toString().toInt() : bitsVal.toInt();
        }
    }
    return info;
}

QStringList AudioProcessor::buildConversionArgs(const QString& inputAudio, const QString& outputAudio,
                                                const QString& format, int bitrateKbps, const QString& progressLogPath,
                                                int channels, int sampleRate)
{
    QStringList args;
    args << QStringLiteral("-y") << QStringLiteral("-i") << inputAudio;

    if (format.compare(QStringLiteral("aac"), Qt::CaseInsensitive) == 0)
    {
        if (AppSettings::instance().hasAacAtCodec())
        {
            args << QStringLiteral("-c:a") << QStringLiteral("aac_at");
        }
        else
        {
            args << QStringLiteral("-c:a") << QStringLiteral("aac");
        }
        args << QStringLiteral("-b:a") << QString::number(bitrateKbps) + QStringLiteral("k");
        if (channels > 0)
        {
            args << QStringLiteral("-ac") << QString::number(channels);
        }
        if (sampleRate > 0)
        {
            args << QStringLiteral("-ar") << QString::number(sampleRate);
        }
    }
    else if (format.compare(QStringLiteral("eac3"), Qt::CaseInsensitive) == 0)
    {
        args << QStringLiteral("-c:a") << QStringLiteral("eac3") << QStringLiteral("-b:a")
             << QString::number(bitrateKbps) + QStringLiteral("k") << QStringLiteral("-ac") << QStringLiteral("6")
             << QStringLiteral("-ar") << QStringLiteral("48000");
    }
    else if (format.compare(QStringLiteral("flac"), Qt::CaseInsensitive) == 0)
    {
        args << QStringLiteral("-c:a") << QStringLiteral("flac");
    }
    else if (format.compare(QStringLiteral("pcm_s24le"), Qt::CaseInsensitive) == 0)
    {
        args << QStringLiteral("-c:a") << QStringLiteral("pcm_s24le");
        if (channels > 0)
        {
            args << QStringLiteral("-ac") << QString::number(channels);
        }
        if (sampleRate > 0)
        {
            args << QStringLiteral("-ar") << QString::number(sampleRate);
        }
    }
    else if (format.compare(QStringLiteral("pcm_s16le"), Qt::CaseInsensitive) == 0 ||
             format.compare(QStringLiteral("pcm"), Qt::CaseInsensitive) == 0)
    {
        args << QStringLiteral("-c:a") << QStringLiteral("pcm_s16le");
        if (channels > 0)
        {
            args << QStringLiteral("-ac") << QString::number(channels);
        }
        if (sampleRate > 0)
        {
            args << QStringLiteral("-ar") << QString::number(sampleRate);
        }
    }

    if (!progressLogPath.isEmpty())
    {
        args << QStringLiteral("-progress") << QDir::toNativeSeparators(progressLogPath);
    }

    args << outputAudio;
    return args;
}

double AudioProcessor::probeAudioDuration(const QString& audioPath)
{
    return probeAudioInfo(audioPath, m_runner).durationSec;
}

void AudioProcessor::cleanupProgressFile()
{
    if (!m_progressLogPath.isEmpty())
    {
        QFile::remove(m_progressLogPath);
        m_progressLogPath.clear();
    }
}

bool AudioProcessor::startNormalization(const QString& inputWav)
{
    if (!inputWav.endsWith(QStringLiteral(".wav"), Qt::CaseInsensitive))
    {
        emit logMessage(QStringLiteral("Нормализация пропущена: файл не является WAV: ") + inputWav, LogCategory::APP,
                        LogLevel::Warning);
        return false;
    }

    const QString nugenPath = AppSettings::instance().nugenAmbPath();
    if (nugenPath.isEmpty())
    {
        emit logMessage(QStringLiteral("Нормализация пропущена: путь к NUGEN AMB не настроен."), LogCategory::APP);
        return false;
    }

    const QFileInfo nugenInfo(nugenPath);
    const QString ambCmdPath = nugenInfo.dir().filePath(QStringLiteral("AMBCmd.exe"));
    if (!QFileInfo::exists(ambCmdPath))
    {
        emit logMessage(QStringLiteral("Ошибка: AMBCmd.exe не найден. Нормализация пропущена."), LogCategory::APP,
                        LogLevel::Error);
        return false;
    }

    m_originalWavPath = inputWav;
    QString tempInputPath;
    if (!prepareNugenFiles(inputWav, tempInputPath))
    {
        emit logMessage(QStringLiteral("ОШИБКА: Не удалось скопировать аудиофайл для нормализации."), LogCategory::APP,
                        LogLevel::Error);
        return false;
    }

    emit logMessage(QStringLiteral("Аудиофайл скопирован в temp_audio_for_nugen.wav для безопасной обработки."),
                    LogCategory::APP);
    emit progressUpdated(-1, QStringLiteral("Запуск NUGEN Audio AMB"));

    m_state = State::Normalizing;
    if (m_manageNugenGui)
    {
        QProcess::startDetached(nugenPath);
        m_didLaunchNugen = true;
    }

    m_pendingAmbCmdPath = ambCmdPath;
    m_pendingTempInputPath = tempInputPath;

    if (m_nugenLaunchDelayMs > 0)
    {
        m_nugenLaunchTimer->start(m_nugenLaunchDelayMs);
    }
    else
    {
        emit logMessage(QStringLiteral("Запуск AMBCmd для обработки файла: ") + m_pendingTempInputPath,
                        LogCategory::APP);
        emit progressUpdated(-1, QStringLiteral("Нормализация аудиофайла"));
        m_runner->startProcess(m_pendingAmbCmdPath, {QStringLiteral("-a"), m_pendingTempInputPath});
    }

    return true;
}

bool AudioProcessor::startConversion(const QString& inputAudio, const QString& outputAudio, const QString& format,
                                     int bitrateKbps, int channels, int sampleRate)
{
    m_state = State::Converting;
    m_currentInputAudio = inputAudio;
    m_currentOutputAudio = outputAudio;

    emit logMessage(QStringLiteral("Определение длительности аудиофайла..."), LogCategory::APP);
    const AudioProbeInfo probeInfo = probeAudioInfo(inputAudio, m_runner);
    m_sourceAudioDurationS = probeInfo.durationSec;
    if (m_sourceAudioDurationS > 0.0)
    {
        emit logMessage(QStringLiteral("Длительность: %1 секунд.").arg(m_sourceAudioDurationS), LogCategory::APP);
    }
    else
    {
        emit logMessage(
            QStringLiteral("Предупреждение: не удалось определить длительность аудио. Прогресс не будет отображаться."),
            LogCategory::APP, LogLevel::Warning);
    }

    cleanupProgressFile();
    m_progressLogPath =
        QDir::temp().filePath(QStringLiteral("dt_audio_progress_%1.log").arg(QRandomGenerator::global()->generate()));

    const QStringList args =
        buildConversionArgs(inputAudio, outputAudio, format, bitrateKbps, m_progressLogPath, channels, sampleRate);

    emit progressUpdated(0, QStringLiteral("Конвертация аудио"));

    if (m_sourceAudioDurationS > 0.0)
    {
        m_progressTimer->start(500);
    }

    m_runner->startProcess(AppSettings::instance().ffmpegPath(), args);
    return true;
}

bool AudioProcessor::normalizeNugenAmb(const QString& inputWav, QString& outputWav)
{
    if (!inputWav.endsWith(QStringLiteral(".wav"), Qt::CaseInsensitive))
    {
        return false;
    }

    const QString nugenPath = AppSettings::instance().nugenAmbPath();
    if (nugenPath.isEmpty())
    {
        return false;
    }

    const QFileInfo nugenInfo(nugenPath);
    const QString ambCmdPath = nugenInfo.dir().filePath(QStringLiteral("AMBCmd.exe"));
    if (!QFileInfo::exists(ambCmdPath) || !m_runner)
    {
        return false;
    }

    QString tempInputPath;
    if (!prepareNugenFiles(inputWav, tempInputPath))
    {
        return false;
    }

    if (m_manageNugenGui)
    {
        QProcess::startDetached(nugenPath);
    }
    QByteArray output;
    const bool success = m_runner->executeAndWait(ambCmdPath, {QStringLiteral("-a"), tempInputPath}, output);
    if (m_manageNugenGui)
    {
        terminateNugenAmbProcess();
    }

    if (!success)
    {
        QFile::remove(tempInputPath);
        QFile::remove(getCorrectedNugenWavPath(inputWav));
        return false;
    }

    return finalizeNugenFiles(inputWav, outputWav);
}

bool AudioProcessor::convertAudio(const QString& inputAudio, const QString& outputAudio, const QString& format,
                                  int bitrateKbps, int channels, int sampleRate)
{
    if (!m_runner)
    {
        return false;
    }

    const QStringList args =
        buildConversionArgs(inputAudio, outputAudio, format, bitrateKbps, QString(), channels, sampleRate);
    QByteArray output;
    return m_runner->executeAndWait(AppSettings::instance().ffmpegPath(), args, output);
}

void AudioProcessor::onProcessFinished(int exitCode)
{
    if (m_runner != nullptr && m_runner->wasKilled())
    {
        return;
    }
    if (m_state == State::Normalizing)
    {
        if (m_didLaunchNugen && m_manageNugenGui)
        {
            emit logMessage(QStringLiteral("Закрытие NUGEN Audio AMB..."), LogCategory::APP);
            terminateNugenAmbProcess();
            m_didLaunchNugen = false;
        }

        m_state = State::Idle;
        QString finalPath;
        QString errorString;
        const bool ok = (exitCode == 0) && finalizeNugenFiles(m_originalWavPath, finalPath, &errorString);
        if (!ok)
        {
            if (exitCode != 0 && errorString.isEmpty())
            {
                errorString = QStringLiteral("код возврата AMBCmd: %1").arg(exitCode);
            }
            if (!m_originalWavPath.isEmpty())
            {
                QFile::remove(getTempNugenWavPath(m_originalWavPath));
                QFile::remove(getCorrectedNugenWavPath(m_originalWavPath));
            }
        }

        if (ok)
        {
            emit logMessage(QStringLiteral("Нормализованный файл сохранен как: ") + finalPath, LogCategory::APP);
            emit progressUpdated(100, QStringLiteral("Нормализация завершена"));
            emit normalizationFinished(true, finalPath);
        }
        else
        {
            emit logMessage(QStringLiteral("Нормализация не удалась: ") + errorString, LogCategory::APP,
                            LogLevel::Warning);
            emit progressUpdated(0, QStringLiteral("Нормализация отменена"));
            emit normalizationFinished(false, m_originalWavPath);
        }
    }
    else if (m_state == State::Converting)
    {
        m_progressTimer->stop();
        cleanupProgressFile();
        m_state = State::Idle;

        const bool ok = (exitCode == 0);
        if (ok)
        {
            emit logMessage(QStringLiteral("Конвертация аудио завершена: ") + m_currentOutputAudio, LogCategory::APP);
            emit progressUpdated(100, QStringLiteral("Конвертация завершена"));
            emit conversionFinished(true, m_currentOutputAudio);
        }
        else
        {
            emit logMessage(QStringLiteral("Ошибка конвертации аудио (код %1).").arg(exitCode), LogCategory::APP,
                            LogLevel::Error);
            emit progressUpdated(0, QStringLiteral("Ошибка"));
            emit conversionFinished(false, m_currentOutputAudio);
        }
    }
}

void AudioProcessor::onProcessOutput(const QString& text)
{
    if (m_state == State::Idle)
    {
        return;
    }
    if (!text.trimmed().isEmpty())
    {
        const LogCategory category = (m_state == State::Converting) ? LogCategory::FFMPEG : LogCategory::APP;
        emit logMessage(text.trimmed(), category);
    }
}

void AudioProcessor::onConversionProgress()
{
    if (m_progressLogPath.isEmpty())
    {
        return;
    }

    QFile progressFile(m_progressLogPath);
    if (!progressFile.open(QIODevice::ReadOnly))
    {
        return;
    }

    QTextStream in(&progressFile);
    qint64 currentTimeUs = -1;
    while (!in.atEnd())
    {
        const QString line = in.readLine();
        if (line.startsWith(QStringLiteral("out_time_us=")))
        {
            bool ok = false;
            const qint64 val = line.split(QLatin1Char('=')).last().trimmed().toLongLong(&ok);
            if (ok && val >= 0)
            {
                currentTimeUs = val;
            }
        }
    }
    progressFile.close();

    if (currentTimeUs < 0)
    {
        return;
    }

    const qint64 totalDurationUs = static_cast<qint64>(m_sourceAudioDurationS * 1000000.0);
    if (totalDurationUs > 0)
    {
        int percentage = static_cast<int>((currentTimeUs * 100) / totalDurationUs);
        percentage = qBound(0, percentage, 100);
        emit progressUpdated(percentage, QStringLiteral("Конвертация аудио"));
    }
}
