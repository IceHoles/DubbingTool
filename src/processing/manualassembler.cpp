#include "manualassembler.h"

#include "appsettings.h"
#include "assprocessor.h"
#include "audioprocessor.h"
#include "chapterhelper.h"
#include "mediaprobe.h"
#include "processmanager.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>

ManualAssembler::ManualAssembler(const QVariantMap& params, QObject* parent, IProcessRunner* processRunner)
    : QObject(parent), m_params(params), m_processRunner(processRunner)
{
    if (!m_processRunner)
    {
        m_processRunner = new ProcessManager(this);
        m_ownsProcessRunner = true;
    }

    m_audioProcessor = new AudioProcessor(m_processRunner, this);
    connect(m_audioProcessor, &AudioProcessor::logMessage, this, &ManualAssembler::logMessage);
    connect(m_audioProcessor, &AudioProcessor::progressUpdated, this, &ManualAssembler::progressUpdated);
    connect(m_audioProcessor, &AudioProcessor::normalizationFinished, this, &ManualAssembler::onNormalizationFinished,
            Qt::QueuedConnection);
    connect(m_audioProcessor, &AudioProcessor::conversionFinished, this, &ManualAssembler::onConversionFinished,
            Qt::QueuedConnection);

    connect(m_processRunner, &IProcessRunner::processOutput, this, &ManualAssembler::onProcessText);
    connect(m_processRunner, &IProcessRunner::processStdErr, this, &ManualAssembler::onProcessText);
    connect(m_processRunner, &IProcessRunner::processError, this,
            [this](const QString& error)
            {
                if ((m_processRunner != nullptr) && m_processRunner->wasKilled())
                {
                    return;
                }
                emit logMessage(error, LogCategory::APP, LogLevel::Error);
            });
    connect(m_processRunner, &IProcessRunner::processFinished, this, &ManualAssembler::onProcessFinished);
}

ManualAssembler::~ManualAssembler()
{
    cleanupTempFiles();
    if (m_processRunner && m_ownsProcessRunner)
    {
        m_processRunner->killProcess();
    }
}

void ManualAssembler::start()
{
    emit logMessage("--- Начало ручной сборки ---", LogCategory::APP);
    cleanupTempFiles();
    m_finishedEmitted = false;
    m_currentStep = Step::Idle;

    const bool tvoeMode = m_params.value(QStringLiteral("tvoeMode"), false).toBool();
    if (m_params["normalizeAudio"].toBool())
    {
        normalizeAudio();
    }
    else if (tvoeMode)
    {
        prepareTvoeAudioAndAssemble();
    }
    else if (m_params["convertAudio"].toBool())
    {
        convertAudio();
    }
    else
    {
        processSubtitlesAndAssemble();
    }
}

void ManualAssembler::normalizeAudio()
{
    m_currentStep = Step::NormalizingAudio;
    emit logMessage("Шаг 1: Нормализация аудио...", LogCategory::APP);
    emit progressUpdated(-1, "Нормализация аудио");

    const QString originalAudioPath = m_params["russianAudioPath"].toString();
    if (!m_audioProcessor->startNormalization(originalAudioPath))
    {
        if (m_params.value(QStringLiteral("tvoeMode"), false).toBool())
        {
            prepareTvoeAudioAndAssemble();
        }
        else if (m_params["convertAudio"].toBool())
        {
            convertAudio();
        }
        else
        {
            processSubtitlesAndAssemble();
        }
    }
}

void ManualAssembler::onNormalizationFinished(bool success, const QString& outputPath)
{
    Q_UNUSED(success);
    if (m_currentStep != Step::NormalizingAudio)
    {
        return;
    }

    m_params["russianAudioPath"] = outputPath;
    if (m_params.value(QStringLiteral("tvoeMode"), false).toBool())
    {
        prepareTvoeAudioAndAssemble();
    }
    else if (m_params["convertAudio"].toBool())
    {
        convertAudio();
    }
    else
    {
        processSubtitlesAndAssemble();
    }
}

