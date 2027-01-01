#include "manualrenderwidget.h"

#include "appsettings.h"
#include "mediaprobe.h"
#include "ui_manualrenderwidget.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QMimeData>
#include <QSettings>
#include <QUrl>
#include <QVariantMap>

ManualRenderWidget::ManualRenderWidget(QWidget* parent) : QWidget(parent), ui(new Ui::ManualRenderWidget)
{
    ui->setupUi(this);

    setAcceptDrops(true);
    const auto lineEdits = findChildren<QLineEdit*>();
    for (auto* le : lineEdits)
    {
        le->setAcceptDrops(false);
    }

    m_mediaProbe = new MediaProbe(this);
    connect(m_mediaProbe, &MediaProbe::finished, this,
            [this](const QString& filePath, const MediaProbeResult& result)
            {
                if (filePath != ui->inputMkvPathEdit->text().trimmed())
                {
                    return;
                }
                m_isProbing = false;
                m_lastProbeResult = result;
                ui->subtitleTrackComboBox->clear();
                if (result.ok)
                {
                    for (const MediaTrackInfo& track : result.subtitleTracks)
                    {
                        QString title = QString("Дорожка #%1 (ID:%2) [%3] %4")
                                            .arg(track.typeIndex) // Порядковый номер для ffmpeg
                                            .arg(track.id)        // ID для информации
                                            .arg(track.language)
                                            .arg(track.trackName);

                        ui->subtitleTrackComboBox->addItem(title.trimmed(), track.typeIndex);
                    }
                    if (result.subtitleTracks.isEmpty())
                    {
                        ui->subtitleTrackComboBox->addItem("Дорожки не найдены");
                        ui->internalSubsRadio->setEnabled(false);
                        ui->externalSubsRadio->setChecked(true);
                    }
                    else
                    {
                        ui->internalSubsRadio->setEnabled(true);
                    }
                }
                else
                {
                    ui->subtitleTrackComboBox->addItem("Ошибка анализа файла");
                    ui->internalSubsRadio->setEnabled(false);
                    ui->externalSubsRadio->setChecked(true);
                }
                updateHardsubOptions();
            });

    connect(ui->inputMkvPathEdit, &QLineEdit::editingFinished, this,
            [this]()
            {
                const QString path = ui->inputMkvPathEdit->text().trimmed();
                if (!path.isEmpty() && QFileInfo::exists(path))
                {
                    analyzeMkvForSubtitles(path);
                }
            });

    updateRenderPresets();

    QSettings settings;
    QString lastPreset = settings.value("manualRender/lastUsedPreset", "").toString();
    if (!lastPreset.isEmpty())
    {
        ui->renderPresetComboBox->setCurrentText(lastPreset);
    }
    const bool reencodeAudio = settings.value(QStringLiteral("manualRender/forceReencodeAudioAac"), false).toBool();
    ui->reencodeAudioAac256CheckBox->setChecked(reencodeAudio);
    connect(ui->hardsubCheckBox, &QCheckBox::toggled, this, &ManualRenderWidget::updateHardsubOptions);
    connect(ui->internalSubsRadio, &QRadioButton::toggled, this, &ManualRenderWidget::updateHardsubOptions);
    connect(ui->externalSubsRadio, &QRadioButton::toggled, this, &ManualRenderWidget::updateHardsubOptions);
    connect(ui->browseExternalSubsButton, &QPushButton::clicked, this,
            [this]()
            {
                QSettings settings;
                QString lastDir = settings.value("ui/lastBrowseDir").toString();
                if (lastDir.isEmpty() && !ui->externalSubsPathEdit->text().isEmpty())
                {
                    lastDir = QFileInfo(ui->externalSubsPathEdit->text()).absolutePath();
                }
                QString path =
                    QFileDialog::getOpenFileName(this, "Выберите файл субтитров", lastDir, "Subtitles (*.ass *.srt)");
                if (!path.isEmpty())
                {
                    settings.setValue("ui/lastBrowseDir", QFileInfo(path).absolutePath());
                    ui->externalSubsPathEdit->setText(path);
                }
            });

    connect(ui->browseChaptersManualButton, &QPushButton::clicked, this,
            [this]()
            {
                QSettings settings;
                QString lastDir = settings.value("ui/lastBrowseDir").toString();
                if (lastDir.isEmpty() && !ui->chaptersExternalPathManualEdit->text().isEmpty())
                {
                    lastDir = QFileInfo(ui->chaptersExternalPathManualEdit->text()).absolutePath();
                }
                QString path =
                    QFileDialog::getOpenFileName(this, "Файл глав Matroska XML", lastDir, "XML (*.xml);;Все файлы (*)");
                if (!path.isEmpty())
                {
                    settings.setValue("ui/lastBrowseDir", QFileInfo(path).absolutePath());
                    ui->chaptersExternalPathManualEdit->setText(path);
                }
            });
    connect(ui->chapterTimingsButton, &QPushButton::clicked, this,
            [this]() { emit chapterTimingsRequested(chapterTimingSourcePath()); });
    connect(ui->browseExternalAudioButton, &QPushButton::clicked, this,
            [this]()
            {
                QSettings settings;
                QString lastDir = settings.value("ui/lastBrowseDir").toString();
                if (lastDir.isEmpty() && !ui->externalAudioPathEdit->text().isEmpty())
                {
                    lastDir = QFileInfo(ui->externalAudioPathEdit->text()).absolutePath();
                }
                const QString path = QFileDialog::getOpenFileName(this, "Выберите внешнее аудио", lastDir,
                                                                  "Аудиофайлы (*.wav *.w64 *.flac);;Все файлы (*)");
                if (!path.isEmpty())
                {
                    settings.setValue("ui/lastBrowseDir", QFileInfo(path).absolutePath());
                    ui->externalAudioPathEdit->setText(path);
                }
            });

    updateHardsubOptions();
}

