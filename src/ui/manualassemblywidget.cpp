#include "manualassemblywidget.h"

#include "appsettings.h"
#include "audioprocessor.h"
#include "fontfinder.h"
#include "manualassembler.h"
#include "mediaprobe.h"
#include "processmanager.h"
#include "styleselectordialog.h"
#include "trackselectordialog.h"
#include "ui_manualassemblywidget.h"

#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

ManualAssemblyWidget::ManualAssemblyWidget(QWidget* parent)
    : QWidget(parent), m_fontFinder(new FontFinder(this)), ui(new Ui::ManualAssemblyWidget)
{
    ui->setupUi(this);

    setAcceptDrops(true);
    const auto lineEdits = findChildren<QLineEdit*>();
    for (auto* le : lineEdits)
    {
        le->setAcceptDrops(false);
    }

    connect(m_fontFinder, &FontFinder::finished, this, &ManualAssemblyWidget::onFontFinderFinished);

    m_mediaProbe = new MediaProbe(this);
    connect(m_mediaProbe, &MediaProbe::finished, this, &ManualAssemblyWidget::onMediaProbeFinished);

    const bool hasNugenAmb = AppSettings::instance().isNugenAmbAvailable();
    ui->normalizeAudioCheckBox->setEnabled(hasNugenAmb);

    connect(ui->convertAudioCheckBox, &QCheckBox::toggled, ui->convertAudioFormatComboBox, &QComboBox::setVisible);
    connect(ui->manualChaptersCustomCheckBox, &QCheckBox::toggled, this,
            [this](bool) { updateChaptersUiVisibility(); });
    connect(ui->tvoeModeCheckBox, &QCheckBox::toggled, this, [this](bool) { updateTvoeUiState(); });
    connect(ui->chapterTimingsButton, &QPushButton::clicked, this,
            [this]() { emit chapterTimingsRequested(chapterTimingSourcePath()); });

    connect(ui->videoPathEdit, &QLineEdit::editingFinished, this,
            [this]()
            {
                const QString path = ui->videoPathEdit->text().trimmed();
                if (QFileInfo::exists(path))
                {
                    updateAutoOutputName(path);
                }
                probeVideoAudioTracks(path, false);
            });

    ui->convertAudioFormatComboBox->setItemData(0, QStringLiteral("auto"));
    ui->convertAudioFormatComboBox->setItemData(1, QStringLiteral("aac"));
    ui->convertAudioFormatComboBox->setItemData(2, QStringLiteral("flac"));
    ui->convertAudioFormatComboBox->setItemData(3, QStringLiteral("eac3"));
    ui->convertAudioFormatComboBox->setVisible(ui->convertAudioCheckBox->isChecked());
    updateChaptersUiVisibility();
    updateTvoeUiState();

    // Настройка пресетов авторов сабов
    ui->subAuthorComboBox->setEditable(true);
    QSettings settings;
    const QString lastSubAuthor = settings.value("ui/lastSubAuthor", "Дубляжная").toString();
    ui->subAuthorComboBox->setCurrentText(lastSubAuthor);

    ui->selectAudioFromVideoButton->setEnabled(false);

    ui->fontsListWidget->setTextElideMode(Qt::ElideNone);
    ui->fontsListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    ui->fontsListWidget->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);

    ui->middleSplitter->setHandleWidth(6);
    ui->middleSplitter->setChildrenCollapsible(false);
    ui->middleSplitter->setStretchFactor(0, 1);
    ui->middleSplitter->setStretchFactor(1, 3);
    if (settings.contains("ui/manualAssemblyMiddleSplitter"))
    {
        ui->middleSplitter->restoreState(settings.value("ui/manualAssemblyMiddleSplitter").toByteArray());
    }
    else
    {
        ui->middleSplitter->setSizes({250, 590});
    }
}

ManualAssemblyWidget::~ManualAssemblyWidget()
{
    QSettings settings;
    settings.setValue("ui/manualAssemblyMiddleSplitter", ui->middleSplitter->saveState());
    delete ui;
}

void ManualAssemblyWidget::refreshToolAvailability()
{
    const bool hasNugenAmb = AppSettings::instance().isNugenAmbAvailable();
    ui->normalizeAudioCheckBox->setEnabled(hasNugenAmb);
    if (!hasNugenAmb)
    {
        ui->normalizeAudioCheckBox->setChecked(false);
    }
}

void ManualAssemblyWidget::probeVideoAudioTracks(const QString& videoPath, bool autoPrompt)
{
    if (videoPath.isEmpty() || !QFileInfo::exists(videoPath))
    {
        if (m_mediaProbe)
        {
            m_mediaProbe->cancel();
        }
        m_lastProbedVideoPath.clear();
        m_videoAudioTracks.clear();
        m_selectedVideoTrackId = -1;
        m_selectedVideoAudioTrackId = -1;
        m_hasAudioInVideo = false;
        m_isProbingVideo = false;
        m_hasProbedCurrentVideo = false;
        m_notifyIfNoAudio = false;
        ui->selectAudioFromVideoButton->setEnabled(false);
        ui->originalAudioPathEdit->setPlaceholderText(QString());
        return;
    }

    if (videoPath == m_lastProbedVideoPath && (m_isProbingVideo || m_hasProbedCurrentVideo))
    {
        return;
    }

    m_lastProbedVideoPath = videoPath;
    m_autoPromptAudio = autoPrompt;
    m_videoAudioTracks.clear();
    m_selectedVideoTrackId = -1;
    m_selectedVideoAudioTrackId = -1;
    m_hasAudioInVideo = false;
    m_isProbingVideo = true;
    m_hasProbedCurrentVideo = false;
    if (!ui->tvoeModeCheckBox->isChecked())
    {
        ui->originalAudioPathEdit->setPlaceholderText("Анализ дорожек видео...");
    }

    const QString ext = QFileInfo(videoPath).suffix().toLower();
    if (ext != "mp4" && ext != "mkv" && ext != "m4v" && ext != "mov" && ext != "ts")
    {
        m_isProbingVideo = false;
        m_notifyIfNoAudio = false;
        ui->selectAudioFromVideoButton->setEnabled(false);
        ui->originalAudioPathEdit->setPlaceholderText(QString());
        return;
    }

    const QString mkvmergeExe = AppSettings::instance().mkvmergePath();
    if (mkvmergeExe.isEmpty() || !QFileInfo::exists(mkvmergeExe))
    {
        m_isProbingVideo = false;
        m_notifyIfNoAudio = false;
        ui->originalAudioPathEdit->setPlaceholderText(QString());
        return;
    }

    m_mediaProbe->probeFileAsync(mkvmergeExe, videoPath);
}