void ManualAssembler::convertAudio()
{
    m_currentStep = Step::ConvertingAudio;
    emit logMessage("Шаг 2: Конвертация аудио...", LogCategory::APP);

    const QString audioPath = m_params["russianAudioPath"].toString().trimmed();
    if (audioPath.isEmpty())
    {
        emit logMessage(QStringLiteral("Русское аудио не указано — конвертация пропущена."), LogCategory::APP);
        processSubtitlesAndAssemble();
        return;
    }
    const QString targetFormat = m_params.value("convertAudioFormat", QStringLiteral("aac")).toString();
    if ((targetFormat == QLatin1String("eac3") || targetFormat == QLatin1String("auto")) &&
        audioPath.endsWith(QLatin1String(".eac3"), Qt::CaseInsensitive))
    {
        emit logMessage(QStringLiteral("Аудио уже в формате E-AC-3, конвертация пропущена."), LogCategory::APP);
        processSubtitlesAndAssemble();
        return;
    }
    const AudioProbeInfo info = AudioProcessor::probeAudioInfo(audioPath, m_processRunner);

    QString effectiveFormat = targetFormat;
    int bitrateKbps = AppSettings::kDefaultAudioBitrateKbps;
    int channels = 0;
    int sampleRate = 0;

    if (targetFormat == QLatin1String("auto"))
    {
        if (info.isPcm6Channel())
        {
            effectiveFormat = QStringLiteral("eac3");
            bitrateKbps = AppSettings::kDefaultEac3BitrateKbps;
            emit logMessage(QStringLiteral("Обнаружен 6-канальный PCM — кодирование для MKV в E-AC-3 5.1 640 kbps."),
                            LogCategory::APP);
        }
        else
        {
            effectiveFormat = QStringLiteral("aac");
            bitrateKbps = AppSettings::kDefaultAudioBitrateKbps;
            channels = 2;
            sampleRate = 48000;
        }
    }
    else if (targetFormat == QLatin1String("eac3"))
    {
        if (info.isPcm6Channel())
        {
            effectiveFormat = QStringLiteral("eac3");
            bitrateKbps = AppSettings::kDefaultEac3BitrateKbps;
        }
        else
        {
            const QString codecDesc = info.codecName.isEmpty() ? QStringLiteral("неизвестно") : info.codecName;
            emit logMessage(QStringLiteral("E-AC-3 5.1 применяется только к 6-канальному PCM; обнаружено: %1, %2 "
                                           "кан. Выполняется конвертация в AAC 2.0 320 kbps.")
                                .arg(codecDesc)
                                .arg(info.channels),
                            LogCategory::APP, LogLevel::Warning);
            effectiveFormat = QStringLiteral("aac");
            bitrateKbps = AppSettings::kDefaultAudioBitrateKbps;
            channels = 2;
            sampleRate = 48000;
        }
    }
    else if (targetFormat == QLatin1String("aac"))
    {
        effectiveFormat = QStringLiteral("aac");
        bitrateKbps = AppSettings::kDefaultAudioBitrateKbps;
        channels = 2;
        sampleRate = 48000;
    }
    else if (targetFormat == QLatin1String("flac"))
    {
        effectiveFormat = QStringLiteral("flac");
    }

    const bool isAac = (effectiveFormat == QLatin1String("aac"));
    auto alreadyInTargetFormat = [&](const QString& path)
    {
        if (isAac)
        {
            return path.endsWith(QLatin1String(".mka"), Qt::CaseInsensitive) && info.isStereoOrMonoAac();
        }
        return path.endsWith(QLatin1Char('.') + effectiveFormat, Qt::CaseInsensitive);
    };

    if (alreadyInTargetFormat(audioPath))
    {
        emit logMessage("Аудио уже в нужном формате, конвертация пропущена.", LogCategory::APP);
        processSubtitlesAndAssemble();
        return;
    }

    const QString inExt = QFileInfo(audioPath).suffix().toLower();
    if (isAac && info.isStereoOrMonoAac() &&
        (inExt == QLatin1String("m4a") || inExt == QLatin1String("mp4") || inExt == QLatin1String("m4v") ||
         inExt == QLatin1String("mov")))
    {
        QString targetDir;
        computeOutputPath(m_params, &targetDir);
        const QString remuxDir = targetDir.isEmpty() ? QFileInfo(audioPath).absolutePath() : targetDir;
        QDir().mkpath(remuxDir);
        const QString tempRemuxMka = QDir(remuxDir).filePath(QStringLiteral("dt_temp_rus_remux.mka"));
        const qint64 primerNs = AudioProcessor::probeFirstPacketPrimerNs(audioPath, 0, m_processRunner);
        QString remuxErr;
        if (AudioProcessor::remuxMp4AudioToMkaWithPrimer(audioPath, 0, tempRemuxMka, primerNs, m_processRunner,
                                                         &remuxErr))
        {
            m_tempFilesToClean.append(tempRemuxMka);
            m_params["russianAudioPath"] = tempRemuxMka;
            emit logMessage(QStringLiteral("Русское аудио (%1) уже в стерео AAC — выполнен безпотерьный перенос в MKA "
                                           "с сохранением праймера (%2 мс) без двойного перекодирования.")
                                .arg(QFileInfo(audioPath).fileName())
                                .arg(static_cast<double>(primerNs) / 1000000.0, 0, 'f', 2),
                            LogCategory::APP);
            processSubtitlesAndAssemble();
            return;
        }
        emit logMessage(QStringLiteral("Не удалось перенести M4A в MKA без перекодирования (%1) — выполняется "
                                       "обычная конвертация.")
                            .arg(remuxErr),
                        LogCategory::APP, LogLevel::Warning);
    }

    const QString outputExtension = isAac ? QStringLiteral("mka") : effectiveFormat;
    const QString newAudioPath =
        QFileInfo(audioPath).dir().filePath(QFileInfo(audioPath).completeBaseName() + "_converted." + outputExtension);

    m_audioProcessor->startConversion(audioPath, newAudioPath, effectiveFormat, bitrateKbps, channels, sampleRate);
}

void ManualAssembler::onConversionFinished(bool success, const QString& outputPath)
{
    if (m_currentStep != Step::ConvertingAudio)
    {
        return;
    }

    const bool tvoeMode = m_params.value(QStringLiteral("tvoeMode"), false).toBool();
    if (success)
    {
        m_params["russianAudioPath"] = outputPath;
        if (tvoeMode)
        {
            assembleTvoeMaster();
        }
        else
        {
            processSubtitlesAndAssemble();
        }
    }
    else
    {
        cleanupTempFiles();
        emit logMessage("Ошибка конвертации аудио.", LogCategory::APP, LogLevel::Error);
        m_finishedEmitted = true;
        emit finished(false);
    }
}

void ManualAssembler::prepareTvoeAudioAndAssemble()
{
    const QString audioPath = m_params.value(QStringLiteral("russianAudioPath")).toString().trimmed();
    if (audioPath.isEmpty())
    {
        assembleTvoeMaster();
        return;
    }

    const AudioProbeInfo info = AudioProcessor::probeAudioInfo(audioPath, m_processRunner);
    if (info.isPcm())
    {
        emit logMessage(QStringLiteral("TVOЁ: используется несжатое PCM-аудио без перекодирования."), LogCategory::APP);
        assembleTvoeMaster();
        return;
    }

    if (info.isFlac())
    {
        QString fullOut;
        QString targetDir;
        if (!resolveOutputPath(fullOut, targetDir) || targetDir.isEmpty())
        {
            targetDir = QFileInfo(audioPath).absolutePath();
        }

        m_currentStep = Step::ConvertingAudio;
        m_tempTvoePcmWavPath = QDir(targetDir).filePath(QStringLiteral("dt_temp_tvoe_pcm.wav"));
        QFile::remove(m_tempTvoePcmWavPath);

        const QString pcmCodec = info.preferredPcmCodec();
        emit logMessage(QStringLiteral("TVOЁ: декодирование FLAC в несжатый PCM WAV (%1)...").arg(pcmCodec),
                        LogCategory::APP);
        m_audioProcessor->startConversion(audioPath, m_tempTvoePcmWavPath, pcmCodec, 0);
        return;
    }

    const QString codecDesc = info.codecName.isEmpty() ? QStringLiteral("неизвестно") : info.codecName;
    emit logMessage(
        QStringLiteral("Ошибка (TVOЁ): требуется несжатое аудио (WAV/PCM или FLAC); обнаружено: %1.").arg(codecDesc),
        LogCategory::APP, LogLevel::Error);
    cleanupTempFiles();
    m_finishedEmitted = true;
    emit finished(false);
}