ManualRenderWidget::~ManualRenderWidget()
{
    delete ui;
}

void ManualRenderWidget::updateRenderPresets()
{
    QString currentPreset = ui->renderPresetComboBox->currentText();

    ui->renderPresetComboBox->clear();
    for (const auto& preset : AppSettings::instance().renderPresets())
    {
        ui->renderPresetComboBox->addItem(preset.name);
    }

    int index = ui->renderPresetComboBox->findText(currentPreset);
    if (index != -1)
    {
        ui->renderPresetComboBox->setCurrentIndex(index);
    }
}

void ManualRenderWidget::setInputVideoPath(const QString& path)
{
    if (path.isEmpty())
    {
        return;
    }
    ui->inputMkvPathEdit->setText(path);
    analyzeMkvForSubtitles(path);

    const QFileInfo fi(path);
    const QString suffix = fi.suffix().toLower();
    const QString outFileName = (suffix == QLatin1String("mp4"))
                                    ? fi.completeBaseName() + QStringLiteral("_rendered.mp4")
                                    : fi.completeBaseName() + QStringLiteral(".mp4");
    ui->outputMp4PathEdit->setText(QDir::toNativeSeparators(fi.absolutePath() + QLatin1Char('/') + outFileName));
}

void ManualRenderWidget::dragEnterEvent(QDragEnterEvent* event)
{
    if (!ui->renderButton->isEnabled())
    {
        return;
    }
    if (event->mimeData()->hasUrls())
    {
        static const QSet<QString> supportedExts = {QStringLiteral("mkv"), QStringLiteral("mp4"), QStringLiteral("ass"),
                                                    QStringLiteral("srt"), QStringLiteral("xml"), QStringLiteral("wav"),
                                                    QStringLiteral("w64"), QStringLiteral("flac")};
        for (const QUrl& url : event->mimeData()->urls())
        {
            if (url.isLocalFile())
            {
                const QString ext = QFileInfo(url.toLocalFile()).suffix().toLower();
                if (supportedExts.contains(ext))
                {
                    event->acceptProposedAction();
                    return;
                }
            }
        }
    }
}

