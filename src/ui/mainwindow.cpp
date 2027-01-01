#include "mainwindow.h"

#include "appsettings.h"
#include "chaptertimingsdialog.h"
#include "manualassembler.h"
#include "manualextractionwidget.h"
#include "manualrenderer.h"
#include "postgenerator.h"
#include "settingsdialog.h"
#include "setupwizarddialog.h"
#include "styleselectordialog.h"
#include "templateeditor.h"
#include "torrentselectordialog.h"
#include "trackselectordialog.h"
#include "ui_mainwindow.h"

#include <QCloseEvent>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QMetaObject>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QThread>

static QString logCategoryToString(LogCategory category)
{
    switch (category)
    {
    case LogCategory::APP:
        return "APP";
    case LogCategory::FFMPEG:
        return "FFMPEG";
    case LogCategory::MKVTOOLNIX:
        return "MKVTOOLNIX";
    case LogCategory::QBITTORRENT:
        return "QBITTORRENT";
    case LogCategory::DEBUG:
        return "DEBUG";
    }
    return "UNKNOWN";
}

static QString logLevelToString(LogLevel level)
{
    switch (level)
    {
    case LogLevel::Info:
        return "INFO";
    case LogLevel::Warning:
        return "WARN";
    case LogLevel::Error:
        return "ERROR";
    case LogLevel::Success:
        return "SUCCESS";
    }
    return "INFO";
}

[[nodiscard]] static QString trimTrailingAsciiSpaces(const QString& s)
{
    qsizetype end = s.size();
    while (end > 0 && s.at(end - 1).isSpace())
    {
        --end;
    }
    return s.left(end);
}

class LogLevelHighlighter final : public QSyntaxHighlighter
{
public:
    explicit LogLevelHighlighter(QTextDocument* parent) : QSyntaxHighlighter(parent)
    {
    }

protected:
    void highlightBlock(const QString& text) override
    {
        static const QRegularExpression headerRe(QStringLiteral(R"(^\[([^\]]+)\]\[([^\]]+)\])"));
        const QRegularExpressionMatch hm = headerRe.match(text);
        const QString category = hm.hasMatch() ? hm.captured(1) : QString();
        const QString level = hm.hasMatch() ? hm.captured(2) : QString();

        auto paintWholeLine = [&](const QColor& fg, const QColor& bg)
        {
            QTextCharFormat fmt;
            if (fg.isValid())
            {
                fmt.setForeground(fg);
            }
            if (bg.isValid())
            {
                fmt.setBackground(bg);
            }
            // QSyntaxHighlighter::setFormat takes int length; QString::size() is qsizetype.
            setFormat(0, static_cast<int>(text.size()), fmt);
        };

        if (level == QStringLiteral("ERROR") || text.contains(QStringLiteral("[ERROR]")))
        {
            paintWholeLine(QColor(220, 70, 70), QColor(180, 50, 50, 55));
            return;
        }
        if (level == QStringLiteral("WARN") || text.contains(QStringLiteral("[WARN]")))
        {
            paintWholeLine(QColor(230, 150, 40), QColor(200, 120, 30, 50));
            return;
        }
        if (level == QStringLiteral("SUCCESS") || text.contains(QStringLiteral("[SUCCESS]")))
        {
            paintWholeLine(QColor(70, 190, 110), QColor(40, 140, 80, 45));
            return;
        }

        if (category == QStringLiteral("FFMPEG"))
        {
            paintWholeLine(QColor(), QColor(70, 130, 200, 58));
            return;
        }
        if (category == QStringLiteral("MKVTOOLNIX"))
        {
            paintWholeLine(QColor(), QColor(120, 80, 170, 52));
            return;
        }
        if (category == QStringLiteral("QBITTORRENT"))
        {
            paintWholeLine(QColor(), QColor(60, 140, 90, 48));
            return;
        }
        if (category == QStringLiteral("DEBUG"))
        {
            paintWholeLine(QColor(), QColor(90, 90, 100, 40));
            return;
        }
        if (category == QStringLiteral("APP"))
        {
            paintWholeLine(QColor(), QColor(85, 90, 100, 38));
            return;
        }
    }
};

static QString newTemplateDraftFilePath()
{
    QDir templatesDir(QDir(QCoreApplication::applicationDirPath()).filePath("templates"));
    if (!templatesDir.exists())
    {
        templatesDir.mkpath(".");
    }
    return templatesDir.filePath(".new_template_draft.json");
}

static QDir templatesStorageDir()
{
    QDir templatesDir(QDir(QCoreApplication::applicationDirPath()).filePath("templates"));
    if (!templatesDir.exists())
    {
        templatesDir.mkpath(".");
    }

    // One-time migration from AppData back to local templates folder
    const QString appDataPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir appDataDir(QDir(appDataPath).filePath("templates"));
    if (appDataDir.exists() && templatesDir.entryList({"*.json"}, QDir::Files).isEmpty())
    {
        const QStringList appDataFiles = appDataDir.entryList({"*.json"}, QDir::Files);
        for (const QString& fileName : appDataFiles)
        {
            QFile::copy(appDataDir.filePath(fileName), templatesDir.filePath(fileName));
        }
    }

    return templatesDir;
}