void ManualAssembler::cleanupTempFiles()
{
    if (!m_tempTvoeSrtPath.isEmpty())
    {
        QFile::remove(m_tempTvoeSrtPath);
        m_tempTvoeSrtPath.clear();
    }
    if (!m_tempTvoePcmWavPath.isEmpty())
    {
        QFile::remove(m_tempTvoePcmWavPath);
        m_tempTvoePcmWavPath.clear();
    }
    for (const QString& tempPath : std::as_const(m_tempFilesToClean))
    {
        if (!tempPath.isEmpty())
        {
            QFile::remove(tempPath);
        }
    }
    m_tempFilesToClean.clear();
}

QString ManualAssembler::computeOutputPath(const QVariantMap& params, QString* outTargetDir)
{
    const QString workDir = params.value(QStringLiteral("workDir")).toString().trimmed();
    QString outputName = sanitizeOutputFileName(params.value(QStringLiteral("outputName")).toString());
    if (outputName.isEmpty())
    {
        if (outTargetDir != nullptr)
        {
            outTargetDir->clear();
        }
        return QString();
    }

    if (!outputName.endsWith(QLatin1String(".mkv"), Qt::CaseInsensitive))
    {
        outputName += QStringLiteral(".mkv");
    }
    if (params.value(QStringLiteral("tvoeMode"), false).toBool())
    {
        outputName = deriveTvoeOutputFileName(outputName);
    }

    QString targetDir;
    if (!workDir.isEmpty())
    {
        targetDir = workDir;
    }
    else
    {
        const QString videoPath = params.value(QStringLiteral("videoPath")).toString().trimmed();
        const QString rusAudioPath = params.value(QStringLiteral("russianAudioPath")).toString().trimmed();
        if (!videoPath.isEmpty())
        {
            targetDir = QFileInfo(videoPath).absolutePath();
        }
        else if (!rusAudioPath.isEmpty())
        {
            targetDir = QFileInfo(rusAudioPath).absolutePath();
        }
    }

    if (outTargetDir != nullptr)
    {
        *outTargetDir = targetDir;
    }
    return targetDir.isEmpty() ? outputName : QDir(targetDir).filePath(outputName);
}

bool ManualAssembler::conflictsWithInputPaths(const QString& outputPath, const QVariantMap& params,
                                              QString* conflictingInput)
{
    if (outputPath.trimmed().isEmpty())
    {
        return false;
    }

    const QFileInfo outInfo(outputPath);
    const QString outClean = QDir::cleanPath(outInfo.absoluteFilePath());
    const bool outExists = outInfo.exists();

    const QStringList keys = {QStringLiteral("videoPath"),         QStringLiteral("russianAudioPath"),
                              QStringLiteral("originalAudioPath"), QStringLiteral("subtitlesPath"),
                              QStringLiteral("signsPath"),         QStringLiteral("chaptersXmlPath")};
    for (const QString& key : keys)
    {
        const QString inPath = params.value(key).toString().trimmed();
        if (inPath.isEmpty())
        {
            continue;
        }
        const QFileInfo inInfo(inPath);
        const QString inClean = QDir::cleanPath(inInfo.absoluteFilePath());
        const bool samePath = (outClean.compare(inClean, Qt::CaseInsensitive) == 0) ||
                              (outExists && inInfo.exists() && outInfo == inInfo);
        if (samePath)
        {
            if (conflictingInput != nullptr)
            {
                *conflictingInput = inPath;
            }
            return true;
        }
    }
    return false;
}

bool ManualAssembler::resolveOutputPath(QString& outFullPath, QString& outTargetDir)
{
    const QString workDir = m_params["workDir"].toString().trimmed();
    const QString outputName = sanitizeOutputFileName(m_params["outputName"].toString());

    if (outputName.isEmpty())
    {
        emit logMessage("Критическая ошибка: не указан выходной файл.", LogCategory::APP, LogLevel::Error);
        return false;
    }

    if (!workDir.isEmpty() && !QDir().mkpath(workDir))
    {
        emit logMessage(QStringLiteral("Критическая ошибка: не удалось создать папку сохранения: %1")
                            .arg(QDir::toNativeSeparators(workDir)),
                        LogCategory::APP, LogLevel::Error);
        return false;
    }

    QString targetDir;
    const QString fullOutputPath = computeOutputPath(m_params, &targetDir);
    if (fullOutputPath.isEmpty())
    {
        emit logMessage("Критическая ошибка: не удалось определить путь для сохранения файла.", LogCategory::APP,
                        LogLevel::Error);
        return false;
    }

    QString conflictPath;
    if (conflictsWithInputPaths(fullOutputPath, m_params, &conflictPath))
    {
        emit logMessage(QStringLiteral("Ошибка: выходной файл совпадает с входным файлом (%1). Перезапись исходника "
                                       "запрещена.")
                            .arg(QDir::toNativeSeparators(conflictPath)),
                        LogCategory::APP, LogLevel::Error);
        return false;
    }

    outFullPath = fullOutputPath;
    outTargetDir = targetDir;
    return true;
}