void ManualRenderWidget::dropEvent(QDropEvent* event)
{
    if (!ui->renderButton->isEnabled())
    {
        return;
    }
    const QList<QUrl> urls = event->mimeData()->urls();
    for (const QUrl& url : urls)
    {
        const QString path = url.toLocalFile();
        if (path.isEmpty() || !QFileInfo::exists(path))
        {
            continue;
        }

        const QString ext = QFileInfo(path).suffix().toLower();
        if (ext == QLatin1String("mkv") || ext == QLatin1String("mp4"))
        {
            setInputVideoPath(path);
        }
        else if (ext == QLatin1String("ass") || ext == QLatin1String("srt"))
        {
            ui->externalSubsPathEdit->setText(path);
            ui->hardsubCheckBox->setChecked(true);
            ui->externalSubsRadio->setChecked(true);
            updateHardsubOptions();
        }
        else if (ext == QLatin1String("xml"))
        {
            ui->chaptersExternalPathManualEdit->setText(path);
        }
        else if (ext == QLatin1String("wav") || ext == QLatin1String("w64") || ext == QLatin1String("flac"))
        {
            ui->externalAudioPathEdit->setText(path);
        }
    }
    event->acceptProposedAction();
}

void ManualRenderWidget::on_browseInputButton_clicked()
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    if (lastDir.isEmpty() && !ui->inputMkvPathEdit->text().isEmpty())
    {
        lastDir = QFileInfo(ui->inputMkvPathEdit->text()).absolutePath();
    }

    QString path = QFileDialog::getOpenFileName(this, "Выберите входное видео", lastDir,
                                                "Видеофайлы (*.mkv *.mp4);;Все файлы (*)");
    if (!path.isEmpty())
    {
        settings.setValue("ui/lastBrowseDir", QFileInfo(path).absolutePath());
        setInputVideoPath(path);
    }
}

void ManualRenderWidget::on_browseOutputButton_clicked()
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    if (lastDir.isEmpty() && !ui->outputMp4PathEdit->text().isEmpty())
    {
        lastDir = QFileInfo(ui->outputMp4PathEdit->text()).absolutePath();
    }
    QString path = QFileDialog::getSaveFileName(this, "Выберите, куда сохранить MP4", lastDir, "MPEG-4 Video (*.mp4)");
    if (!path.isEmpty())
    {
        settings.setValue("ui/lastBrowseDir", QFileInfo(path).absolutePath());
        ui->outputMp4PathEdit->setText(path);
    }
}

void ManualRenderWidget::reloadLastUsedPreset()
{
    QSettings settings;
    const QString lastPreset = settings.value(QStringLiteral("manualRender/lastUsedPreset")).toString();
    if (!lastPreset.isEmpty())
    {
        ui->renderPresetComboBox->setCurrentText(lastPreset);
    }
}