static bool loadTemplateFromJsonFile(const QString& filePath, ReleaseTemplate& outTemplate)
{
    QFile draftFile(filePath);
    if (!draftFile.open(QIODevice::ReadOnly))
    {
        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(draftFile.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
    {
        return false;
    }

    outTemplate.read(doc.object());
    return !outTemplate.templateName.isEmpty();
}

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent), ui(new Ui::MainWindow), m_currentWorker(nullptr)
{
    ui->setupUi(this);
    if (!QCoreApplication::applicationVersion().isEmpty())
    {
        setWindowTitle(QStringLiteral("DubbingTool v%1").arg(QCoreApplication::applicationVersion()));
    }
    new LogLevelHighlighter(ui->logOutput->document());
    setWindowIcon(QIcon(":/icon.png"));
    qRegisterMetaType<ChapterMarker>("ChapterMarker");
    qRegisterMetaType<QList<ChapterMarker>>("QList<ChapterMarker>");
    qRegisterMetaType<ChapterTimingSeconds>();
    qRegisterMetaType<QList<ChapterTimingSeconds>>();
    qRegisterMetaType<UserInputRequest>();
    qRegisterMetaType<UserInputResponse>();

    QSettings settings;
    restoreGeometry(settings.value("ui/mainWindowGeometry").toByteArray());
    restoreState(settings.value("ui/mainWindowState").toByteArray());

    m_manualExtractionWidget = ui->extractTab;

    m_manualAssemblyWidget = new ManualAssemblyWidget(this);
    ui->assemblyTabLayout->addWidget(m_manualAssemblyWidget);
    m_manualRenderWidget = new ManualRenderWidget(this);
    ui->renderTabLayout->addWidget(m_manualRenderWidget);
    m_publicationWidget = new PublicationWidget(this);
    ui->mainTabWidget->addTab(m_publicationWidget, "Публикация");
    ui->mainTabWidget->setTabEnabled(ui->mainTabWidget->count() - 1, false);

    // Меню «Вид» для скрытия/показа вкладок
    QMenu* viewMenu = ui->menubar->addMenu("Вид");
    QAction* showAutoAction = viewMenu->addAction("Показать «Автоматический режим»");
    showAutoAction->setCheckable(true);
    const bool showAuto = settings.value("ui/showAutoModeTab", false).toBool();
    showAutoAction->setChecked(showAuto);

    QAction* showRenderAction = viewMenu->addAction("Показать «Ручной рендер»");
    showRenderAction->setCheckable(true);
    const bool showRender = settings.value("ui/showManualRenderTab", false).toBool();
    showRenderAction->setChecked(showRender);

    QAction* showPubAction = viewMenu->addAction("Показать «Публикация»");
    showPubAction->setCheckable(true);
    const bool showPub = settings.value("ui/showPublicationTab", false).toBool();
    showPubAction->setChecked(showPub);

    auto updateTabsVisibility = [this](bool autoVis, bool renderVis, bool pubVis)
    {
        int autoIdx = ui->mainTabWidget->indexOf(ui->autoModeTab);
        if (autoIdx >= 0)
        {
            ui->mainTabWidget->setTabVisible(autoIdx, autoVis);
        }
        int renderIdx = ui->mainTabWidget->indexOf(ui->renderTab);
        if (renderIdx >= 0)
        {
            ui->mainTabWidget->setTabVisible(renderIdx, renderVis);
        }
        int pubIdx = ui->mainTabWidget->indexOf(m_publicationWidget);
        if (pubIdx >= 0)
        {
            ui->mainTabWidget->setTabVisible(pubIdx, pubVis);
        }
    };

    updateTabsVisibility(showAuto, showRender, showPub);

    connect(showAutoAction, &QAction::toggled, this,
            [updateTabsVisibility, showRenderAction, showPubAction](bool checked)
            {
                QSettings s;
                s.setValue("ui/showAutoModeTab", checked);
                updateTabsVisibility(checked, showRenderAction->isChecked(), showPubAction->isChecked());
            });

    connect(showRenderAction, &QAction::toggled, this,
            [updateTabsVisibility, showAutoAction, showPubAction](bool checked)
            {
                QSettings s;
                s.setValue("ui/showManualRenderTab", checked);
                updateTabsVisibility(showAutoAction->isChecked(), checked, showPubAction->isChecked());
            });

    connect(showPubAction, &QAction::toggled, this,
            [updateTabsVisibility, showAutoAction, showRenderAction](bool checked)
            {
                QSettings s;
                s.setValue("ui/showPublicationTab", checked);
                updateTabsVisibility(showAutoAction->isChecked(), showRenderAction->isChecked(), checked);
            });

    if (!showAuto)
    {
        ui->mainTabWidget->setCurrentWidget(ui->assemblyTab);
    }

    ui->mainSplitter->setHandleWidth(6);
    ui->mainSplitter->setChildrenCollapsible(false);
    ui->mainSplitter->setStretchFactor(0, 3);
    ui->mainSplitter->setStretchFactor(1, 1);
    if (settings.contains("ui/mainSplitterState"))
    {
        ui->mainSplitter->restoreState(settings.value("ui/mainSplitterState").toByteArray());
    }
    else
    {
        ui->mainSplitter->setSizes({620, 160});
    }

    connect(ui->clearLogButton, &QPushButton::clicked, ui->logOutput, &QPlainTextEdit::clear);

    m_settingsAction = new QAction("Настройки", this);
    ui->menubar->addAction(m_settingsAction);
    connect(m_settingsAction, &QAction::triggered, this, &MainWindow::openSettingsDialog);

    m_setupWizardAction = new QAction("Мастер настройки", this);
    ui->menubar->addAction(m_setupWizardAction);
    connect(m_setupWizardAction, &QAction::triggered, this,
            [this]()
            {
                SetupWizardDialog wizard(this);
                if (wizard.exec() == QDialog::Accepted)
                {
                    AppSettings::instance().load();
                    if (m_manualRenderWidget)
                    {
                        m_manualRenderWidget->updateRenderPresets();
                        m_manualRenderWidget->reloadLastUsedPreset();
                    }
                    const bool hasNugenAmb = AppSettings::instance().isNugenAmbAvailable();
                    ui->normalizeAudioCheckBox->setEnabled(hasNugenAmb);
                    if (!hasNugenAmb)
                    {
                        ui->normalizeAudioCheckBox->setChecked(false);
                    }
                    if (m_manualAssemblyWidget)
                    {
                        m_manualAssemblyWidget->refreshToolAvailability();
                    }
                }
            });

    connect(m_manualExtractionWidget, &ManualExtractionWidget::logMessage, this, &MainWindow::logMessage);
    connect(m_manualExtractionWidget, &ManualExtractionWidget::progressUpdated, this, &MainWindow::updateProgress);
    connect(m_manualExtractionWidget, &ManualExtractionWidget::extractionStarted, this,
            [this]()
            {
                switchToCancelMode();
                setUiEnabled(false);
            });
    connect(m_manualExtractionWidget, &ManualExtractionWidget::extractionFinished, this,
            [this](bool /*success*/) { restoreUiAfterFinish(); });
    connect(m_manualExtractionWidget, &ManualExtractionWidget::chapterTimingsRequested, this,
            &MainWindow::onManualChapterTimingsRequested);

    connect(m_manualAssemblyWidget, &ManualAssemblyWidget::assemblyRequested, this, &MainWindow::startManualAssembly);
    connect(m_manualAssemblyWidget, &ManualAssemblyWidget::chapterTimingsRequested, this,
            &MainWindow::onManualChapterTimingsRequested);
    connect(m_manualRenderWidget, &ManualRenderWidget::renderRequested, this, &MainWindow::startManualRender);
    connect(m_manualRenderWidget, &ManualRenderWidget::chapterTimingsRequested, this,
            &MainWindow::onManualChapterTimingsRequested);

    connect(m_publicationWidget, &PublicationWidget::logMessage, this, &MainWindow::logMessage);
    connect(m_publicationWidget, &PublicationWidget::postsUpdateRequest, this, &MainWindow::onPostsUpdateRequest);

    connect(ui->overrideSubsPathEdit, &QLineEdit::textChanged, this, &MainWindow::updateDecoupleCheckBoxState);
    connect(ui->templateComboBox, &QComboBox::currentIndexChanged, this, &MainWindow::updateDecoupleCheckBoxState);
    connect(ui->templateComboBox, &QComboBox::currentIndexChanged, this, &MainWindow::updateChaptersAutoVisibility);

    ui->downloadProgressBar->setVisible(false);
    ui->progressLabel->setVisible(false);

    const bool hasNugenAmb = AppSettings::instance().isNugenAmbAvailable();
    ui->normalizeAudioCheckBox->setEnabled(hasNugenAmb);

    // Open log file for writing (append mode, overwritten each launch)
    m_logFile.setFileName("dubbing_tool.log");
    if (!m_logFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    {
        qWarning("Failed to open dubbing_tool.log for writing");
    }

    loadTemplates();

    if (ui->templateComboBox->count() == 0)
    {
        logMessage("Шаблоны не найдены. Создайте новый шаблон.");
    }
    else
    {
        logMessage(QString("Загружено %1 шаблонов.").arg(m_templates.count()));
    }

    updateDecoupleCheckBoxState();
    updateChaptersAutoVisibility();
}

MainWindow::~MainWindow()
{
    delete ui;
}

void MainWindow::logMessage(const QString& message, LogCategory category, LogLevel level)
{
    // Filter for UI display (always show warnings and errors regardless of category filter)
    const auto& enabledCategories = AppSettings::instance().enabledLogCategories();
    if (level != LogLevel::Error && level != LogLevel::Warning && !enabledCategories.contains(category))
    {
        return;
    }

    QScrollBar* scrollBar = ui->logOutput->verticalScrollBar();
    const bool shouldAutoScroll = (scrollBar == nullptr) || (scrollBar->value() >= scrollBar->maximum() - 2);
    QTextDocument* doc = ui->logOutput->document();

    auto processSingleLine = [&](const QString& rawLine)
    {
        const QString trimmedMsg = rawLine.trimmed();
        if (trimmedMsg.isEmpty())
        {
            return;
        }
        const QString displayMsg = trimTrailingAsciiSpaces(rawLine);

        auto stripStderrPrefix = [](const QString& s) -> QString
        {
            if (s.startsWith(QStringLiteral("STDERR: ")))
            {
                return s.mid(QStringLiteral("STDERR: ").size()).trimmed();
            }
            return s;
        };
        const QString payload = stripStderrPrefix(trimmedMsg);

        bool isProgress = false;
        if (category == LogCategory::FFMPEG)
        {
            const bool frameOrSizeProgress =
                payload.startsWith(QStringLiteral("frame=")) || payload.startsWith(QStringLiteral("size="));
            const bool timeAndBitrateProgress =
                payload.contains(QStringLiteral("time=")) && payload.contains(QStringLiteral("bitrate="));
            isProgress = frameOrSizeProgress || timeAndBitrateProgress;
        }
        else if (category == LogCategory::MKVTOOLNIX || category == LogCategory::APP)
        {
            if (payload.startsWith(QStringLiteral("Progress: ")) ||
                payload.contains(QStringLiteral("ISO File Writing:")) ||
                payload.contains(QStringLiteral("Importing ISO File:")) ||
                payload.contains(QStringLiteral("ISO File Reading:")))
            {
                isProgress = true;
            }
        }

        const QString categoryName = logCategoryToString(category);
        const QString levelName = logLevelToString(level);
        const QString timedMessage = QString("[%1][%2] %3 - %4")
                                         .arg(categoryName)
                                         .arg(levelName)
                                         .arg(QDateTime::currentDateTime().toString("hh:mm:ss"))
                                         .arg(displayMsg);
        const QDateTime now = QDateTime::currentDateTime();

        bool replaceLastLine = false;
        if (isProgress && m_logLastProgressBlockNumber >= 0 && m_logLastProgressTime.secsTo(now) < 10)
        {
            const QTextBlock oldProgressBlock = doc->findBlockByNumber(m_logLastProgressBlockNumber);
            replaceLastLine = oldProgressBlock.isValid();
        }

        // Always write to file, except when replacing progress in-place
        if (!replaceLastLine && m_logFile.isOpen())
        {
            m_logFile.write(timedMessage.toUtf8());
            m_logFile.write("\n");
            m_logFile.flush();
        }

        if (replaceLastLine)
        {
            QTextBlock oldProgressBlock = doc->findBlockByNumber(m_logLastProgressBlockNumber);
            if (oldProgressBlock.isValid())
            {
                QTextCursor replaceCursor(oldProgressBlock);
                replaceCursor.movePosition(QTextCursor::StartOfBlock);
                replaceCursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                replaceCursor.removeSelectedText();
                replaceCursor.insertText(timedMessage);
            }
        }
        else
        {
            QTextCursor appendCursor(doc);
            appendCursor.movePosition(QTextCursor::End);
            const bool isInitiallyEmpty = (doc->blockCount() == 1 && doc->firstBlock().text().isEmpty());
            if (!isInitiallyEmpty)
            {
                appendCursor.insertBlock();
            }
            appendCursor.insertText(timedMessage);
            m_logLastProgressBlockNumber = appendCursor.blockNumber();
        }

        if (isProgress)
        {
            m_logLastProgressTime = now;
        }
        else
        {
            m_logLastProgressBlockNumber = -1;
        }
    };

    QString normalized = message;
    normalized.replace("\r\n", "\n");
    normalized.replace('\r', '\n');
    const QStringList lines = normalized.split('\n', Qt::SkipEmptyParts);
    for (const QString& line : lines)
    {
        processSingleLine(line);
    }

    if (shouldAutoScroll && scrollBar != nullptr)
    {
        scrollBar->setValue(scrollBar->maximum());
    }
}

void MainWindow::loadTemplates()
{
    m_templates.clear();
    ui->templateComboBox->clear();

    QDir templatesDir = templatesStorageDir();

    QStringList filter("*.json");
    QFileInfoList fileList = templatesDir.entryInfoList(filter, QDir::Files);

    for (const QFileInfo& fileInfo : fileList)
    {
        if (fileInfo.fileName().startsWith(QLatin1Char('.')))
        {
            continue;
        }
        QFile file(fileInfo.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly))
        {
            logMessage("Ошибка: не удалось открыть файл шаблона " + fileInfo.fileName(), LogCategory::APP,
                       LogLevel::Error);
            continue;
        }

        QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        file.close();

        ReleaseTemplate t;
        t.read(doc.object());

        if (!t.templateName.isEmpty())
        {
            m_templates.insert(t.templateName, t);
        }
    }

    ui->templateComboBox->addItems(m_templates.keys());

    updateChaptersAutoVisibility();
}

bool MainWindow::saveTemplate(const ReleaseTemplate& t)
{
    static const QString kForbidden = QStringLiteral(":\"<>|?*/\\");
    if (t.templateName.isEmpty())
    {
        logMessage("Ошибка: имя шаблона не может быть пустым.", LogCategory::APP, LogLevel::Error);
        return false;
    }
    for (const QChar& ch : t.templateName)
    {
        if (kForbidden.contains(ch))
        {
            logMessage(QStringLiteral("Ошибка: имя шаблона содержит недопустимый символ '%1'.").arg(ch),
                       LogCategory::APP, LogLevel::Error);
            return false;
        }
    }

    QString nameToSelect = t.templateName;

    QDir templatesDir = templatesStorageDir();
    const QString targetFilePath = templatesDir.filePath(t.templateName + ".json");
    const bool isOverwritingOtherTemplate =
        m_editingTemplateFileName.isEmpty() ||
        (m_editingTemplateFileName.compare(t.templateName, Qt::CaseInsensitive) != 0);
    if (isOverwritingOtherTemplate && QFileInfo::exists(targetFilePath))
    {
        const auto overwriteReply = QMessageBox::warning(
            this, QStringLiteral("Подтверждение перезаписи шаблона"),
            QStringLiteral("Шаблон «%1» уже существует.\n\nПерезаписать существующий шаблон?").arg(t.templateName),
            QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
        if (overwriteReply != QMessageBox::Ok)
        {
            logMessage(QStringLiteral("Сохранение шаблона «%1» отменено пользователем.").arg(t.templateName),
                       LogCategory::APP);
            return false;
        }
    }

    QFile file(targetFilePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        logMessage("Ошибка: не удалось сохранить файл шаблона " + t.templateName, LogCategory::APP, LogLevel::Error);
        return false;
    }

    QJsonObject jsonObj;
    t.write(jsonObj);

    const QByteArray payload = QJsonDocument(jsonObj).toJson(QJsonDocument::Indented);
    const bool writeOk = (file.write(payload) == payload.size());
    file.close();
    if (!writeOk)
    {
        logMessage("Ошибка: не удалось записать файл шаблона " + t.templateName, LogCategory::APP, LogLevel::Error);
        return false;
    }

    if (!m_editingTemplateFileName.isEmpty() &&
        m_editingTemplateFileName.compare(t.templateName, Qt::CaseInsensitive) != 0)
    {
        QFile::remove(templatesDir.filePath(m_editingTemplateFileName + ".json"));
    }

    logMessage("Шаблон '" + t.templateName + "' успешно сохранен.", LogCategory::APP);
    loadTemplates();

    int index = ui->templateComboBox->findText(nameToSelect);
    if (index != -1)
    { // -1 означает, что текст не найден
        ui->templateComboBox->setCurrentIndex(index);
    }
    return true;
}

void MainWindow::on_createTemplateButton_clicked()
{
    m_editingTemplateFileName.clear();
    TemplateEditor editor(this);
    const QString draftPath = newTemplateDraftFilePath();

    ReleaseTemplate defaultTemplate = ReleaseTemplate::newTemplateDefaults();

    ReleaseTemplate templateToEdit = defaultTemplate;
    if (QFile::exists(draftPath))
    {
        const auto restoreReply = QMessageBox::question(
            this, "Найден черновик шаблона",
            "Найден несохраненный черновик нового шаблона. Восстановить его и продолжить редактирование?",
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);

        if (restoreReply == QMessageBox::Yes)
        {
            ReleaseTemplate draftTemplate;
            if (loadTemplateFromJsonFile(draftPath, draftTemplate))
            {
                templateToEdit = draftTemplate;
                logMessage("Восстановлен черновик нового шаблона.", LogCategory::APP);
            }
            else
            {
                logMessage("Черновик найден, но не удалось его прочитать. Загружен шаблон по умолчанию.",
                           LogCategory::APP);
                QFile::remove(draftPath);
            }
        }
        else
        {
            QFile::remove(draftPath);
            logMessage("Черновик нового шаблона отклонен и удален.", LogCategory::APP);
        }
    }

    editor.setTemplate(templateToEdit);
    editor.enableDraftAutosave(draftPath);

    if (editor.exec() == QDialog::Accepted)
    {
        ReleaseTemplate newTemplate = editor.getTemplate();
        if (newTemplate.templateName.isEmpty())
        {
            QMessageBox::warning(&editor, "Ошибка", "Имя шаблона не может быть пустым.");
            return;
        }
        if (saveTemplate(newTemplate))
        {
            editor.disableDraftAutosave();
            QFile::remove(draftPath);
        }
        else
        {
            logMessage("Сохранение шаблона не подтверждено, черновик оставлен.", LogCategory::APP);
        }
    }
}

void MainWindow::on_editTemplateButton_clicked()
{
    QString currentName = ui->templateComboBox->currentText();
    if (currentName.isEmpty() || !m_templates.contains(currentName))
    {
        logMessage("Ошибка: выберите существующий шаблон для редактирования.", LogCategory::APP, LogLevel::Error);
        return;
    }

    m_editingTemplateFileName = currentName;

    TemplateEditor editor(this);
    editor.setTemplate(m_templates.value(currentName));
    if (editor.exec() == QDialog::Accepted)
    {
        ReleaseTemplate updatedTemplate = editor.getTemplate();
        saveTemplate(updatedTemplate);
    }
    m_editingTemplateFileName.clear();
}

void MainWindow::on_deleteTemplateButton_clicked()
{
    QString currentName = ui->templateComboBox->currentText();
    if (currentName.isEmpty())
    {
        logMessage("Ошибка: нечего удалять.", LogCategory::APP, LogLevel::Error);
        return;
    }

    auto reply = QMessageBox::question(this, "Подтверждение удаления",
                                       "Вы уверены, что хотите удалить шаблон '" + currentName + "'?",
                                       QMessageBox::Yes | QMessageBox::No);

    if (reply == QMessageBox::Yes)
    {
        QFile::remove(templatesStorageDir().filePath(currentName + ".json"));
        logMessage("Шаблон '" + currentName + "' удален.", LogCategory::APP);
        loadTemplates();
    }
}

void MainWindow::on_cancelButton_clicked()
{
    if (m_currentWorker)
    {
        logMessage("Отправка запроса на отмену...", LogCategory::APP);
        QMetaObject::invokeMethod(m_currentWorker, "cancelOperation", Qt::QueuedConnection);
    }
    if (m_manualExtractionWidget && m_manualExtractionWidget->isExtracting())
    {
        m_manualExtractionWidget->cancel();
    }
}

void MainWindow::on_startButton_clicked()
{
    if (m_currentWorker)
    {
        logMessage("Другой процесс уже запущен. Дождитесь его завершения.", LogCategory::APP);
        return;
    }

    QString manualMkvPath = ui->mkvPathLineEdit->text();
    if (manualMkvPath.isEmpty() && ui->episodeNumberLineEdit->text().isEmpty())
    {
        logMessage("Ошибка: укажите номер серии или выберите MKV-файл.", LogCategory::APP, LogLevel::Error);
        return;
    }
    QString currentName = ui->templateComboBox->currentText();
    if (currentName.isEmpty())
    {
        logMessage("Ошибка: выберите шаблон.", LogCategory::APP, LogLevel::Error);
        return;
    }

    QString episodeNumberStr = ui->episodeNumberLineEdit->text();
    bool ok = false;
    int epNum = episodeNumberStr.toInt(&ok);
    if (!ok && manualMkvPath.isEmpty())
    {
        logMessage("Ошибка: введенный номер серии не является числом.", LogCategory::APP, LogLevel::Error);
        return;
    }
    else if (ok)
    {
        episodeNumberStr = QString::number(epNum);
    }
    QString episodeForPost = episodeNumberStr;
    QString episodeForSearch = QString("%1").arg(epNum, 2, 10, QChar('0'));

    const ReleaseTemplate currentTemplate = m_templates.value(currentName);

    const QString autoAudioPath = getAudioPath().trimmed();
    if (!autoAudioPath.isEmpty() && autoAudioPath.endsWith(QLatin1String(".aac"), Qt::CaseInsensitive))
    {
        const auto primerReply = QMessageBox::warning(
            this, QStringLiteral("Предупреждение о задержке аудио (праймер)"),
            QStringLiteral("Русская аудиодорожка указана в голом формате ADTS (.aac):\n%1\n\n"
                           "В формате .aac отсутствует тег праймера кодировщика, что приведёт к задержке звука "
                           "~21–44 мс и повторному пережатию. Рекомендуется использовать .wav / .flac / .mka.\n\n"
                           "Продолжить запуск всё равно?")
                .arg(QDir::toNativeSeparators(autoAudioPath)),
            QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
        if (primerReply != QMessageBox::Ok)
        {
            return;
        }
    }

    const bool useOriginalDir =
        !manualMkvPath.isEmpty() && (AppSettings::instance().userFileAction() == UserFileAction::UseOriginalPath);
    const QString safeEpisode = PathManager::sanitizeForPath(episodeForSearch);
    const QString baseResultDir =
        useOriginalDir ? QFileInfo(manualMkvPath).absolutePath()
                       : QStringLiteral("%1/%2/Episode %3")
                             .arg(AppSettings::instance().effectiveProjectDirectory(),
                                  PathManager::sanitizeForPath(currentTemplate.seriesTitle), safeEpisode);
    const QString expectedMkvName = PathManager::sanitizeForPath(
        QStringLiteral("[DUB] %1 - %2.mkv").arg(currentTemplate.seriesTitle, episodeForSearch));
    const QString expectedMp4Name = PathManager::sanitizeForPath(
        QStringLiteral("[DUB] %1 - %2.mp4").arg(currentTemplate.seriesTitle, episodeForSearch));
    QStringList candidateOutputs = {QDir(baseResultDir).absoluteFilePath(expectedMkvName),
                                    QDir(baseResultDir).absoluteFilePath(expectedMp4Name)};
    if (currentTemplate.createSrtMaster)
    {
        const QString expectedTvoeName = PathManager::sanitizeForPath(
            QStringLiteral("[DUB x TVOЁ] %1 - %2.mkv").arg(currentTemplate.seriesTitle, episodeForSearch));
        candidateOutputs.append(QDir(baseResultDir).absoluteFilePath(expectedTvoeName));
    }

    QStringList existingAutoOutputs;
    const QString manualInClean =
        manualMkvPath.isEmpty() ? QString() : QDir::cleanPath(QFileInfo(manualMkvPath).absoluteFilePath());
    for (const QString& outCandidate : std::as_const(candidateOutputs))
    {
        const QFileInfo outFi(outCandidate);
        if (!manualInClean.isEmpty() &&
            QDir::cleanPath(outFi.absoluteFilePath()).compare(manualInClean, Qt::CaseInsensitive) == 0)
        {
            QMessageBox::critical(
                this, QStringLiteral("Ошибка пути сохранения"),
                QStringLiteral("Выходной файл совпадает с выбранным входным видеофайлом:\n%1\n\n"
                               "Переименуйте исходный файл или измените режим работы с пользовательскими файлами в "
                               "настройках.")
                    .arg(QDir::toNativeSeparators(manualMkvPath)));
            return;
        }
        if (outFi.exists())
        {
            existingAutoOutputs.append(QDir::toNativeSeparators(outFi.absoluteFilePath()));
        }
    }

    if (!existingAutoOutputs.isEmpty())
    {
        const auto overwriteReply = QMessageBox::warning(
            this, QStringLiteral("Подтверждение перезаписи"),
            QStringLiteral("Следующие выходные файлы уже существуют и будут перезаписаны:\n\n%1\n\nПродолжить?")
                .arg(existingAutoOutputs.join(QLatin1Char('\n'))),
            QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
        if (overwriteReply != QMessageBox::Ok)
        {
            return;
        }
    }

    m_publicationWidget->clearData();
    m_lastChapterMarkers.clear();
    m_lastChapterDurationNs = 0;
    int pubIndex = ui->mainTabWidget->indexOf(m_publicationWidget);
    if (pubIndex != -1)
    {
        ui->mainTabWidget->setTabEnabled(pubIndex, false);
    }

    switchToCancelMode();
    setUiEnabled(false);

    QSettings settings;

    WorkflowRunConfig config;
    config.audioPath = getAudioPath();
    config.overrideSubsPath = getOverrideSubsPath();
    config.overrideSignsPath = getOverrideSignsPath();
    config.chaptersXmlPath = getChaptersXmlPath();
    config.normalizationEnabled = isNormalizationEnabled();
    config.srtMasterDecoupled = isSrtSubsDecoupled();

    QThread* thread = new QThread(nullptr);
    WorkflowManager* workflowManager =
        new WorkflowManager(currentTemplate, episodeForPost, episodeForSearch, settings, config);

    m_currentWorker = workflowManager; // Сохраняем указатель на текущего воркера
    m_currentThread = thread;
    connect(
        workflowManager, &WorkflowManager::mkvPathUpdated, this,
        [this](const QString& path) { ui->mkvPathLineEdit->setText(path); }, Qt::QueuedConnection);
    connect(
        workflowManager, &WorkflowManager::audioPathUpdated, this,
        [this](const QString& path) { ui->audioPathLineEdit->setText(path); }, Qt::QueuedConnection);
    connect(
        workflowManager, &WorkflowManager::overrideSubsPathUpdated, this,
        [this](const QString& path) { ui->overrideSubsPathEdit->setText(path); }, Qt::QueuedConnection);
    connect(
        workflowManager, &WorkflowManager::overrideSignsPathUpdated, this,
        [this](const QString& path) { ui->overrideSignsPathEdit->setText(path); }, Qt::QueuedConnection);
    connect(workflowManager, &WorkflowManager::multipleTorrentsFound, this, &MainWindow::onMultipleTorrentsFound,
            Qt::QueuedConnection);
    connect(this, &MainWindow::torrentSelected, workflowManager, &WorkflowManager::resumeWithSelectedTorrent);
    connect(workflowManager, &WorkflowManager::multipleAudioTracksFound, this, &MainWindow::onMultipleAudioTracksFound,
            Qt::QueuedConnection);
    connect(this, &MainWindow::audioTrackSelected, workflowManager, &WorkflowManager::resumeWithSelectedAudioTrack);
    connect(workflowManager, &WorkflowManager::userInputRequired, this, &MainWindow::onUserInputRequired,
            Qt::QueuedConnection);
    connect(this, &MainWindow::userInputProvided, workflowManager, &WorkflowManager::resumeWithUserInput);
    connect(workflowManager, &WorkflowManager::signStylesRequest, this, &MainWindow::onSignStylesRequest,
            Qt::QueuedConnection);
    connect(this, &MainWindow::signStylesProvided, workflowManager, &WorkflowManager::resumeWithSignStyles);
    connect(workflowManager, &WorkflowManager::bitrateCheckRequest, this, &MainWindow::onBitrateCheckRequest,
            Qt::QueuedConnection);
    connect(this, &MainWindow::bitrateCheckResponded, workflowManager, &WorkflowManager::onBitrateCheckResponse,
            Qt::QueuedConnection);

    connect(workflowManager, &WorkflowManager::pauseForSubEditRequest, this, &MainWindow::onPauseForSubEditRequest,
            Qt::QueuedConnection);
    connect(this, &MainWindow::subEditFinished, workflowManager, &WorkflowManager::resumeAfterSubEdit);

    workflowManager->moveToThread(thread);

    if (!manualMkvPath.isEmpty())
    {
        connect(thread, &QThread::started, workflowManager,
                [workflowManager, manualMkvPath]() { workflowManager->startWithManualFile(manualMkvPath); });
    }
    else
    {
        connect(thread, &QThread::started, workflowManager, &WorkflowManager::start);
    }
    connect(workflowManager, &WorkflowManager::finished, thread, &QThread::quit, Qt::DirectConnection);
    connect(workflowManager, &WorkflowManager::workflowAborted, thread, &QThread::quit, Qt::DirectConnection);
    connect(workflowManager, &WorkflowManager::finished, this, &MainWindow::finishWorkerProcess);
    connect(workflowManager, &WorkflowManager::workflowAborted, this, &MainWindow::finishWorkerProcess);

    connect(workflowManager, &WorkflowManager::postsReady, this, &MainWindow::onPostsReady);
    connect(workflowManager, &WorkflowManager::chapterMarkersReady, this, &MainWindow::onChapterMarkersReady);
    connect(workflowManager, &WorkflowManager::mkvFileReady, this, &MainWindow::onMkvFileReady);
    connect(workflowManager, &WorkflowManager::filesReady, this, &MainWindow::onFilesReady);
    connect(thread, &QThread::finished, workflowManager, &WorkflowManager::deleteLater);
    connect(workflowManager, &WorkflowManager::destroyed, thread, &QThread::deleteLater);
    connect(workflowManager, &WorkflowManager::logMessage, this, &MainWindow::logMessage);
    connect(workflowManager, &WorkflowManager::progressUpdated, this, &MainWindow::updateProgress,
            Qt::QueuedConnection);

    thread->start();
}

void MainWindow::on_selectMkvButton_clicked()
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    if (lastDir.isEmpty() && !ui->mkvPathLineEdit->text().isEmpty())
    {
        lastDir = QFileInfo(ui->mkvPathLineEdit->text()).absolutePath();
    }

    QString filePath = QFileDialog::getOpenFileName(this, "Выберите видеофайл", lastDir, "Видеофайлы (*.mkv *.mp4)");
    if (filePath.isEmpty())
    {
        return;
    }
    settings.setValue("ui/lastBrowseDir", QFileInfo(filePath).absolutePath());
    ui->mkvPathLineEdit->setText(filePath);

    if (ui->episodeNumberLineEdit->text().isEmpty())
    {
        // Простая регулярка для поиска числа, окруженного пробелами, тире или в конце строки
        QRegularExpression re(" - (\\d{1,3})[ ._]");
        QRegularExpressionMatch match = re.match(filePath);

        if (!match.hasMatch())
        {
            // Если не нашли, пробуем найти просто последнее число в имени
            re.setPattern("(\\d+)(?!.*\\d)");
            match = re.match(QFileInfo(filePath).baseName());
        }

        if (match.hasMatch())
        {
            QString episodeNumber = match.captured(1);
            ui->episodeNumberLineEdit->setText(episodeNumber);
            logMessage("Номер серии был извлечен из имени файла: " + episodeNumber, LogCategory::APP);
        }
        else
        {
            logMessage("Не удалось автоматически извлечь номер серии из имени файла.", LogCategory::APP);
        }
    }
}

void MainWindow::onMultipleTorrentsFound(const QList<TorrentInfo>& candidates)
{
    TorrentSelectorDialog dialog(candidates, this);
    if (dialog.exec() == QDialog::Accepted)
    {
        int selectedIndex = dialog.getSelectedIndex();
        if (selectedIndex >= 0 && selectedIndex < candidates.size())
        {
            emit torrentSelected(candidates[selectedIndex]);
        }
        else
        {
            logMessage("Выбран некорректный торрент. Процесс прерван.", LogCategory::APP, LogLevel::Warning);
            emit torrentSelected({});
        }
    }
    else
    {
        // Пользователь нажал "Отмена"
        logMessage("Выбор торрента отменен пользователем. Процесс прерван.", LogCategory::APP);
        // Нам нужно как-то сказать воркеру, чтобы он завершился
        // Самый простой способ - эмитировать сигнал с пустым результатом
        emit torrentSelected({}); // Пустой TorrentInfo будет сигналом к отмене
    }
}

void MainWindow::onWorkflowAborted()
{
    logMessage("============ ПРОЦЕСС ПРЕРВАН С ОШИБКОЙ ============", LogCategory::APP);
}

void MainWindow::openSettingsDialog()
{
    SettingsDialog dialog(this);
    if (dialog.exec() == QDialog::Accepted)
    {
        // Пользователь нажал "ОК", и данные уже сохранены на диск.
        // Теперь нужно обновить данные в работающем приложении.

        // 1. Заново загружаем все настройки из файла в память.
        emit logMessage("Настройки обновлены. Перезагрузка конфигурации...", LogCategory::APP);
        AppSettings::instance().load();

        // 2. Обновляем все виджеты, которые зависят от настроек.
        m_manualRenderWidget->updateRenderPresets();

        const bool hasNugenAmb = AppSettings::instance().isNugenAmbAvailable();
        ui->normalizeAudioCheckBox->setEnabled(hasNugenAmb);
        if (!hasNugenAmb)
        {
            ui->normalizeAudioCheckBox->setChecked(false);
        }
        if (m_manualAssemblyWidget)
        {
            m_manualAssemblyWidget->refreshToolAvailability();
        }

        // Также нужно обновить список пресетов в редакторе шаблонов,
        // но он и так обновляется каждый раз при открытии, так что это не обязательно.
        emit logMessage("Конфигурация успешно перезагружена.", LogCategory::APP);
    }
}

void MainWindow::updateProgress(int percentage, const QString& stageName)
{
    if (!ui->downloadProgressBar->isVisible())
    {
        ui->downloadProgressBar->setVisible(true);
        ui->progressLabel->setVisible(true);
    }

    if (!stageName.isEmpty())
    {
        ui->progressLabel->setText(QString("Текущий этап: %1").arg(stageName));
    }

    if (percentage < 0)
    {
        // Отрицательное значение будет сигналом для включения "бегающего" прогресс-бара
        ui->downloadProgressBar->setMinimum(0);
        ui->downloadProgressBar->setMaximum(0);
        ui->downloadProgressBar->setValue(-1);
    }
    else
    {
        ui->downloadProgressBar->setMinimum(0);
        ui->downloadProgressBar->setMaximum(100);
        ui->downloadProgressBar->setValue(percentage);
    }
}

void MainWindow::on_selectAudioButton_clicked()
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    if (lastDir.isEmpty() && !ui->audioPathLineEdit->text().isEmpty())
    {
        lastDir = QFileInfo(ui->audioPathLineEdit->text()).absolutePath();
    }

    QString filePath = QFileDialog::getOpenFileName(this, "Выберите аудиофайл", lastDir,
                                                    "Аудиофайлы (*.wav *.flac *.aac *.m4a *.mka)");
    if (!filePath.isEmpty())
    {
        ui->audioPathLineEdit->setText(filePath);
        settings.setValue("ui/lastBrowseDir", QFileInfo(filePath).absolutePath());
    }
}

QString MainWindow::getAudioPath() const
{
    return ui->audioPathLineEdit->text();
}

QString MainWindow::getManualMkvPath() const
{
    return ui->mkvPathLineEdit->text();
}

void MainWindow::startManualAssembly()
{
    if (m_currentWorker)
    {
        logMessage("Другой процесс уже запущен. Дождитесь его завершения.", LogCategory::APP);
        return;
    }
    logMessage("Запрос на ручную сборку...", LogCategory::APP);

    switchToCancelMode();
    setUiEnabled(false);

    const QVariantMap params = m_manualAssemblyWidget->getParameters();
    const bool isTvoeMode = params.value(QStringLiteral("tvoeMode"), false).toBool();

    QThread* thread = new QThread(nullptr);
    ManualAssembler* worker = new ManualAssembler(params, nullptr);

    m_currentWorker = worker;
    m_currentThread = thread;
    worker->moveToThread(thread);

    connect(thread, &QThread::started, worker, &ManualAssembler::start);
    connect(worker, &ManualAssembler::finished, thread, &QThread::quit, Qt::DirectConnection);
    connect(worker, &ManualAssembler::finished, this,
            [this, isTvoeMode](bool success)
            {
                finishWorkerProcess();
                if (success && !isTvoeMode)
                {
                    m_manualAssemblyWidget->clearFontsList();
                }
            });
    connect(worker, &ManualAssembler::logMessage, this, &MainWindow::logMessage);
    connect(worker, &ManualAssembler::progressUpdated, this, &MainWindow::updateProgress);
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QObject::destroyed, thread, &QObject::deleteLater);

    thread->start();
}

void MainWindow::startManualRender()
{
    if (m_currentWorker)
    {
        logMessage("Другой процесс уже запущен. Дождитесь его завершения.", LogCategory::APP);
        return;
    }

    logMessage("Запрос на ручной рендер...", LogCategory::APP);

    switchToCancelMode();
    setUiEnabled(false);

    QThread* thread = new QThread(nullptr);
    ManualRenderer* worker = new ManualRenderer(m_manualRenderWidget->getParameters(), nullptr);

    m_currentWorker = worker;
    m_currentThread = thread;
    worker->moveToThread(thread);

    connect(thread, &QThread::started, worker, &ManualRenderer::start);
    connect(worker, &ManualRenderer::finished, thread, &QThread::quit, Qt::DirectConnection);
    connect(worker, &ManualRenderer::finished, this, &MainWindow::finishWorkerProcess);
    connect(worker, &ManualRenderer::logMessage, this, &MainWindow::logMessage);
    connect(worker, &ManualRenderer::progressUpdated, this, &MainWindow::updateProgress);
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QObject::destroyed, thread, &QObject::deleteLater);
    connect(worker, &ManualRenderer::bitrateCheckRequest, this, &MainWindow::onBitrateCheckRequest,
            Qt::QueuedConnection);
    connect(this, &MainWindow::bitrateCheckResponded, worker, &ManualRenderer::onBitrateCheckResponse,
            Qt::QueuedConnection);

    thread->start();
}