void ManualAssembler::assembleTvoeMaster()
{
    m_currentStep = Step::AssemblingMkv;
    m_lastMkvmergeLines.clear();
    emit logMessage(QStringLiteral("Сборка мастер-MKV для TVOЁ (PCM + SRT, без глав)..."), LogCategory::APP);
    emit progressUpdated(-1, QStringLiteral("Сборка MKV (TVOЁ)"));

    const QString mkvmergePath = AppSettings::instance().mkvmergePath();
    QString resolvedPath;
    QString targetDir;
    if (!resolveOutputPath(resolvedPath, targetDir))
    {
        cleanupTempFiles();
        m_finishedEmitted = true;
        emit finished(false);
        return;
    }

    const QString fullOutputPath = resolvedPath;
    m_finalMkvPath = fullOutputPath;

    QString srtPath;
    const QString subsPath = m_params.value(QStringLiteral("subtitlesPath")).toString().trimmed();
    if (!subsPath.isEmpty())
    {
        if (subsPath.endsWith(QLatin1String(".srt"), Qt::CaseInsensitive))
        {
            srtPath = subsPath;
        }
        else
        {
            const QString srtDir = targetDir.isEmpty() ? QFileInfo(subsPath).absolutePath() : targetDir;
            m_tempTvoeSrtPath = QDir(srtDir).filePath(QStringLiteral("dt_temp_tvoe_subs.srt"));
            QFile::remove(m_tempTvoeSrtPath);

            AssProcessor assProcessor;
            connect(&assProcessor, &AssProcessor::logMessage, this, &ManualAssembler::logMessage);

            const bool stripSigns = m_params.value(QStringLiteral("tvoeStripSigns"), false).toBool();
            const QStringList signStyles =
                stripSigns ? m_params.value(QStringLiteral("tvoeSignStyles")).toStringList() : QStringList();
            if (!assProcessor.convertToSrt(subsPath, m_tempTvoeSrtPath, signStyles, stripSigns))
            {
                emit logMessage(QStringLiteral("Ошибка (TVOЁ): не удалось конвертировать субтитры в SRT."),
                                LogCategory::APP, LogLevel::Error);
                cleanupTempFiles();
                m_finishedEmitted = true;
                emit finished(false);
                return;
            }
            srtPath = m_tempTvoeSrtPath;
        }
    }

    QStringList args;
    args << QStringLiteral("-o") << fullOutputPath;

    const QString studio = m_params.value(QStringLiteral("studio")).toString();
    const QString lang = m_params.value(QStringLiteral("language")).toString();
    const QString subAuthor = m_params.value(QStringLiteral("subAuthor")).toString();
    const int videoTrackId = m_params.value(QStringLiteral("videoTrackId"), 0).toInt();

    QStringList trackOrder;
    int nextFileIndex = 0;

    if (m_params.contains(QStringLiteral("videoPath")))
    {
        const QString videoPath = m_params.value(QStringLiteral("videoPath")).toString();
        if (!videoPath.isEmpty())
        {
            const QString ext = QFileInfo(videoPath).suffix().toLower();
            const bool isContainer =
                (ext == QLatin1String("mp4") || ext == QLatin1String("mkv") || ext == QLatin1String("m4v") ||
                 ext == QLatin1String("mov") || ext == QLatin1String("ts"));

            const int videoFileIndex = nextFileIndex++;
            const int orderTrackId = isContainer ? videoTrackId : 0;
            trackOrder << QStringLiteral("%1:%2").arg(videoFileIndex).arg(orderTrackId);

            if (isContainer)
            {
                args << QStringLiteral("--video-tracks") << QString::number(videoTrackId);
                if (!lang.isEmpty())
                {
                    args << QStringLiteral("--language") << QStringLiteral("%1:%2").arg(videoTrackId).arg(lang);
                }
                if (!studio.isEmpty())
                {
                    args << QStringLiteral("--track-name")
                         << QStringLiteral("%1:Видеоряд [%2]").arg(videoTrackId).arg(studio);
                }
                args << QStringLiteral("--no-audio") << QStringLiteral("--no-subtitles")
                     << QStringLiteral("--no-attachments") << QStringLiteral("--no-chapters");
            }
            else
            {
                if (!lang.isEmpty())
                {
                    args << QStringLiteral("--language") << QStringLiteral("0:") + lang;
                }
                if (!studio.isEmpty())
                {
                    args << QStringLiteral("--track-name") << QStringLiteral("0:Видеоряд [%1]").arg(studio);
                }
            }

            args << videoPath;
        }
    }

    const QString rusAudioPath = m_params.value(QStringLiteral("russianAudioPath")).toString().trimmed();
    if (!rusAudioPath.isEmpty())
    {
        const int rusAudioFileIndex = nextFileIndex++;
        trackOrder << QStringLiteral("%1:0").arg(rusAudioFileIndex);
        args << QStringLiteral("--default-track-flag") << QStringLiteral("0:yes") << QStringLiteral("--language")
             << QStringLiteral("0:rus") << QStringLiteral("--track-name") << QStringLiteral("0:Русский [Дубляжная]");
        args << rusAudioPath;
    }

    if (!srtPath.isEmpty())
    {
        const int srtFileIndex = nextFileIndex++;
        trackOrder << QStringLiteral("%1:0").arg(srtFileIndex);
        const QString trackName =
            subAuthor.isEmpty() ? QStringLiteral("0:Субтитры") : QStringLiteral("0:Субтитры [%1]").arg(subAuthor);
        args << QStringLiteral("--default-track-flag") << QStringLiteral("0:no")
             << QStringLiteral("--forced-display-flag") << QStringLiteral("0:no") << QStringLiteral("--language")
             << QStringLiteral("0:rus") << QStringLiteral("--track-name") << trackName << srtPath;
    }

    if (trackOrder.size() > 1)
    {
        args << QStringLiteral("--track-order") << trackOrder.join(QLatin1Char(','));
    }

    emit logMessage(QStringLiteral("Выходной файл (TVOЁ): %1").arg(QDir::toNativeSeparators(fullOutputPath)),
                    LogCategory::APP);
    m_processRunner->startProcess(mkvmergePath, args);
}

void ManualAssembler::processSubtitlesAndAssemble()
{
    assemble();
}