void ManualAssemblyWidget::onMediaProbeFinished(const QString& filePath, const MediaProbeResult& result)
{
    if (filePath != m_lastProbedVideoPath)
    {
        return;
    }

    m_isProbingVideo = false;

    if (!result.ok)
    {
        m_hasProbedCurrentVideo = false;
        ui->originalAudioPathEdit->setPlaceholderText(QString());
        ui->selectAudioFromVideoButton->setEnabled(false);
        if (m_notifyIfNoAudio)
        {
            m_notifyIfNoAudio = false;
            QMessageBox::information(this, "Аудиодорожки", "В выбранном видеофайле не обнаружено аудиодорожек.");
        }
        return;
    }

    m_hasProbedCurrentVideo = true;

    if (!result.videoTracks.isEmpty())
    {
        m_selectedVideoTrackId = result.videoTracks.first().id;
    }
    else
    {
        m_selectedVideoTrackId = 0;
    }

    m_videoAudioTracks = result.audioTracks;

    const bool userExplicitlyClicked = m_notifyIfNoAudio;
    m_notifyIfNoAudio = false;

    const bool tvoeMode = ui->tvoeModeCheckBox->isChecked();
    if (m_videoAudioTracks.isEmpty())
    {
        m_hasAudioInVideo = false;
        m_selectedVideoAudioTrackId = -1;
        ui->selectAudioFromVideoButton->setEnabled(false);
        if (!tvoeMode)
        {
            ui->originalAudioPathEdit->setPlaceholderText(QString());
        }
        if (userExplicitlyClicked)
        {
            QMessageBox::information(this, "Аудиодорожки", "В выбранном видеофайле не обнаружено аудиодорожек.");
        }
    }
    else if (m_videoAudioTracks.size() == 1)
    {
        m_hasAudioInVideo = true;
        m_selectedVideoAudioTrackId = m_videoAudioTracks.first().id;
        ui->selectAudioFromVideoButton->setEnabled(!tvoeMode);
        const auto& t = m_videoAudioTracks.first();
        if (!tvoeMode)
        {
            ui->originalAudioPathEdit->setPlaceholderText(
                QString("Из видео: дорожка #%1 (%2, %3)").arg(t.id).arg(t.language.toUpper()).arg(t.codec));
        }
        if (t.language != "und" && !t.language.isEmpty())
        {
            ui->languageEdit->setText(t.language);
        }
        if (!tvoeMode && userExplicitlyClicked)
        {
            promptUserForAudioTrack(m_videoAudioTracks);
        }
    }
    else
    {
        m_hasAudioInVideo = true;
        ui->selectAudioFromVideoButton->setEnabled(!tvoeMode);
        if (!tvoeMode)
        {
            if (m_autoPromptAudio || userExplicitlyClicked)
            {
                const AudioPromptResult promptRes = promptUserForAudioTrack(m_videoAudioTracks);
                if (promptRes == AudioPromptResult::Cancelled)
                {
                    ui->originalAudioPathEdit->setPlaceholderText(
                        QString("Из видео: найдено %1 аудиодорожек (нажмите «Из видео...»)")
                            .arg(m_videoAudioTracks.size()));
                }
            }
            else
            {
                ui->originalAudioPathEdit->setPlaceholderText(
                    QString("Из видео: найдено %1 аудиодорожек (нажмите «Из видео...»)")
                        .arg(m_videoAudioTracks.size()));
            }
        }
    }
}

ManualAssemblyWidget::AudioPromptResult
ManualAssemblyWidget::promptUserForAudioTrack(const QList<MediaTrackInfo>& tracks)
{
    if (tracks.isEmpty())
    {
        return AudioPromptResult::Cancelled;
    }

    QList<AudioTrackInfo> dialogTracks;
    dialogTracks.reserve(tracks.size());
    for (const auto& t : tracks)
    {
        AudioTrackInfo info;
        info.id = t.id;
        info.codec = t.codec;
        info.name = t.trackName;
        info.language = t.language;
        info.channels = t.channels;
        dialogTracks.append(info);
    }

    TrackSelectorDialog dialog(dialogTracks, this, true);
    if (m_selectedVideoAudioTrackId >= 0)
    {
        dialog.setSelectedTrackId(m_selectedVideoAudioTrackId);
    }

    if (dialog.exec() == QDialog::Accepted)
    {
        m_selectedVideoAudioTrackId = dialog.getSelectedTrackId();
        ui->includeOriginalAudioCheckBox->setChecked(true);
        ui->originalAudioPathEdit->clear();
        for (const auto& t : tracks)
        {
            if (t.id == m_selectedVideoAudioTrackId)
            {
                ui->originalAudioPathEdit->setPlaceholderText(
                    QString("Из видео: дорожка #%1 (%2, %3)").arg(t.id).arg(t.language.toUpper()).arg(t.codec));
                if (t.language != "und" && !t.language.isEmpty())
                {
                    ui->languageEdit->setText(t.language);
                }
                break;
            }
        }
        return AudioPromptResult::Selected;
    }
    if (dialog.wasDeclined())
    {
        m_selectedVideoAudioTrackId = -1;
        ui->includeOriginalAudioCheckBox->setChecked(false);
        ui->originalAudioPathEdit->setPlaceholderText("Звук из видео отключён; укажите отдельный файл");
        return AudioPromptResult::Declined;
    }
    return AudioPromptResult::Cancelled;
}