void MainWindow::onPostsReady(const ReleaseTemplate& t, const EpisodeData& data)
{
    logMessage("Данные для постов готовы, открываю панель 'Публикация'.", LogCategory::APP);

    m_lastTemplate = t;
    m_lastEpisodeData = data;
    m_lastMkvPath = "";
    m_lastMp4Path = "";
    m_lastChapterMarkers.clear();
    m_lastChapterDurationNs = 0;

    PostGenerator generator;
    QMap<QString, PostVersions> postTexts = generator.generate(m_lastTemplate, m_lastEpisodeData);

    m_publicationWidget->updateData(m_lastTemplate, m_lastEpisodeData, postTexts, m_lastMkvPath, m_lastMp4Path);
    m_publicationWidget->setChapterTimings(m_lastChapterMarkers, m_lastChapterDurationNs);

    int pubIndex = ui->mainTabWidget->indexOf(m_publicationWidget);
    if (pubIndex != -1)
    {
        ui->mainTabWidget->setTabEnabled(pubIndex, true);
    }
}

void MainWindow::onMkvFileReady(const QString& mkvPath)
{
    logMessage("MKV файл готов, обновляю панель 'Публикация'.", LogCategory::APP);
    m_lastMkvPath = mkvPath;
    m_publicationWidget->setFilePaths(mkvPath, m_lastMp4Path); // m_lastMp4Path пока пуст
}