QString ManualAssembler::resolveChaptersPathForMkvMerge()
{
    const bool useCustomChapters = m_params.value(QStringLiteral("useCustomChaptersXml"), false).toBool();
    if (useCustomChapters)
    {
        const QString customPath = m_params.value(QStringLiteral("chaptersXmlPath")).toString().trimmed();
        if (!customPath.isEmpty())
        {
            if (QFileInfo::exists(customPath))
            {
                const QString abs = QFileInfo(customPath).absoluteFilePath();
                emit logMessage(QStringLiteral("Главы: используется указанный XML: %1").arg(abs), LogCategory::APP);
                return abs;
            }
            emit logMessage(QStringLiteral("ПРЕДУПРЕЖДЕНИЕ: файл глав не найден: %1").arg(customPath), LogCategory::APP,
                            LogLevel::Warning);
        }
    }

    const QString videoPath = m_params.value(QStringLiteral("videoPath")).toString();
    if (videoPath.isEmpty())
    {
        return {};
    }

    QString baseDir = m_params.value(QStringLiteral("workDir")).toString().trimmed();
    if (baseDir.isEmpty())
    {
        baseDir = QFileInfo(videoPath).absolutePath();
    }

    const QString embPath = QDir(baseDir).filePath(QStringLiteral("chapters_embedded_ma.xml"));
    const QString muxPath = QDir(baseDir).filePath(QStringLiteral("chapters_mux_ma.xml"));
    m_tempFilesToClean << embPath << muxPath;

    if (videoPath.endsWith(QStringLiteral(".mkv"), Qt::CaseInsensitive))
    {
        const QString mkvextract = AppSettings::instance().mkvextractPath();
        if (ChapterHelper::extractEmbeddedChaptersToFile(mkvextract, videoPath, embPath, m_processRunner))
        {
            const QList<ChapterMarker> markers = ChapterHelper::loadChaptersFromFile(embPath);
            if (!markers.isEmpty())
            {
                if (ChapterHelper::writeMatroskaChapterXml(markers, muxPath))
                {
                    emit logMessage(QStringLiteral("Главы: взяты из встроенных глав MKV."), LogCategory::APP);
                    return muxPath;
                }
                emit logMessage(QStringLiteral("Главы: взяты из встроенных глав MKV."), LogCategory::APP);
                return QFileInfo(embPath).absoluteFilePath();
            }
        }
    }
    else if (videoPath.endsWith(QStringLiteral(".mp4"), Qt::CaseInsensitive))
    {
        const QString ffprobePath = AppSettings::instance().ffprobePath();
        if (!ffprobePath.isEmpty() && QFileInfo::exists(ffprobePath))
        {
            QByteArray json;
            const QStringList args = {QStringLiteral("-v"),
                                      QStringLiteral("quiet"),
                                      QStringLiteral("-show_chapters"),
                                      QStringLiteral("-print_format"),
                                      QStringLiteral("json"),
                                      QStringLiteral("-i"),
                                      videoPath};
            if (m_processRunner->executeAndWait(ffprobePath, args, json))
            {
                const QList<ChapterMarker> markers = ChapterHelper::parseFfprobeChaptersJson(json);
                if (!markers.isEmpty() && ChapterHelper::writeMatroskaChapterXml(markers, muxPath))
                {
                    emit logMessage(QStringLiteral("Главы: взяты из встроенных метаданных MP4."), LogCategory::APP);
                    return muxPath;
                }
            }
        }
    }

    return {};
}

