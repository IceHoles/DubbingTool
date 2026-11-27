#include "audioprocessor.h"

#include "appsettings.h"
#include "processmanager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QTextStream>
#include <QTimer>

AudioProcessor::AudioProcessor(IProcessRunner* runner, QObject* parent)
    : QObject(parent), m_runner(runner), m_progressTimer(new QTimer(this))
{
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
    if (m_progressTimer)
    {
        m_progressTimer->stop();
    }
    cleanupProgressFile();

    if (m_didLaunchNugen && m_manageNugenGui)
    {
        terminateNugenAmbProcess();
        m_didLaunchNugen = false;
    }

    if (m_ownsRunner && m_runner)
    {
        m_runner->killProcess();
    }
}

void AudioProcessor::cancel()
{
    if (m_progressTimer)
    {
        m_progressTimer->stop();
    }
    cleanupProgressFile();

    if (m_runner)
    {
        m_runner->killProcess();
    }

    if (m_didLaunchNugen && m_manageNugenGui)
    {
        terminateNugenAmbProcess();
        m_didLaunchNugen = false;
    }

    m_state = State::Idle;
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

QStringList AudioProcessor::buildConversionArgs(const QString& inputAudio, const QString& outputAudio,
                                                const QString& format, int bitrateKbps, const QString& progressLogPath)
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
    }
    else if (format.compare(QStringLiteral("flac"), Qt::CaseInsensitive) == 0)
    {
        args << QStringLiteral("-c:a") << QStringLiteral("flac");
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
    const QString ffprobePath = AppSettings::instance().ffprobePath();
    if (ffprobePath.isEmpty() || !m_runner)
    {
        return 0.0;
    }

    const QStringList ffprobeArgs = {QStringLiteral("-v"),           QStringLiteral("error"),
                                     QStringLiteral("-show_format"), QStringLiteral("-print_format"),
                                     QStringLiteral("json"),         audioPath};
    QByteArray jsonData;
    if (m_runner->executeAndWait(ffprobePath, ffprobeArgs, jsonData) && !jsonData.isEmpty())
    {
        const QJsonObject format = QJsonDocument::fromJson(jsonData).object()[QStringLiteral("format")].toObject();
        return format[QStringLiteral("duration")].toString().toDouble();
    }
    return 0.0;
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

    auto launchAmbCmd = [this, ambCmdPath, tempInputPath]()
    {
        if (m_state != State::Normalizing)
        {
            return;
        }
        emit logMessage(QStringLiteral("Запуск AMBCmd для обработки файла: ") + tempInputPath, LogCategory::APP);
        emit progressUpdated(-1, QStringLiteral("Нормализация аудиофайла"));
        m_runner->startProcess(ambCmdPath, {QStringLiteral("-a"), tempInputPath});
    };

    if (m_nugenLaunchDelayMs > 0)
    {
        QTimer::singleShot(m_nugenLaunchDelayMs, this, launchAmbCmd);
    }
    else
    {
        launchAmbCmd();
    }

    return true;
}

bool AudioProcessor::startConversion(const QString& inputAudio, const QString& outputAudio, const QString& format,
                                     int bitrateKbps)
{
    m_state = State::Converting;
    m_currentInputAudio = inputAudio;
    m_currentOutputAudio = outputAudio;

    emit logMessage(QStringLiteral("Определение длительности аудиофайла..."), LogCategory::APP);
    m_sourceAudioDurationS = probeAudioDuration(inputAudio);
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

    const QStringList args = buildConversionArgs(inputAudio, outputAudio, format, bitrateKbps, m_progressLogPath);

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
        return false;
    }

    return finalizeNugenFiles(inputWav, outputWav);
}

bool AudioProcessor::convertAudio(const QString& inputAudio, const QString& outputAudio, const QString& format,
                                  int bitrateKbps)
{
    if (!m_runner)
    {
        return false;
    }

    const QStringList args = buildConversionArgs(inputAudio, outputAudio, format, bitrateKbps);
    QByteArray output;
    return m_runner->executeAndWait(AppSettings::instance().ffmpegPath(), args, output);
}

void AudioProcessor::onProcessFinished(int exitCode)
{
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
    qint64 currentTimeUs = 0;
    while (!in.atEnd())
    {
        const QString line = in.readLine();
        if (line.startsWith(QStringLiteral("out_time_us=")))
        {
            currentTimeUs = line.split(QLatin1Char('=')).last().toLongLong();
        }
    }
    progressFile.close();

    const qint64 totalDurationUs = static_cast<qint64>(m_sourceAudioDurationS * 1000000.0);
    if (totalDurationUs > 0)
    {
        int percentage = static_cast<int>((currentTimeUs * 100) / totalDurationUs);
        percentage = qBound(0, percentage, 100);
        emit progressUpdated(percentage, QStringLiteral("Конвертация аудио"));
    }
}