void MainWindow::onFilesReady(const QString& mkvPath, const QString& mp4Path)
{
    logMessage("Файлы готовы, обновляю панель 'Публикация'.", LogCategory::APP);
    m_lastMkvPath = mkvPath;
    m_lastMp4Path = mp4Path;

    m_publicationWidget->setFilePaths(mkvPath, mp4Path);
}

void MainWindow::onChapterMarkersReady(const QList<ChapterMarker>& chapters, qint64 durationNs)
{
    m_lastChapterMarkers = chapters;
    m_lastChapterDurationNs = durationNs;
    m_publicationWidget->setChapterTimings(m_lastChapterMarkers, m_lastChapterDurationNs);
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (m_manualExtractionWidget && m_manualExtractionWidget->isExtracting())
    {
        m_manualExtractionWidget->cancel();
    }
    if (m_currentWorker || m_currentThread)
    {
        logMessage("Запрошена отмена операции перед закрытием...", LogCategory::APP);
        QPointer<QThread> workerThread = m_currentThread;
        if (m_currentWorker)
        {
            QMetaObject::invokeMethod(m_currentWorker, "cancelOperation", Qt::QueuedConnection);
        }

        if (workerThread && workerThread != QThread::currentThread())
        {
            if (!workerThread->wait(5000))
            {
                logMessage("Поток не завершился за 5 секунд, запрашивается выход цикла событий.", LogCategory::APP,
                           LogLevel::Warning);
                workerThread->quit();
                workerThread->wait(1000);
            }
        }

        logMessage("Фоновый процесс остановлен.", LogCategory::APP);
    }

    QSettings settings;
    settings.setValue("ui/mainWindowGeometry", saveGeometry());
    settings.setValue("ui/mainWindowState", saveState());
    settings.setValue("ui/mainSplitterState", ui->mainSplitter->saveState());

    AppSettings::instance().save();
    settings.setValue("manualRender/lastUsedPreset", m_manualRenderWidget->getCurrentPresetName());
    settings.setValue(QStringLiteral("manualRender/forceReencodeAudioAac"), m_manualRenderWidget->isReencodeAudioAac());
    event->accept();
}