void ManualAssembler::assemble()
{
    m_currentStep = Step::AssemblingMkv;
    m_lastMkvmergeLines.clear();
    emit logMessage("Сборка MKV файла...", LogCategory::APP);
    emit progressUpdated(-1, "Сборка MKV");

    QString mkvmergePath = AppSettings::instance().mkvmergePath();
    QString fullOutputPath;
    QString targetDir;
    if (!resolveOutputPath(fullOutputPath, targetDir))
    {
        m_finishedEmitted = true;
        emit finished(false);
        return;
    }

    m_finalMkvPath = fullOutputPath;
    QStringList args;
    args << "-o" << fullOutputPath;
    const QString chaptersMux = resolveChaptersPathForMkvMerge();
    const bool explicitChaptersProvided = (!chaptersMux.isEmpty() && QFileInfo::exists(chaptersMux));

    auto addNoChaptersForContainer = [&](const QString& path)
    {
        if (!explicitChaptersProvided)
        {
            return;
        }
        const QString ext = QFileInfo(path).suffix().toLower();
        if (ext == QStringLiteral("mkv") || ext == QStringLiteral("mka") || ext == QStringLiteral("mp4") ||
            ext == QStringLiteral("m4a"))
        {
            args << "--no-chapters";
        }
    };

    // Шрифты
    QStringList fontPaths = m_params["fontPaths"].toStringList();
    for (const QString& path : fontPaths)
    {
        args << "--attachment-name" << QFileInfo(path).fileName();
        QString mimeType = "application/octet-stream";
        if (path.endsWith(".ttf", Qt::CaseInsensitive))
        {
            mimeType = "application/x-font-ttf";
        }
        else if (path.endsWith(".otf", Qt::CaseInsensitive))
        {
            mimeType = "application/vnd.ms-opentype";
        }
        else if (path.endsWith(".ttc", Qt::CaseInsensitive))
        {
            mimeType = "application/font-collection";
        }
        args << "--attachment-mime-type" << mimeType;
        args << "--attach-file" << path;
    }

    if (!chaptersMux.isEmpty() && QFileInfo::exists(chaptersMux))
    {
        args << "--chapters" << chaptersMux;
        emit logMessage(QStringLiteral("mkvmerge: добавлены главы (%1).").arg(chaptersMux), LogCategory::APP);
    }

    // Дорожки
    QString studio = m_params["studio"].toString();
    QString lang = m_params["language"].toString();
    QString subAuthor = m_params["subAuthor"].toString();
    bool useAudioFromVideo = m_params.value("useAudioFromVideo", false).toBool();
    int audioTrackFromVideoId = m_params.value("audioTrackFromVideoId", -1).toInt();
    int videoTrackId = m_params.value("videoTrackId", 0).toInt();
    QString effectiveOriginalAudioPath = m_params.value(QStringLiteral("originalAudioPath")).toString().trimmed();

    auto remuxMp4AudioIfHasPrimer = [&](const QString& srcPath, int audioStreamIdx, const QString& tempName,
                                        const QString& label) -> QString
    {
        if (srcPath.isEmpty() || !QFileInfo::exists(srcPath))
        {
            return QString();
        }
        const QString ext = QFileInfo(srcPath).suffix().toLower();
        if (ext != QLatin1String("m4a") && ext != QLatin1String("mp4") && ext != QLatin1String("m4v") &&
            ext != QLatin1String("mov"))
        {
            return QString();
        }

        const qint64 primerNs = AudioProcessor::probeFirstPacketPrimerNs(srcPath, audioStreamIdx, m_processRunner);
        if (primerNs <= 0)
        {
            return QString();
        }

        const QString tempBaseDir = targetDir.isEmpty() ? QFileInfo(srcPath).absolutePath() : targetDir;
        QDir().mkpath(tempBaseDir);
        const QString tempMka = QDir(tempBaseDir).filePath(tempName);
        QString remuxErr;
        if (!AudioProcessor::remuxMp4AudioToMkaWithPrimer(srcPath, audioStreamIdx, tempMka, primerNs, m_processRunner,
                                                          &remuxErr))
        {
            emit logMessage(QStringLiteral("Предупреждение: не удалось перенести праймер (%1, %2 мс) в MKA: %3")
                                .arg(label)
                                .arg(static_cast<double>(primerNs) / 1000000.0, 0, 'f', 2)
                                .arg(remuxErr),
                            LogCategory::APP, LogLevel::Warning);
            return QString();
        }

        m_tempFilesToClean.append(tempMka);
        emit logMessage(QStringLiteral("Авто-коррекция праймера (%1): Edit List (%2 мс) перенесён в Matroska "
                                       "CodecDelay без перекодирования.")
                            .arg(label)
                            .arg(static_cast<double>(primerNs) / 1000000.0, 0, 'f', 2),
                        LogCategory::APP);
        return tempMka;
    };

    if (useAudioFromVideo && audioTrackFromVideoId >= 0 && m_params.contains("videoPath"))
    {
        const QString videoPath = m_params["videoPath"].toString().trimmed();
        const QString ext = QFileInfo(videoPath).suffix().toLower();
        if ((ext == QLatin1String("mp4") || ext == QLatin1String("m4v") || ext == QLatin1String("mov")) &&
            QFileInfo::exists(videoPath))
        {
            int audioTypeIdx = m_params.value(QStringLiteral("audioTrackFromVideoTypeIndex"), -1).toInt();
            if (audioTypeIdx < 0)
            {
                QByteArray probeJson;
                if (m_processRunner->executeAndWait(mkvmergePath, {QStringLiteral("-J"), videoPath}, probeJson))
                {
                    const MediaProbeResult mp = MediaProbe::parseMkvMergeJson(probeJson);
                    for (const MediaTrackInfo& t : mp.audioTracks)
                    {
                        if (t.id == audioTrackFromVideoId)
                        {
                            audioTypeIdx = t.typeIndex;
                            break;
                        }
                    }
                }
                if (audioTypeIdx < 0)
                {
                    audioTypeIdx = 0;
                }
            }

            const QString extractedOrigMka = remuxMp4AudioIfHasPrimer(
                videoPath, audioTypeIdx, QStringLiteral("dt_temp_vid_orig_primer.mka"), QStringLiteral("звук из MP4"));
            if (!extractedOrigMka.isEmpty())
            {
                useAudioFromVideo = false;
                effectiveOriginalAudioPath = extractedOrigMka;
            }
        }
    }

    QStringList trackOrder;
    int nextFileIndex = 0;

    int videoFileIndex = -1;
    if (m_params.contains("videoPath") && !m_params["videoPath"].toString().trimmed().isEmpty())
    {
        const QString videoPath = m_params["videoPath"].toString().trimmed();
        const QString ext = QFileInfo(videoPath).suffix().toLower();
        const bool isContainer = (ext == "mp4" || ext == "mkv" || ext == "m4v" || ext == "mov" || ext == "ts");

        videoFileIndex = nextFileIndex++;
        const int orderTrackId = isContainer ? videoTrackId : 0;
        trackOrder << QString("%1:%2").arg(videoFileIndex).arg(orderTrackId);

        if (isContainer)
        {
            args << "--video-tracks" << QString::number(videoTrackId);
            if (!lang.isEmpty())
            {
                args << "--language" << QString("%1:%2").arg(videoTrackId).arg(lang);
            }
            if (!studio.isEmpty())
            {
                args << "--track-name" << QString("%1:Видеоряд [%2]").arg(videoTrackId).arg(studio);
            }

            if (useAudioFromVideo && audioTrackFromVideoId >= 0)
            {
                args << "--audio-tracks" << QString::number(audioTrackFromVideoId);
                args << "--default-track-flag" << QString("%1:no").arg(audioTrackFromVideoId);
                if (!lang.isEmpty())
                {
                    args << "--language" << QString("%1:%2").arg(audioTrackFromVideoId).arg(lang);
                }
                if (!studio.isEmpty())
                {
                    args << "--track-name" << QString("%1:Оригинал [%2]").arg(audioTrackFromVideoId).arg(studio);
                }
            }
            else
            {
                args << "--no-audio";
            }

            args << "--no-subtitles" << "--no-attachments";
        }
        else
        {
            if (!lang.isEmpty())
            {
                args << "--language" << "0:" + lang;
            }
            if (!studio.isEmpty())
            {
                args << "--track-name" << QString("0:Видеоряд [%1]").arg(studio);
            }
        }

        addNoChaptersForContainer(videoPath);
        args << videoPath;
    }

    int rusAudioFileIndex = -1;
    if (m_params.contains("russianAudioPath"))
    {
        QString russianAudioPath = m_params["russianAudioPath"].toString().trimmed();
        if (!russianAudioPath.isEmpty())
        {
            const QString remuxedRus = remuxMp4AudioIfHasPrimer(
                russianAudioPath, 0, QStringLiteral("dt_temp_rus_primer.mka"), QStringLiteral("русское аудио"));
            if (!remuxedRus.isEmpty())
            {
                russianAudioPath = remuxedRus;
            }
            rusAudioFileIndex = nextFileIndex++;
            args << "--default-track-flag" << "0:yes" << "--language" << "0:rus" << "--track-name"
                 << "0:Русский [Дубляжная]";
            addNoChaptersForContainer(russianAudioPath);
            args << russianAudioPath;
        }
    }

    int origAudioFileIndex = -1;
    if (!useAudioFromVideo && !effectiveOriginalAudioPath.isEmpty())
    {
        QString originalAudioPath = effectiveOriginalAudioPath;
        if (!m_tempFilesToClean.contains(originalAudioPath))
        {
            const QString remuxedOrig = remuxMp4AudioIfHasPrimer(
                originalAudioPath, 0, QStringLiteral("dt_temp_orig_primer.mka"), QStringLiteral("оригинальное аудио"));
            if (!remuxedOrig.isEmpty())
            {
                originalAudioPath = remuxedOrig;
            }
        }
        origAudioFileIndex = nextFileIndex++;
        args << "--default-track-flag" << "0:no";
        if (!lang.isEmpty())
        {
            args << "--language" << "0:" + lang;
        }
        if (!studio.isEmpty())
        {
            args << "--track-name" << QString("0:Оригинал [%1]").arg(studio);
        }
        addNoChaptersForContainer(originalAudioPath);
        args << originalAudioPath;
    }

    int signsFileIndex = -1;
    if (m_params.contains("signsPath"))
    {
        const QString signsPath = m_params["signsPath"].toString();
        if (!signsPath.isEmpty())
        {
            signsFileIndex = nextFileIndex++;
            const QString trackName =
                subAuthor.isEmpty() ? QStringLiteral("0:Надписи") : QString("0:Надписи [%1]").arg(subAuthor);
            args << "--forced-display-flag" << "0:yes" << "--default-track-flag" << "0:yes" << "--language" << "0:rus"
                 << "--track-name" << trackName;
            addNoChaptersForContainer(signsPath);
            args << signsPath;
        }
    }

    int subsFileIndex = -1;
    if (m_params.contains("subtitlesPath"))
    {
        const QString subtitlesPath = m_params["subtitlesPath"].toString();
        if (!subtitlesPath.isEmpty())
        {
            subsFileIndex = nextFileIndex++;
            const QString trackName =
                subAuthor.isEmpty() ? QStringLiteral("0:Субтитры") : QString("0:Субтитры [%1]").arg(subAuthor);
            args << "--default-track-flag" << "0:no" << "--forced-display-flag" << "0:no" << "--language" << "0:rus"
                 << "--track-name" << trackName;
            addNoChaptersForContainer(subtitlesPath);
            args << subtitlesPath;
        }
    }

    // Порядок дорожек: Видео -> Русский звук -> Оригинальный звук -> Надписи -> Полные субтитры
    if (rusAudioFileIndex >= 0)
    {
        trackOrder << QString("%1:0").arg(rusAudioFileIndex);
    }
    if (useAudioFromVideo && audioTrackFromVideoId >= 0 && videoFileIndex >= 0)
    {
        trackOrder << QString("%1:%2").arg(videoFileIndex).arg(audioTrackFromVideoId);
    }
    else if (origAudioFileIndex >= 0)
    {
        trackOrder << QString("%1:0").arg(origAudioFileIndex);
    }
    if (signsFileIndex >= 0)
    {
        trackOrder << QString("%1:0").arg(signsFileIndex);
    }
    if (subsFileIndex >= 0)
    {
        trackOrder << QString("%1:0").arg(subsFileIndex);
    }

    if (trackOrder.size() > 1)
    {
        args << "--track-order" << trackOrder.join(',');
    }

    emit logMessage(QStringLiteral("Выходной файл: %1").arg(QDir::toNativeSeparators(fullOutputPath)),
                    LogCategory::APP);
    m_processRunner->startProcess(mkvmergePath, args);
}