void ManualAssemblyWidget::on_selectAudioFromVideoButton_clicked()
{
    const QString videoPath = ui->videoPathEdit->text().trimmed();
    if (videoPath.isEmpty() || !QFileInfo::exists(videoPath))
    {
        return;
    }

    if (m_isProbingVideo)
    {
        m_notifyIfNoAudio = true;
        return;
    }

    if (m_videoAudioTracks.isEmpty())
    {
        m_lastProbedVideoPath.clear();
        m_notifyIfNoAudio = true;
        probeVideoAudioTracks(videoPath, true);
        return;
    }

    promptUserForAudioTrack(m_videoAudioTracks);
}

void ManualAssemblyWidget::updateChaptersUiVisibility()
{
    ui->manualChaptersCustomCheckBox->setVisible(true);
    const bool showPathRow = ui->manualChaptersCustomCheckBox->isChecked();
    ui->manualChaptersXmlPathRowWidget->setVisible(showPathRow);
}

bool ManualAssemblyWidget::isTvoeMode() const
{
    return ui->tvoeModeCheckBox->isChecked();
}

void ManualAssemblyWidget::updateTvoeUiState()
{
    const bool tvoe = ui->tvoeModeCheckBox->isChecked();
    ui->tvoeStripSignsCheckBox->setVisible(tvoe);

    ui->convertAudioCheckBox->setEnabled(!tvoe);
    ui->convertAudioFormatComboBox->setEnabled(!tvoe);
    ui->includeOriginalAudioCheckBox->setEnabled(!tvoe);
    ui->originalAudioPathEdit->setEnabled(!tvoe);
    ui->browseOriginalAudio->setEnabled(!tvoe);
    ui->selectAudioFromVideoButton->setEnabled(!tvoe && m_hasAudioInVideo);
    ui->includeSignsCheckBox->setEnabled(!tvoe);
    ui->signsPathEdit->setEnabled(!tvoe);
    ui->browseSigns->setEnabled(!tvoe);
    ui->manualChaptersCustomCheckBox->setEnabled(!tvoe);
    ui->manualChaptersXmlPathRowWidget->setEnabled(!tvoe);
    ui->fontsGroupBox->setEnabled(!tvoe);

    ui->assembleButton->setText(tvoe ? QStringLiteral("Собрать MKV для TVOЁ") : QStringLiteral("Собрать MKV"));

    const QString current = ui->outputFileNameEdit->text().trimmed();
    if (current.isEmpty())
    {
        return;
    }

    QString updated = current;
    static const QRegularExpression tvoePrefixRe(QStringLiteral(R"(^\[DUB\s*x\s*TVO[ЁЕE]\]\s*)"),
                                                 QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression dubPrefixRe(QStringLiteral(R"(^\[DUB\]\s*)"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (tvoe)
    {
        if (!tvoePrefixRe.match(current).hasMatch() && dubPrefixRe.match(current).hasMatch())
        {
            updated = ManualAssembler::deriveTvoeOutputFileName(current);
        }
    }
    else
    {
        if (tvoePrefixRe.match(current).hasMatch())
        {
            updated.replace(tvoePrefixRe, QStringLiteral("[DUB] "));
        }
    }

    if (updated != current)
    {
        const bool wasAuto = (current == m_lastAutoOutputName);
        ui->outputFileNameEdit->setText(updated);
        if (wasAuto)
        {
            m_lastAutoOutputName = updated;
        }
    }
}

bool ManualAssemblyWidget::browseForFile(QLineEdit* lineEdit, const QString& caption, const QString& filter)
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    if (lastDir.isEmpty() && !lineEdit->text().isEmpty())
    {
        lastDir = QFileInfo(lineEdit->text()).absolutePath();
    }
    QString path = QFileDialog::getOpenFileName(this, caption, lastDir, filter);
    if (!path.isEmpty())
    {
        lineEdit->setText(path);
        settings.setValue("ui/lastBrowseDir", QFileInfo(path).absolutePath());
        return true;
    }
    return false;
}

void ManualAssemblyWidget::updateAutoOutputName(const QString& videoPath)
{
    if (videoPath.isEmpty())
    {
        return;
    }
    QString suggested = ManualAssembler::suggestOutputFileName(videoPath);
    if (suggested.isEmpty())
    {
        return;
    }
    if (ui->tvoeModeCheckBox->isChecked())
    {
        suggested = ManualAssembler::deriveTvoeOutputFileName(suggested);
    }
    const QString current = ui->outputFileNameEdit->text().trimmed();
    if (current.isEmpty() || current == m_lastAutoOutputName)
    {
        ui->outputFileNameEdit->setText(suggested);
        m_lastAutoOutputName = suggested;
    }
}

void ManualAssemblyWidget::dragEnterEvent(QDragEnterEvent* event)
{
    if (!ui->assembleButton->isEnabled())
    {
        return;
    }
    if (event->mimeData()->hasUrls())
    {
        static const QSet<QString> supportedExts = {
            QStringLiteral("mp4"),  QStringLiteral("mkv"),  QStringLiteral("m4v"),  QStringLiteral("mov"),
            QStringLiteral("ts"),   QStringLiteral("h264"), QStringLiteral("h265"), QStringLiteral("avc"),
            QStringLiteral("hevc"), QStringLiteral("wav"),  QStringLiteral("w64"),  QStringLiteral("flac"),
            QStringLiteral("aac"),  QStringLiteral("m4a"),  QStringLiteral("mka"),  QStringLiteral("ac3"),
            QStringLiteral("eac3"), QStringLiteral("opus"), QStringLiteral("ass"),  QStringLiteral("srt"),
            QStringLiteral("xml"),  QStringLiteral("ttf"),  QStringLiteral("otf"),  QStringLiteral("ttc")};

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

void ManualAssemblyWidget::dropEvent(QDropEvent* event)
{
    if (!ui->assembleButton->isEnabled())
    {
        return;
    }
    const QList<QUrl> urls = event->mimeData()->urls();
    if (urls.isEmpty())
    {
        return;
    }

    const bool tvoeMode = ui->tvoeModeCheckBox->isChecked();
    const QSet<QString> videoExts = {QStringLiteral("mp4"),  QStringLiteral("mkv"), QStringLiteral("m4v"),
                                     QStringLiteral("mov"),  QStringLiteral("ts"),  QStringLiteral("h264"),
                                     QStringLiteral("h265"), QStringLiteral("avc"), QStringLiteral("hevc")};
    const QSet<QString> audioExts = {QStringLiteral("wav"), QStringLiteral("w64"),  QStringLiteral("flac"),
                                     QStringLiteral("aac"), QStringLiteral("m4a"),  QStringLiteral("mka"),
                                     QStringLiteral("ac3"), QStringLiteral("eac3"), QStringLiteral("opus")};
    const QSet<QString> subExts = {QStringLiteral("ass"), QStringLiteral("srt")};
    const QSet<QString> fontExts = {QStringLiteral("ttf"), QStringLiteral("otf"), QStringLiteral("ttc")};

    QString droppedVideoPath;
    QStringList droppedAudioPaths;

    for (const QUrl& url : urls)
    {
        const QString path = url.toLocalFile();
        if (path.isEmpty() || !QFileInfo::exists(path))
        {
            continue;
        }

        const QFileInfo fi(path);
        const QString ext = fi.suffix().toLower();

        if (videoExts.contains(ext))
        {
            ui->videoPathEdit->setText(path);
            ui->includeVideoCheckBox->setChecked(true);
            updateAutoOutputName(path);
            droppedVideoPath = path;
        }
        else if (audioExts.contains(ext))
        {
            droppedAudioPaths.append(path);
        }
        else if (subExts.contains(ext))
        {
            if (tvoeMode)
            {
                ui->subtitlesPathEdit->setText(path);
                ui->includeSubtitlesCheckBox->setChecked(true);
            }
            else
            {
                const QString fileNameLower = fi.fileName().toLower();
                if (fileNameLower.contains(QLatin1String("sign")) ||
                    fileNameLower.contains(QString::fromUtf8("надпис")))
                {
                    ui->signsPathEdit->setText(path);
                    ui->includeSignsCheckBox->setChecked(true);
                }
                else
                {
                    ui->subtitlesPathEdit->setText(path);
                    ui->includeSubtitlesCheckBox->setChecked(true);
                }
            }
        }
        else if (ext == QLatin1String("xml"))
        {
            if (!tvoeMode)
            {
                ui->chaptersXmlPathManualAssemblyEdit->setText(path);
                ui->manualChaptersCustomCheckBox->setChecked(true);
                updateChaptersUiVisibility();
            }
        }
        else if (fontExts.contains(ext))
        {
            if (!tvoeMode)
            {
                bool alreadyExists = false;
                for (int i = 0; i < ui->fontsListWidget->count(); ++i)
                {
                    if (ui->fontsListWidget->item(i)->data(Qt::UserRole).toString() == path)
                    {
                        alreadyExists = true;
                        break;
                    }
                }
                if (!alreadyExists)
                {
                    auto* item = new QListWidgetItem(fi.fileName() + tr(" - добавлен вручную"), ui->fontsListWidget);
                    item->setForeground(Qt::magenta);
                    item->setData(Qt::UserRole, path);
                    item->setToolTip(path);
                }
            }
        }
    }

    if (!droppedAudioPaths.isEmpty())
    {
        if (tvoeMode)
        {
            ui->russianAudioPathEdit->setText(droppedAudioPaths.last());
            ui->includeRussianAudioCheckBox->setChecked(true);
        }
        else if (droppedAudioPaths.size() == 1)
        {
            const QString& path = droppedAudioPaths.first();
            const QString ext = QFileInfo(path).suffix().toLower();
            if (ext == QLatin1String("wav") || ext == QLatin1String("w64") ||
                ui->russianAudioPathEdit->text().trimmed().isEmpty())
            {
                ui->russianAudioPathEdit->setText(path);
                ui->includeRussianAudioCheckBox->setChecked(true);
            }
            else
            {
                ui->originalAudioPathEdit->setText(path);
                ui->includeOriginalAudioCheckBox->setChecked(true);
            }
        }
        else
        {
            QString rusCandidate;
            QString origCandidate;
            for (const QString& path : droppedAudioPaths)
            {
                const QString ext = QFileInfo(path).suffix().toLower();
                const QString baseLower = QFileInfo(path).fileName().toLower();
                const bool looksRussian = ext == QLatin1String("wav") || ext == QLatin1String("w64") ||
                                          baseLower.contains(QLatin1String("rus")) ||
                                          baseLower.contains(QString::fromUtf8("рус"));
                if (rusCandidate.isEmpty() && (looksRussian || !origCandidate.isEmpty()))
                {
                    rusCandidate = path;
                }
                else if (origCandidate.isEmpty())
                {
                    origCandidate = path;
                }
            }
            if (rusCandidate.isEmpty())
            {
                rusCandidate = droppedAudioPaths.first();
                if (origCandidate == rusCandidate)
                {
                    origCandidate = (droppedAudioPaths.size() > 1) ? droppedAudioPaths.at(1) : QString();
                }
            }
            ui->russianAudioPathEdit->setText(rusCandidate);
            ui->includeRussianAudioCheckBox->setChecked(true);
            if (!origCandidate.isEmpty())
            {
                ui->originalAudioPathEdit->setText(origCandidate);
                ui->includeOriginalAudioCheckBox->setChecked(true);
            }
        }
    }

    event->acceptProposedAction();

    if (!droppedVideoPath.isEmpty())
    {
        QTimer::singleShot(
            0, this, [this, droppedVideoPath]()
            { probeVideoAudioTracks(droppedVideoPath, ui->originalAudioPathEdit->text().trimmed().isEmpty()); });
    }
}

void ManualAssemblyWidget::on_browseVideo_clicked()
{
    if (browseForFile(ui->videoPathEdit, "Выберите видеофайл",
                      "Видеофайлы (*.mp4 *.mkv *.h264 *.h265 *.avc *.hevc *.mov *.ts);;Все файлы (*)"))
    {
        ui->includeVideoCheckBox->setChecked(true);
        const QString path = ui->videoPathEdit->text().trimmed();
        if (!path.isEmpty())
        {
            probeVideoAudioTracks(path, true);
            updateAutoOutputName(path);
        }
    }
}

void ManualAssemblyWidget::on_browseOriginalAudio_clicked()
{
    if (browseForFile(ui->originalAudioPathEdit, "Выберите оригинальную аудиодорожку",
                      "Аудиофайлы (*.aac *.ac3 *.eac3 *.flac *.wav *.opus *.m4a *.mka);;Все файлы (*)"))
    {
        ui->includeOriginalAudioCheckBox->setChecked(true);
    }
}

void ManualAssemblyWidget::on_browseRussianAudio_clicked()
{
    if (browseForFile(ui->russianAudioPathEdit, "Выберите русскую аудиодорожку",
                      "Аудиофайлы (*.wav *.w64 *.eac3 *.aac *.flac *.m4a *.mka);;Все файлы (*)"))
    {
        ui->includeRussianAudioCheckBox->setChecked(true);
    }
}

void ManualAssemblyWidget::on_browseSubtitles_clicked()
{
    if (browseForFile(ui->subtitlesPathEdit, "Выберите файл полных субтитров", "Subtitles (*.ass *.srt)"))
    {
        ui->includeSubtitlesCheckBox->setChecked(true);
    }
}

void ManualAssemblyWidget::on_browseSigns_clicked()
{
    if (browseForFile(ui->signsPathEdit, "Выберите файл надписей", "Subtitles (*.ass *.srt)"))
    {
        ui->includeSignsCheckBox->setChecked(true);
    }
}

void ManualAssemblyWidget::on_analyzeSubsButton_clicked()
{
    QStringList filesToAnalyze;
    if (!ui->subtitlesPathEdit->text().isEmpty())
    {
        filesToAnalyze << ui->subtitlesPathEdit->text();
    }
    if (!ui->signsPathEdit->text().isEmpty())
    {
        filesToAnalyze << ui->signsPathEdit->text();
    }

    if (filesToAnalyze.isEmpty())
    {
        QMessageBox::warning(this, "Ошибка", "Выберите хотя бы один файл субтитров для анализа.");
        return;
    }

    ui->analyzeSubsButton->setEnabled(false);
    ui->analyzeSubsButton->setText("Анализ...");
    m_fontFinder->findFontsInSubs(filesToAnalyze);
}

void ManualAssemblyWidget::on_addFontsButton_clicked()
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    QStringList paths = QFileDialog::getOpenFileNames(this, "Выберите файлы шрифтов", lastDir,
                                                      "Файлы шрифтов (*.ttf *.otf *.ttc);;Все файлы (*)");
    if (!paths.isEmpty())
    {
        settings.setValue("ui/lastBrowseDir", QFileInfo(paths.first()).absolutePath());
    }

    for (const QString& path : paths)
    {
        bool alreadyExists = false;
        for (int i = 0; i < ui->fontsListWidget->count(); ++i)
        {
            if (ui->fontsListWidget->item(i)->data(Qt::UserRole).toString() == path)
            {
                alreadyExists = true;
                break;
            }
        }
        if (!alreadyExists)
        {
            auto* item =
                new QListWidgetItem(QFileInfo(path).fileName() + tr(" - добавлен вручную"), ui->fontsListWidget);
            item->setForeground(Qt::magenta);
            item->setData(Qt::UserRole, path);
            item->setToolTip(path);
        }
    }
}

void ManualAssemblyWidget::on_clearFontsButton_clicked()
{
    clearFontsList();
}

void ManualAssemblyWidget::clearFontsList()
{
    ui->fontsListWidget->clear();
}

QVariantMap ManualAssemblyWidget::getParameters() const
{
    QVariantMap params;
    params["isManualMode"] = true;
    const bool tvoeMode = ui->tvoeModeCheckBox->isChecked();
    params[QStringLiteral("tvoeMode")] = tvoeMode;

    if (ui->includeVideoCheckBox->isChecked())
    {
        const QString videoPath = ui->videoPathEdit->text().trimmed();
        if (!videoPath.isEmpty())
        {
            params["videoPath"] = videoPath;
            params["videoTrackId"] = (m_selectedVideoTrackId >= 0) ? m_selectedVideoTrackId : 0;
        }
    }

    if (!tvoeMode && ui->includeOriginalAudioCheckBox->isChecked())
    {
        const QString separateAudio = ui->originalAudioPathEdit->text().trimmed();
        if (!separateAudio.isEmpty())
        {
            params["originalAudioPath"] = separateAudio;
            params["useAudioFromVideo"] = false;
        }
        else if (m_hasAudioInVideo && m_selectedVideoAudioTrackId >= 0)
        {
            params["useAudioFromVideo"] = true;
            params["audioTrackFromVideoId"] = m_selectedVideoAudioTrackId;
            for (const MediaTrackInfo& t : m_videoAudioTracks)
            {
                if (t.id == m_selectedVideoAudioTrackId)
                {
                    params[QStringLiteral("audioTrackFromVideoTypeIndex")] = t.typeIndex;
                    break;
                }
            }
        }
    }
    else
    {
        params["useAudioFromVideo"] = false;
    }

    if (ui->includeRussianAudioCheckBox->isChecked())
    {
        const QString rus = ui->russianAudioPathEdit->text().trimmed();
        if (!rus.isEmpty())
        {
            params["russianAudioPath"] = rus;
        }
    }
    if (ui->includeSubtitlesCheckBox->isChecked())
    {
        const QString subs = ui->subtitlesPathEdit->text().trimmed();
        if (!subs.isEmpty())
        {
            params["subtitlesPath"] = subs;
        }
    }
    if (!tvoeMode && ui->includeSignsCheckBox->isChecked())
    {
        const QString signs = ui->signsPathEdit->text().trimmed();
        if (!signs.isEmpty())
        {
            params["signsPath"] = signs;
        }
    }

    params["normalizeAudio"] = ui->normalizeAudioCheckBox->isChecked();
    params["convertAudio"] = tvoeMode ? false : ui->convertAudioCheckBox->isChecked();

    if (tvoeMode)
    {
        params["useCustomChaptersXml"] = false;
        params[QStringLiteral("tvoeStripSigns")] = ui->tvoeStripSignsCheckBox->isChecked();
        params[QStringLiteral("tvoeSignStyles")] = m_tvoeSelectedSignStyles;
    }
    else
    {
        const bool useCustomChapters =
            ui->manualChaptersCustomCheckBox->isVisible() && ui->manualChaptersCustomCheckBox->isChecked();
        params["useCustomChaptersXml"] = useCustomChapters;
        if (useCustomChapters)
        {
            const QString chaptersPath = ui->chaptersXmlPathManualAssemblyEdit->text().trimmed();
            if (!chaptersPath.isEmpty())
            {
                params["chaptersXmlPath"] = chaptersPath;
            }
        }
    }

    if (params["convertAudio"].toBool())
    {
        QString selectedFormat = ui->convertAudioFormatComboBox->currentData().toString();
        if (selectedFormat.isEmpty())
        {
            switch (ui->convertAudioFormatComboBox->currentIndex())
            {
            case 0:
                selectedFormat = QStringLiteral("auto");
                break;
            case 1:
                selectedFormat = QStringLiteral("aac");
                break;
            case 2:
                selectedFormat = QStringLiteral("flac");
                break;
            default:
                selectedFormat = QStringLiteral("eac3");
                break;
            }
        }
        params["convertAudioFormat"] = selectedFormat;
    }

    params["workDir"] = ui->workDirEdit->text().trimmed();
    QString outputName = ui->outputFileNameEdit->text().trimmed();
    if (!outputName.isEmpty() && !outputName.endsWith(".mkv", Qt::CaseInsensitive))
    {
        outputName += ".mkv";
    }
    if (tvoeMode && !outputName.isEmpty())
    {
        outputName = ManualAssembler::deriveTvoeOutputFileName(outputName);
    }
    params["outputName"] = outputName;

    if (!tvoeMode)
    {
        QStringList fontPaths;
        for (int i = 0; i < ui->fontsListWidget->count(); ++i)
        {
            QString path = ui->fontsListWidget->item(i)->data(Qt::UserRole).toString();
            if (!path.isEmpty())
            {
                fontPaths.append(path);
            }
        }
        params["fontPaths"] = fontPaths;
    }

    params["studio"] = ui->studioEdit->text().trimmed();
    params["language"] = ui->languageEdit->text().trimmed();
    const QString subAuthor = ui->subAuthorComboBox->currentText().trimmed();
    params["subAuthor"] = subAuthor;
    params["addTb"] = false;

    return params;
}

QString ManualAssemblyWidget::chapterTimingSourcePath() const
{
    const bool useCustomXml =
        ui->manualChaptersCustomCheckBox->isVisible() && ui->manualChaptersCustomCheckBox->isChecked();
    if (useCustomXml)
    {
        const QString chaptersXml = ui->chaptersXmlPathManualAssemblyEdit->text().trimmed();
        if (!chaptersXml.isEmpty())
        {
            return chaptersXml;
        }
    }
    return ui->videoPathEdit->text().trimmed();
}

void ManualAssemblyWidget::on_assembleButton_clicked()
{
    if (m_isProbingVideo)
    {
        QMessageBox::information(this, "Анализ видео", "Подождите секунду, идёт анализ дорожек видеофайла.");
        return;
    }

    const bool tvoe = ui->tvoeModeCheckBox->isChecked();
    if (!tvoe && ui->includeOriginalAudioCheckBox->isChecked() && ui->originalAudioPathEdit->text().trimmed().isEmpty())
    {
        if (m_videoAudioTracks.size() > 1 && m_selectedVideoAudioTrackId < 0)
        {
            const AudioPromptResult promptRes = promptUserForAudioTrack(m_videoAudioTracks);
            if (promptRes == AudioPromptResult::Cancelled)
            {
                return;
            }
        }
    }

    m_tvoeSelectedSignStyles.clear();
    if (tvoe)
    {
        if (ui->includeRussianAudioCheckBox->isChecked())
        {
            const QString rusPath = ui->russianAudioPathEdit->text().trimmed();
            if (!rusPath.isEmpty())
            {
                const QString ext = QFileInfo(rusPath).suffix().toLower();
                if (ext != QLatin1String("wav") && ext != QLatin1String("w64") && ext != QLatin1String("flac"))
                {
                    QMessageBox::warning(this, "Режим TVOЁ", "Для TVOЁ требуется несжатое аудио (WAV/W64 или FLAC).");
                    return;
                }
            }
        }

        if (ui->tvoeStripSignsCheckBox->isChecked() && ui->includeSubtitlesCheckBox->isChecked())
        {
            const QString subsPath = ui->subtitlesPathEdit->text().trimmed();
            if (!subsPath.isEmpty() && QFileInfo::exists(subsPath) &&
                (subsPath.endsWith(QLatin1String(".ass"), Qt::CaseInsensitive) ||
                 subsPath.endsWith(QLatin1String(".ssa"), Qt::CaseInsensitive)))
            {
                StyleSelectorDialog dialog(this);
                dialog.analyzeFile(subsPath);
                if (dialog.exec() != QDialog::Accepted)
                {
                    return;
                }
                m_tvoeSelectedSignStyles = dialog.getSelectedStyles();
            }
        }
    }

    const QVariantMap params = getParameters();
    if (!params.contains("videoPath") && !params.contains("russianAudioPath"))
    {
        QMessageBox::warning(this, "Сборка MKV", "Необходимо указать как минимум видеофайл или русскую аудиодорожку.");
        return;
    }

    if (params.value("outputName").toString().isEmpty())
    {
        QMessageBox::warning(this, "Ошибка", "Укажите имя выходного файла.");
        return;
    }

    const QString resolvedOutputPath = ManualAssembler::computeOutputPath(params);
    QString conflictingInput;
    if (ManualAssembler::conflictsWithInputPaths(resolvedOutputPath, params, &conflictingInput))
    {
        QMessageBox::critical(
            this, QStringLiteral("Ошибка пути сохранения"),
            QStringLiteral("Выходной файл совпадает с одним из входных файлов:\n%1\n\nПерезапись исходного файла "
                           "запрещена. Укажите другое имя выходного файла или другую папку сохранения.")
                .arg(QDir::toNativeSeparators(conflictingInput)));
        return;
    }

    if (!tvoe)
    {
        QStringList primerWarnings;
        const QString rusPath = params.value(QStringLiteral("russianAudioPath")).toString().trimmed();
        const QString origPath = params.value(QStringLiteral("originalAudioPath")).toString().trimmed();
        const QString videoPath = params.value(QStringLiteral("videoPath")).toString().trimmed();
        const bool convertRus = params.value(QStringLiteral("convertAudio"), false).toBool();

        auto checkAudioInputPrimer = [&](const QString& path, const QString& roleName, bool willConvert)
        {
            if (path.isEmpty())
            {
                return;
            }
            const QString ext = QFileInfo(path).suffix().toLower();
            if (ext == QLatin1String("aac"))
            {
                primerWarnings.append(
                    QStringLiteral("• %1 («%2») указано в голом формате ADTS (.aac).\n"
                                   "  В формате .aac отсутствует тег компенсации праймера (CodecDelay / Edit List), "
                                   "поэтому звук будет отставать на ~21–44 мс%3. Рекомендуется использовать "
                                   ".wav / .flac / .mka / .m4a.")
                        .arg(roleName, QFileInfo(path).fileName(),
                             willConvert ? QStringLiteral(" и повторно сожмётся с потерей качества") : QString()));
            }
            else if ((ext == QLatin1String("mka") || ext == QLatin1String("mkv")) && QFileInfo::exists(path))
            {
                ProcessManager probeRunner(this);
                const AudioSyncVerifyResult syncRes = AudioProcessor::verifyMkvAudioSync(path, &probeRunner);
                if (!syncRes.ok)
                {
                    primerWarnings.append(
                        QStringLiteral("• %1 («%2»):\n  %3")
                            .arg(roleName, QFileInfo(path).fileName(), syncRes.warnings.join(QStringLiteral("\n  "))));
                }
            }
        };

        checkAudioInputPrimer(rusPath, QStringLiteral("Русское аудио"), convertRus);
        checkAudioInputPrimer(origPath, QStringLiteral("Оригинальное аудио"), false);

        auto isMp4FamilyExt = [](const QString& p)
        {
            const QString ext = QFileInfo(p).suffix().toLower();
            return ext == QLatin1String("m4a") || ext == QLatin1String("mp4") || ext == QLatin1String("m4v") ||
                   ext == QLatin1String("mov");
        };
        const bool needsMkvpropedit = (!rusPath.isEmpty() && isMp4FamilyExt(rusPath)) ||
                                      (!origPath.isEmpty() && isMp4FamilyExt(origPath)) ||
                                      (params.value(QStringLiteral("useAudioFromVideo"), false).toBool() &&
                                       !videoPath.isEmpty() && isMp4FamilyExt(videoPath));
        if (needsMkvpropedit)
        {
            const QString mkvpropeditExe = AppSettings::instance().mkvpropeditPath();
            if (mkvpropeditExe.isEmpty() || !QFileInfo::exists(mkvpropeditExe))
            {
                primerWarnings.append(
                    QStringLiteral("• Не найден mkvpropedit.exe (папка tools/). Автоматический перенос MP4 Edit List "
                                   "в Matroska CodecDelay без перекодирования будет недоступен — возможен сдвиг "
                                   "праймера на ~21–44 мс."));
            }
        }

        if (!primerWarnings.isEmpty())
        {
            const auto primerReply = QMessageBox::warning(
                this, QStringLiteral("Предупреждение о задержке аудио (праймер)"),
                QStringLiteral("Обнаружен риск рассинхрона аудио в MKV:\n\n%1\n\nПродолжить сборку всё равно?")
                    .arg(primerWarnings.join(QStringLiteral("\n\n"))),
                QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
            if (primerReply != QMessageBox::Ok)
            {
                return;
            }
        }
    }

    if (!resolvedOutputPath.isEmpty() && QFileInfo::exists(resolvedOutputPath))
    {
        const auto overwriteReply =
            QMessageBox::warning(this, QStringLiteral("Подтверждение перезаписи"),
                                 QStringLiteral("Файл уже существует:\n%1\n\nПерезаписать существующий файл?")
                                     .arg(QDir::toNativeSeparators(QFileInfo(resolvedOutputPath).absoluteFilePath())),
                                 QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
        if (overwriteReply != QMessageBox::Ok)
        {
            return;
        }
    }

    // Сохраняем последнего автора сабов
    QSettings settings;
    settings.setValue("ui/lastSubAuthor", ui->subAuthorComboBox->currentText().trimmed());

    if (!tvoe)
    {
        bool fontsMissing = false;
        for (int i = 0; i < ui->fontsListWidget->count(); ++i)
        {
            QListWidgetItem* item = ui->fontsListWidget->item(i);
            if (item->foreground().color() == Qt::red)
            {
                fontsMissing = true;
                break;
            }
        }

        if (fontsMissing)
        {
            auto reply =
                QMessageBox::question(this, "Отсутствуют шрифты",
                                      "Некоторые шрифты не были найдены в системе (отмечены красным). Субтитры "
                                      "могут отображаться некорректно.\n\n"
                                      "Вы уверены, что хотите продолжить сборку?",
                                      QMessageBox::Yes | QMessageBox::No);
            if (reply == QMessageBox::No)
            {
                return;
            }
        }
    }

    emit assemblyRequested();
}

void ManualAssemblyWidget::on_browseWorkDirButton_clicked()
{
    QSettings settings;
    QString startDir = settings.value("ui/lastBrowseDir").toString();
    if (startDir.isEmpty())
    {
        const QString currentWorkDir = ui->workDirEdit->text().trimmed();
        if (!currentWorkDir.isEmpty())
        {
            startDir = currentWorkDir;
        }
        else
        {
            const QString videoPath = ui->videoPathEdit->text().trimmed();
            if (!videoPath.isEmpty())
            {
                startDir = QFileInfo(videoPath).absolutePath();
            }
        }
    }

    const QString dir = QFileDialog::getExistingDirectory(this, "Выберите рабочую папку", startDir);
    if (!dir.isEmpty())
    {
        ui->workDirEdit->setText(dir);
        settings.setValue("ui/lastBrowseDir", dir);
    }
}

void ManualAssemblyWidget::on_openWorkDirButton_clicked()
{
    QString targetDir;
    const QString workDir = ui->workDirEdit->text().trimmed();
    if (!workDir.isEmpty() && QDir(workDir).exists())
    {
        targetDir = workDir;
    }
    else
    {
        const QString videoPath = ui->videoPathEdit->text().trimmed();
        const QString videoDir = videoPath.isEmpty() ? QString() : QFileInfo(videoPath).absolutePath();
        if (!videoDir.isEmpty() && QDir(videoDir).exists())
        {
            targetDir = videoDir;
        }
        else
        {
            const QString rusPath = ui->russianAudioPathEdit->text().trimmed();
            const QString rusDir = rusPath.isEmpty() ? QString() : QFileInfo(rusPath).absolutePath();
            if (!rusDir.isEmpty() && QDir(rusDir).exists())
            {
                targetDir = rusDir;
            }
        }
    }

    if (targetDir.isEmpty())
    {
        QMessageBox::information(this, "Открыть папку",
                                 "Не удалось определить существующую папку сохранения. Укажите путь сохранения "
                                 "или выберите видео/аудио файл.");
        return;
    }

    QDesktopServices::openUrl(QUrl::fromLocalFile(targetDir));
}

void ManualAssemblyWidget::on_browseChaptersXmlManualAssemblyButton_clicked()
{
    browseForFile(ui->chaptersXmlPathManualAssemblyEdit, "Выберите XML глав",
                  "Matroska chapters (*.xml);;Все файлы (*)");
}

void ManualAssemblyWidget::onFontFinderFinished(const FontFinderResult& result)
{
    ui->analyzeSubsButton->setEnabled(true);
    ui->analyzeSubsButton->setText("Анализировать субтитры");

    ui->fontsListWidget->clear();

    for (const FoundFontInfo& fontInfo : result.foundFonts)
    {
        auto* item = new QListWidgetItem(QString("%1 - НАЙДЕН -> %2").arg(fontInfo.familyName).arg(fontInfo.path));
        item->setForeground(Qt::darkGreen);
        item->setData(Qt::UserRole, fontInfo.path);
        item->setToolTip(fontInfo.path);
        ui->fontsListWidget->addItem(item);
    }

    for (const QString& fontName : result.notFoundFontNames)
    {
        auto* item = new QListWidgetItem(QString("%1 - НЕ НАЙДЕН В СИСТЕМЕ").arg(fontName));
        item->setForeground(Qt::red);
        ui->fontsListWidget->addItem(item);
    }

    if (ui->fontsListWidget->count() == 0)
    {
        QMessageBox::warning(this, "Анализ завершен", "Не удалось найти информацию о шрифтах в указанных файлах.");
    }
}

void ManualAssemblyWidget::setAssembling(bool assembling)
{
    ui->assembleButton->setDisabled(assembling);
}