void MainWindow::on_browseOverrideSubsButton_clicked()
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    if (lastDir.isEmpty() && !ui->overrideSubsPathEdit->text().isEmpty())
    {
        lastDir = QFileInfo(ui->overrideSubsPathEdit->text()).absolutePath();
    }

    QString filePath = QFileDialog::getOpenFileName(this, "Выберите ASS файл", lastDir, "ASS Subtitles (*.ass)");
    if (!filePath.isEmpty())
    {
        ui->overrideSubsPathEdit->setText(filePath);
        settings.setValue("ui/lastBrowseDir", QFileInfo(filePath).absolutePath());
    }
}

void MainWindow::on_browseOverrideSignsButton_clicked()
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    if (lastDir.isEmpty() && !ui->overrideSignsPathEdit->text().isEmpty())
    {
        lastDir = QFileInfo(ui->overrideSignsPathEdit->text()).absolutePath();
    }

    QString filePath = QFileDialog::getOpenFileName(this, "Выберите ASS файл", lastDir, "ASS Subtitles (*.ass)");
    if (!filePath.isEmpty())
    {
        ui->overrideSignsPathEdit->setText(filePath);
        settings.setValue("ui/lastBrowseDir", QFileInfo(filePath).absolutePath());
    }
}

void MainWindow::on_browseChaptersXmlButton_clicked()
{
    QSettings settings;
    QString lastDir = settings.value("ui/lastBrowseDir").toString();
    if (lastDir.isEmpty() && !ui->chaptersXmlPathLineEdit->text().isEmpty())
    {
        lastDir = QFileInfo(ui->chaptersXmlPathLineEdit->text()).absolutePath();
    }

    QString filePath =
        QFileDialog::getOpenFileName(this, "Файл глав Matroska (XML)", lastDir, "XML (*.xml);;Все файлы (*)");
    if (!filePath.isEmpty())
    {
        ui->chaptersXmlPathLineEdit->setText(filePath);
        settings.setValue("ui/lastBrowseDir", QFileInfo(filePath).absolutePath());
    }
}