void ManualAssembler::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    if ((m_processRunner != nullptr) && m_processRunner->wasKilled())
    {
        m_currentStep = Step::Idle;
        cleanupTempFiles();
        if (!m_finishedEmitted)
        {
            m_finishedEmitted = true;
            emit logMessage("Ручная сборка отменена пользователем.", LogCategory::APP);
            emit finished(false);
        }
        return;
    }

    if (m_currentStep == Step::AssemblingMkv)
    {
        m_currentStep = Step::Idle;
        cleanupTempFiles();

        auto verifyOutputSyncIfPresent = [this]()
        {
            const bool isTvoe = m_params.value(QStringLiteral("tvoeMode"), false).toBool();
            if (isTvoe || m_finalMkvPath.isEmpty() || !QFileInfo::exists(m_finalMkvPath))
            {
                return;
            }
            const AudioSyncVerifyResult syncRes = AudioProcessor::verifyMkvAudioSync(m_finalMkvPath, m_processRunner);
            for (const QString& warn : syncRes.warnings)
            {
                emit logMessage(warn, LogCategory::APP, LogLevel::Warning);
            }
            if (syncRes.ok)
            {
                emit logMessage(
                    QStringLiteral("Проверка синхронизации аудио MKV (CodecDelay): отклонений праймера не обнаружено."),
                    LogCategory::APP);
            }
        };

        if (exitCode == 1 && exitStatus == QProcess::NormalExit)
        {
            emit logMessage("mkvmerge завершился с предупреждением (exit code 1). Сборка успешна.",
                            LogCategory::MKVTOOLNIX, LogLevel::Warning);
            verifyOutputSyncIfPresent();
            emit logMessage(QStringLiteral("Ручная сборка MKV успешно завершена. Файл сохранён: %1")
                                .arg(QDir::toNativeSeparators(m_finalMkvPath)),
                            LogCategory::APP, LogLevel::Success);
            m_finishedEmitted = true;
            emit finished(true);
            return;
        }

        if (exitCode != 0 || exitStatus != QProcess::NormalExit)
        {
            for (const QString& errLine : std::as_const(m_lastMkvmergeLines))
            {
                emit logMessage(QStringLiteral("mkvmerge: ") + errLine, LogCategory::APP, LogLevel::Error);
            }
            emit logMessage(QString("Ошибка выполнения mkvmerge (код %1).").arg(exitCode), LogCategory::APP,
                            LogLevel::Error);
            m_finishedEmitted = true;
            emit finished(false);
            return;
        }

        verifyOutputSyncIfPresent();
        emit logMessage(QStringLiteral("Ручная сборка MKV успешно завершена. Файл сохранён: %1")
                            .arg(QDir::toNativeSeparators(m_finalMkvPath)),
                        LogCategory::APP, LogLevel::Success);
        m_finishedEmitted = true;
        emit finished(true);
    }
}