void ManualRenderWidget::on_renderButton_clicked()
{
    if (m_isProbing)
    {
        QMessageBox::information(this, "Анализ файла", "Подождите секунду, идёт анализ субтитров входного файла.");
        return;
    }
    const QString inputPath = ui->inputMkvPathEdit->text().trimmed();
    const QString outputPath = ui->outputMp4PathEdit->text().trimmed();
    if (inputPath.isEmpty() || outputPath.isEmpty())
    {
        QMessageBox::warning(this, "Ошибка", "Необходимо указать входной и выходной файлы.");
        return;
    }
    if (ui->hardsubCheckBox->isChecked() && ui->internalSubsRadio->isChecked() &&
        !ui->subtitleTrackComboBox->currentData().isValid())
    {
        QMessageBox::warning(this, "Ошибка", "Внутренняя дорожка субтитров не выбрана или недоступна.");
        return;
    }
    if (ui->hardsubCheckBox->isChecked() && ui->externalSubsRadio->isChecked() &&
        ui->externalSubsPathEdit->text().trimmed().isEmpty())
    {
        QMessageBox::warning(this, "Ошибка", "Выбран режим с внешним файлом субтитров, но путь не указан.");
        return;
    }

    const QFileInfo outInfo(outputPath);
    const QString outClean = QDir::cleanPath(outInfo.absoluteFilePath());
    const QString externalAudioPath = ui->externalAudioPathEdit->text().trimmed();
    const QString externalSubsPath = ui->externalSubsPathEdit->text().trimmed();
    const QString chaptersExtPath = ui->chaptersExternalPathManualEdit->text().trimmed();
    for (const QString& inCandidate : {inputPath, externalAudioPath, externalSubsPath, chaptersExtPath})
    {
        if (inCandidate.isEmpty())
        {
            continue;
        }
        const QFileInfo inInfo(inCandidate);
        const QString inClean = QDir::cleanPath(inInfo.absoluteFilePath());
        if (outClean.compare(inClean, Qt::CaseInsensitive) == 0 ||
            (outInfo.exists() && inInfo.exists() && outInfo == inInfo))
        {
            QMessageBox::critical(
                this, QStringLiteral("Ошибка пути сохранения"),
                QStringLiteral("Выходной MP4 совпадает с одним из входных файлов:\n%1\n\nПерезапись исходного файла "
                               "запрещена. Укажите другое имя выходного файла.")
                    .arg(QDir::toNativeSeparators(inCandidate)));
            return;
        }
    }

    QStringList primerWarnings;
    if (!externalAudioPath.isEmpty())
    {
        if (externalAudioPath.endsWith(QLatin1String(".aac"), Qt::CaseInsensitive))
        {
            primerWarnings.append(
                QStringLiteral("• Внешний аудиофайл указан в голом формате ADTS (.aac): «%1».\n"
                               "  Формат .aac не хранит тег праймера кодировщика (Edit List / CodecDelay), поэтому "
                               "звук в MP4 будет отставать на ~21–44 мс и подвергнется повторному сжатию. "
                               "Рекомендуется использовать исходный .wav / .flac.")
                    .arg(QFileInfo(externalAudioPath).fileName()));
        }
    }
    else if (m_lastProbeResult.ok && !m_lastProbeResult.audioTracks.isEmpty() &&
             (inputPath.endsWith(QLatin1String(".mkv"), Qt::CaseInsensitive) ||
              inputPath.endsWith(QLatin1String(".mka"), Qt::CaseInsensitive)))
    {
        const MediaTrackInfo* targetTrack = nullptr;
        for (const MediaTrackInfo& t : m_lastProbeResult.audioTracks)
        {
            if (t.language.compare(QLatin1String("rus"), Qt::CaseInsensitive) == 0 ||
                t.language.compare(QLatin1String("ru"), Qt::CaseInsensitive) == 0)
            {
                targetTrack = &t;
                break;
            }
        }
        if (targetTrack == nullptr)
        {
            targetTrack = &m_lastProbeResult.audioTracks.first();
        }
        const bool isAac = targetTrack->codecId.startsWith(QLatin1String("A_AAC"), Qt::CaseInsensitive) ||
                           targetTrack->codec.contains(QLatin1String("AAC"), Qt::CaseInsensitive);
        if (isAac && targetTrack->codecDelayNs == 0 && targetTrack->minimumTimestampNs == 0)
        {
            primerWarnings.append(
                QStringLiteral("• У AAC-дорожки #%1 во входном MKV отсутствует тег компенсации праймера "
                               "(CodecDelay = 0).\n"
                               "  Возможна задержка звука ~21–44 мс, унаследованная при сборке MKV. При наличии "
                               "исходного .wav / .flac укажите его в поле «Внешнее аудио (WAV)».")
                    .arg(targetTrack->id));
        }
    }

    if (!primerWarnings.isEmpty())
    {
        const auto primerReply = QMessageBox::warning(
            this, QStringLiteral("Предупреждение о задержке аудио (праймер)"),
            QStringLiteral("Обнаружен риск рассинхрона аудио:\n\n%1\n\nПродолжить рендер всё равно?")
                .arg(primerWarnings.join(QStringLiteral("\n\n"))),
            QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
        if (primerReply != QMessageBox::Ok)
        {
            return;
        }
    }

    if (outInfo.exists())
    {
        const auto overwriteReply =
            QMessageBox::warning(this, QStringLiteral("Подтверждение перезаписи"),
                                 QStringLiteral("Файл уже существует:\n%1\n\nПерезаписать существующий файл?")
                                     .arg(QDir::toNativeSeparators(outInfo.absoluteFilePath())),
                                 QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
        if (overwriteReply != QMessageBox::Ok)
        {
            return;
        }
    }

    QSettings settings;
    settings.setValue("manualRender/lastUsedPreset", ui->renderPresetComboBox->currentText());
    settings.setValue(QStringLiteral("manualRender/forceReencodeAudioAac"),
                      ui->reencodeAudioAac256CheckBox->isChecked());

    emit renderRequested();
}

void ManualRenderWidget::setRendering(bool rendering)
{
    ui->renderButton->setDisabled(rendering);
}

QString ManualRenderWidget::getCurrentPresetName() const
{
    return ui->renderPresetComboBox->currentText();
}

bool ManualRenderWidget::isReencodeAudioAac() const
{
    return ui->reencodeAudioAac256CheckBox->isChecked();
}

QString ManualRenderWidget::chapterTimingSourcePath() const
{
    const QString externalPath = ui->chaptersExternalPathManualEdit->text().trimmed();
    if (!externalPath.isEmpty())
    {
        return externalPath;
    }
    if (ui->transferEmbeddedChaptersCheckBox->isChecked())
    {
        return ui->inputMkvPathEdit->text().trimmed();
    }
    return QString();
}

void ManualRenderWidget::analyzeMkvForSubtitles(const QString& path)
{
    if (path == m_lastProbedPath && (m_isProbing || ui->subtitleTrackComboBox->count() > 0))
    {
        return;
    }
    m_lastProbedPath = path;
    m_lastProbeResult = MediaProbeResult();
    m_isProbing = true;
    ui->subtitleTrackComboBox->clear();
    ui->subtitleTrackComboBox->addItem("Анализ файла...");
    ui->subtitleTrackComboBox->setEnabled(false);
    ui->internalSubsRadio->setEnabled(false);

    const QString mkvmergePath = AppSettings::instance().mkvmergePath();
    m_mediaProbe->probeFileAsync(mkvmergePath, path);
}

void ManualRenderWidget::updateHardsubOptions()
{
    bool hardsubEnabled = ui->hardsubCheckBox->isChecked();
    ui->hardsubOptionsGroup->setEnabled(hardsubEnabled);

    if (hardsubEnabled)
    {
        ui->subtitleTrackComboBox->setEnabled(ui->internalSubsRadio->isEnabled() && ui->internalSubsRadio->isChecked());
        ui->externalSubsPathEdit->setEnabled(ui->externalSubsRadio->isChecked());
        ui->browseExternalSubsButton->setEnabled(ui->externalSubsRadio->isChecked());
    }
}

QVariantMap ManualRenderWidget::getParameters() const
{
    QVariantMap params;
    params["inputMkv"] = ui->inputMkvPathEdit->text().trimmed();
    params["outputMp4"] = ui->outputMp4PathEdit->text().trimmed();
    params["renderPresetName"] = ui->renderPresetComboBox->currentText();

    bool useHardsub = ui->hardsubCheckBox->isChecked();
    params["useHardsub"] = useHardsub;
    params["chaptersExternalPath"] = ui->chaptersExternalPathManualEdit->text().trimmed();
    params["transferEmbeddedChapters"] = ui->transferEmbeddedChaptersCheckBox->isChecked();
    params[QStringLiteral("reencodeAudioAac")] = ui->reencodeAudioAac256CheckBox->isChecked();
    params[QStringLiteral("externalAudioPath")] = ui->externalAudioPathEdit->text().trimmed();

    if (useHardsub)
    {
        if (ui->internalSubsRadio->isChecked())
        {
            params["hardsubMode"] = "internal";
            params["subtitleTrackIndex"] = ui->subtitleTrackComboBox->currentData().toInt();
        }
        else
        {
            params["hardsubMode"] = "external";
            params["externalSubsPath"] = ui->externalSubsPathEdit->text().trimmed();
        }
    }

    return params;
}