QString MainWindow::getOverrideSubsPath() const
{
    return ui->overrideSubsPathEdit->text();
}

QString MainWindow::getOverrideSignsPath() const
{
    return ui->overrideSignsPathEdit->text();
}

QString MainWindow::getChaptersXmlPath() const
{
    return ui->chaptersXmlPathLineEdit->text().trimmed();
}

bool MainWindow::isNormalizationEnabled() const
{
    return ui->normalizeAudioCheckBox->isChecked();
}

void MainWindow::onPostsUpdateRequest(const QMap<QString, QString>& viewLinks)
{
    logMessage("Обновление постов с новыми ссылками...", LogCategory::APP);
    m_lastEpisodeData.viewLinks = viewLinks;

    PostGenerator generator;
    QMap<QString, PostVersions> postTexts = generator.generate(m_lastTemplate, m_lastEpisodeData);
    m_publicationWidget->updateData(m_lastTemplate, m_lastEpisodeData, postTexts, m_lastMkvPath, m_lastMp4Path);
    m_publicationWidget->setChapterTimings(m_lastChapterMarkers, m_lastChapterDurationNs);

    QMessageBox::information(m_publicationWidget, "Успех", "Тексты постов обновлены.");
}

void MainWindow::onUserInputRequired(const UserInputRequest& request)
{
    logMessage("Процесс приостановлен: требуются данные от пользователя.", LogCategory::APP);

    MissingFilesDialog dialog(this);
    dialog.setAudioPathVisible(request.audioFileRequired);
    if (ui->audioPathLineEdit->text().isEmpty())
    {
        dialog.setAudioPrompt("Не удалось найти русскую аудиодорожку. Укажите путь к ней:");
    }
    else if (request.isWavRequired)
    {
        dialog.setAudioPrompt("Для SRT-мастера требуется несжатый WAV-файл:");
    }

    dialog.setMissingFonts(request.missingFonts);

    dialog.setChaptersInputVisible(request.chaptersRequired);
    if (request.chaptersRequired && !request.chaptersReason.isEmpty())
    {
        dialog.setChaptersPrompt(request.chaptersReason);
    }

    for (;;)
    {
        if (dialog.exec() != QDialog::Accepted)
        {
            logMessage("Пользователь отменил ввод данных. Процесс прерван.", LogCategory::APP);
            emit userInputProvided({});
            return;
        }

        UserInputResponse response;
        response.audioPath = dialog.getAudioPath();
        response.resolvedFonts = dialog.getResolvedFonts();
        response.chaptersXmlPath = dialog.getChaptersXmlPath();
        response.buildWithoutChapters = dialog.getBuildWithoutChapters();

        if (request.chaptersRequired && !response.buildWithoutChapters && response.chaptersXmlPath.isEmpty())
        {
            QMessageBox::warning(this, "Нужны данные по главам",
                                 "Укажите путь к XML глав или отметьте сборку без глав.");
            continue;
        }

        if (request.audioFileRequired && response.audioPath.isEmpty())
        {
            QMessageBox::critical(this, "Ошибка", "Аудиодорожка является обязательной. Сборка прервана.");
            emit userInputProvided({});
            return;
        }

        logMessage("Данные от пользователя получены, возобновление процесса...", LogCategory::APP);
        emit userInputProvided(response);
        return;
    }
}