void ManualAssembler::onProcessText(const QString& output)
{
    if (m_currentStep != Step::AssemblingMkv)
    {
        return;
    }

    QString normalized = output;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = normalized.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& rawLine : lines)
    {
        const QString trimmed = rawLine.trimmed();
        if (trimmed.isEmpty())
        {
            continue;
        }
        emit logMessage(trimmed, LogCategory::MKVTOOLNIX);
        if (!trimmed.startsWith(QStringLiteral("Progress:")))
        {
            m_lastMkvmergeLines.append(trimmed);
            constexpr int kMaxBufferedLines = 15;
            while (m_lastMkvmergeLines.size() > kMaxBufferedLines)
            {
                m_lastMkvmergeLines.removeFirst();
            }
        }
    }

    static const QRegularExpression re("Progress: (\\d+)%");
    auto it = re.globalMatch(output);
    while (it.hasNext())
    {
        auto match = it.next();
        int percentage = match.captured(1).toInt();
        emit progressUpdated(percentage, "Сборка MKV");
    }
}

void ManualAssembler::cancelOperation()
{
    emit logMessage("Получена команда на отмену ручной сборки...", LogCategory::APP);
    m_currentStep = Step::Idle;

    if (m_audioProcessor != nullptr)
    {
        m_audioProcessor->cancel();
    }
    if (m_processRunner != nullptr)
    {
        m_processRunner->killProcess();
    }
    cleanupTempFiles();

    if (!m_finishedEmitted)
    {
        m_finishedEmitted = true;
        emit finished(false);
    }
}

QString ManualAssembler::suggestOutputFileName(const QString& videoPath)
{
    QString name = QFileInfo(videoPath).completeBaseName().trimmed();
    if (name.isEmpty())
    {
        return QString();
    }

    // 1. Strip leading [DUB] prefix (case-insensitive + spaces)
    static const QRegularExpression dubPrefixRe(QStringLiteral(R"(^\[DUB\]\s*)"),
                                                QRegularExpression::CaseInsensitiveOption);
    name.remove(dubPrefixRe);
    name = name.trimmed();
    if (name.isEmpty())
    {
        return QStringLiteral("[DUB].mkv");
    }

    // 2. Separate trailing metadata/tags in brackets or parentheses like [1080p], (720p), [WEBRip]
    static const QRegularExpression tagsRe(QStringLiteral(R"((\s*(?:\[[^\]]*\]|\([^\)]*\))\s*)+$)"));
    QString tagsPart;
    QString mainPart = name;
    const auto matchTags = tagsRe.match(name);
    if (matchTags.hasMatch())
    {
        mainPart = name.left(matchTags.capturedStart()).trimmed();
        tagsPart = name.mid(matchTags.capturedStart()).trimmed();
    }

    // 3. Check for episode number (1-3 digits, optional v\d+)
    // Case A: Already has a hyphen/dash before episode number (e.g. "Title - 05", "Title-05", "Title -05", "Title --
    // 05")
    static const QRegularExpression hyphenNumRe(QStringLiteral(R"(^(.*?)[-–—\s]*[-–—]\s*(\d{1,3}(?:v\d+)?)$)"),
                                                QRegularExpression::CaseInsensitiveOption);

    // Case B: Space or underscore before episode number (e.g. "Title 05", "Title_05", "Mob Psycho 100 05")
    // but not 4-digit year (e.g. "Movie 2026") and not resolution (handled by \d{1,3} and optional v\d+)
    static const QRegularExpression spaceUnderscoreNumRe(QStringLiteral(R"(^(.*?\S)[\s_]+(\d{1,3}(?:v\d+)?)$)"),
                                                         QRegularExpression::CaseInsensitiveOption);

    const auto matchHyphen = hyphenNumRe.match(mainPart);
    if (matchHyphen.hasMatch() && !matchHyphen.captured(1).trimmed().isEmpty())
    {
        mainPart = QStringLiteral("%1 - %2").arg(matchHyphen.captured(1).trimmed(), matchHyphen.captured(2));
    }
    else
    {
        const auto matchSpace = spaceUnderscoreNumRe.match(mainPart);
        if (matchSpace.hasMatch())
        {
            mainPart = QStringLiteral("%1 - %2").arg(matchSpace.captured(1).trimmed(), matchSpace.captured(2));
        }
    }

    if (!tagsPart.isEmpty())
    {
        name = mainPart.isEmpty() ? tagsPart : QStringLiteral("%1 %2").arg(mainPart, tagsPart);
    }
    else
    {
        name = mainPart;
    }

    return QStringLiteral("[DUB] %1.mkv").arg(name);
}

QString ManualAssembler::sanitizeOutputFileName(const QString& outputName)
{
    const QString trimmed = outputName.trimmed();
    if (trimmed.isEmpty())
    {
        return QString();
    }

    // Take only the file name component if slashes or a full path were entered
    QString normalizedPath = trimmed;
    normalizedPath.replace(QLatin1Char('\\'), QLatin1Char('/'));
    QString clean = QFileInfo(normalizedPath).fileName();
    if (clean.isEmpty())
    {
        return QString();
    }

    static const QRegularExpression forbiddenRe(QStringLiteral(R"([:"<>|?*\\/]+)"));
    clean.replace(forbiddenRe, QStringLiteral(" "));
    static const QRegularExpression multiSpaceRe(QStringLiteral(R"(\s{2,})"));
    clean.replace(multiSpaceRe, QStringLiteral(" "));
    return clean.trimmed();
}

QString ManualAssembler::deriveTvoeOutputFileName(const QString& outputName)
{
    const QString trimmed = outputName.trimmed();
    if (trimmed.isEmpty())
    {
        return QString();
    }

    static const QRegularExpression tvoePrefixRe(QStringLiteral(R"(^\[DUB\s*x\s*TVO[ЁЕE]\])"),
                                                 QRegularExpression::CaseInsensitiveOption);
    if (tvoePrefixRe.match(trimmed).hasMatch())
    {
        return trimmed;
    }

    static const QRegularExpression dubPrefixRe(QStringLiteral(R"(^\[DUB\]\s*)"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (dubPrefixRe.match(trimmed).hasMatch())
    {
        QString result = trimmed;
        result.replace(dubPrefixRe, QStringLiteral("[DUB x TVOЁ] "));
        return result;
    }

    return QStringLiteral("[DUB x TVOЁ] %1").arg(trimmed);
}