void MainWindow::onSignStylesRequest(const QString& subFilePath)
{
    logMessage("Процесс приостановлен: требуется выбрать стили для надписей.", LogCategory::APP);
    StyleSelectorDialog dialog(this);
    dialog.analyzeFile(subFilePath);

    if (dialog.exec() == QDialog::Accepted)
    {
        QStringList selected = dialog.getSelectedStyles();
        logMessage("Выбранные стили для надписей: " + selected.join(", "), LogCategory::APP);
        emit signStylesProvided(selected);
    }
    else
    {
        logMessage("Выбор стилей отменен. Процесс прерван.", LogCategory::APP);
        emit signStylesProvided({}); // Пустой список
    }
}

void MainWindow::onMultipleAudioTracksFound(const QList<AudioTrackInfo>& candidates)
{
    TrackSelectorDialog dialog(candidates, this);
    if (dialog.exec() == QDialog::Accepted)
    {
        emit audioTrackSelected(dialog.getSelectedTrackId());
    }
    else
    {
        logMessage("Выбор аудиодорожки отменен пользователем. Процесс прерван.", LogCategory::APP);
        emit audioTrackSelected(-1); // -1 будет сигналом к отмене
    }
}

void MainWindow::setUiEnabled(bool enabled)
{
    ui->createTemplateButton->setEnabled(enabled);
    ui->editTemplateButton->setEnabled(enabled);
    ui->deleteTemplateButton->setEnabled(enabled);
    if (m_settingsAction)
    {
        m_settingsAction->setEnabled(enabled);
    }
    if (m_setupWizardAction)
    {
        m_setupWizardAction->setEnabled(enabled);
    }

    if (m_manualAssemblyWidget)
    {
        m_manualAssemblyWidget->setAssembling(!enabled);
    }
    if (m_manualRenderWidget)
    {
        m_manualRenderWidget->setRendering(!enabled);
    }
    if (m_manualExtractionWidget)
    {
        m_manualExtractionWidget->setExternalBusy(!enabled);
    }
}

void MainWindow::finishWorkerProcess()
{
    m_logLastProgressBlockNumber = -1;
    m_logLastProgressTime = QDateTime();

    logMessage("============ ПРОЦЕСС ЗАВЕРШЕН ============", LogCategory::APP);

    if (m_currentThread)
    {
        m_currentThread->quit();
    }
    m_currentWorker = nullptr;
    m_currentThread = nullptr;

    restoreUiAfterFinish();
}

void MainWindow::switchToCancelMode()
{
    ui->cancelButton->setVisible(true);
    ui->cancelButton->setEnabled(true);
    ui->startButton->setEnabled(false);
}

void MainWindow::restoreUiAfterFinish()
{
    ui->cancelButton->setVisible(false);
    ui->startButton->setEnabled(true);
    ui->startButton->setText("СТАРТ");
    ui->startButton->setStyleSheet("");

    setUiEnabled(true);

    ui->downloadProgressBar->setVisible(false);
    ui->progressLabel->setVisible(false);
}

void MainWindow::onBitrateCheckRequest(const RenderPreset& preset, double actualBitrate)
{
    RerenderDialog dialog(preset, actualBitrate, this);
    bool accepted = (dialog.exec() == QDialog::Accepted);

    // Ответ передаётся в рабочий поток через сигнал (без cross-thread findChild)
    const QString pass1 = accepted ? dialog.getCommandPass1() : QString();
    const QString pass2 = accepted ? dialog.getCommandPass2() : QString();
    emit bitrateCheckResponded(accepted, pass1, pass2);
}

void MainWindow::onPauseForSubEditRequest(const QString& subFilePath)
{
    logMessage("Процесс приостановлен для ручного редактирования субтитров.", LogCategory::APP);
    QMessageBox msgBox(this);
    msgBox.setIcon(QMessageBox::Information);
    msgBox.setText("Файл готов к редактированию: <a href=\"file:///" + subFilePath + "\">Открыть в редакторе</a>");
    msgBox.setTextFormat(Qt::RichText);
    msgBox.setInformativeText(
        QString("Вы можете отредактировать файл субтитров:\n%1\n\nНажмите 'OK' для продолжения сборки.")
            .arg(QDir::toNativeSeparators(subFilePath)));
    msgBox.setStandardButtons(QMessageBox::Ok);
    msgBox.exec();

    emit subEditFinished();
}

bool MainWindow::isSrtSubsDecoupled() const
{
    // Чекбокс может быть скрыт, но его состояние isChecked() все равно будет верным
    return ui->decoupleSrtSubsCheckBox->isChecked();
}

void MainWindow::updateDecoupleCheckBoxState()
{
    QString currentTemplateName = ui->templateComboBox->currentText();
    if (currentTemplateName.isEmpty() || !m_templates.contains(currentTemplateName))
    {
        ui->decoupleContainerWidget->setVisible(false);
        return;
    }

    const ReleaseTemplate& currentTemplate = m_templates.value(currentTemplateName);

    bool canBeVisible = !ui->overrideSubsPathEdit->text().isEmpty() &&
                        QFileInfo::exists(ui->overrideSubsPathEdit->text()) && currentTemplate.createSrtMaster;

    ui->decoupleContainerWidget->setVisible(canBeVisible);
    if (!canBeVisible)
    {
        ui->decoupleSrtSubsCheckBox->setChecked(false);
    }
}

void MainWindow::updateChaptersAutoVisibility()
{
    const QString name = ui->templateComboBox->currentText();
    if (name.isEmpty() || !m_templates.contains(name))
    {
        ui->chaptersAutoContainerWidget->setVisible(false);
        return;
    }
    ui->chaptersAutoContainerWidget->setVisible(m_templates.value(name).chaptersEnabled);
}

QList<ChapterMarker> MainWindow::loadChaptersFromSourcePath(const QString& sourcePath, qint64* durationNs) const
{
    if (durationNs)
    {
        *durationNs = 0;
    }
    const QString path = sourcePath.trimmed();
    if (path.isEmpty() || !QFileInfo::exists(path))
    {
        return {};
    }

    if (path.endsWith(QStringLiteral(".xml"), Qt::CaseInsensitive))
    {
        return ChapterHelper::loadChaptersFromFile(path);
    }

    const QString ffprobePath = AppSettings::instance().ffprobePath();
    if (ffprobePath.isEmpty() || !QFileInfo::exists(ffprobePath))
    {
        return {};
    }

    QProcess process;
    process.start(ffprobePath, {QStringLiteral("-v"), QStringLiteral("quiet"), QStringLiteral("-show_chapters"),
                                QStringLiteral("-show_format"), QStringLiteral("-print_format"), QStringLiteral("json"),
                                QStringLiteral("-i"), path});
    if (!process.waitForFinished(10000) || process.exitCode() != 0)
    {
        return {};
    }

    const QByteArray json = process.readAllStandardOutput();
    if (durationNs)
    {
        const QJsonDocument doc = QJsonDocument::fromJson(json);
        const QJsonObject formatObj = doc.object().value(QStringLiteral("format")).toObject();
        bool ok = false;
        const double durationSec = formatObj.value(QStringLiteral("duration")).toString().toDouble(&ok);
        if (ok && durationSec > 0.0)
        {
            *durationNs = static_cast<qint64>(durationSec * 1e9);
        }
    }
    return ChapterHelper::parseFfprobeChaptersJson(json);
}

void MainWindow::onManualChapterTimingsRequested(const QString& sourcePath)
{
    if (sourcePath.isEmpty())
    {
        QMessageBox::information(this, QStringLiteral("Тайминги глав"),
                                 QStringLiteral("Укажите источник глав (MKV/MP4 или XML), чтобы показать тайминги."));
        return;
    }

    qint64 durationNs = 0;
    const QList<ChapterMarker> chapters = loadChaptersFromSourcePath(sourcePath, &durationNs);
    if (chapters.isEmpty())
    {
        QMessageBox::warning(this, QStringLiteral("Тайминги глав"),
                             QStringLiteral("Не удалось получить главы из выбранного источника."));
        return;
    }

    ChapterTimingsDialog dialog(ChapterHelper::buildChapterTimingSeconds(chapters, durationNs), this);
    dialog.exec();
}
