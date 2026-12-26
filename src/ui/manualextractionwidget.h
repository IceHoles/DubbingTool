#ifndef MANUALEXTRACTIONWIDGET_H
#define MANUALEXTRACTIONWIDGET_H

#include "appsettings.h"
#include "mediaprobe.h"
#include "processmanager.h"

#include <QFileInfo>
#include <QQueue>
#include <QTreeWidgetItem>
#include <QWidget>

namespace Ui
{
class ManualExtractionWidget;
} // namespace Ui

class ManualExtractionWidget : public QWidget
{
    Q_OBJECT

public:
    explicit ManualExtractionWidget(QWidget* parent = nullptr);
    ~ManualExtractionWidget();
    void cancel();
    void setExternalBusy(bool busy);
    bool isExtracting() const
    {
        return m_isExtracting;
    }

signals:
    // Используем ваш enum LogCategory, убедитесь что он виден (через include appsettings.h или workflowmanager.h)
    void logMessage(const QString& message, LogCategory category, LogLevel level = LogLevel::Info);
    void progressUpdated(int value, const QString& status);
    void extractionStarted();
    void extractionFinished(bool success);
    void chapterTimingsRequested(const QString& sourcePath);

protected:
    // Драг-н-дроп
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onProcessStdOut(const QString& output);
    void onProcessStdErr(const QString& output);
    void onProcessError(const QString& error);
    void onBrowseClicked();
    void onExtractClicked();
    void on_chapterTimingsButton_clicked();
    void onProcessFinished(int exitCode);
    void onMediaProbeFinished(const QString& filePath, const MediaProbeResult& result);

private:
    Ui::ManualExtractionWidget* ui;
    ProcessManager* m_processManager;
    MediaProbe* m_mediaProbe = nullptr;
    QString m_currentFile;
    double m_durationSec = 0.0;
    bool m_isExtracting = false;
    bool m_externalBusy = false;
    bool m_wasCancelled = false;
    bool m_currentTaskIsMkvextract = false;

    struct ExtractionTask
    {
        QString program;
        QStringList args;
        QString description;
    };
    QStringList m_lastProcessLines;
    QQueue<ExtractionTask> m_taskQueue;
    void runNextTask();

    void scanFile(const QString& path);
    void populateTracksTree(const MediaProbeResult& result);

    // Адаптер кодеков MKV -> Расширение файла
    QString getExtensionForMkvCodec(const QString& codecId, const QString& trackType);
};

#endif // MANUALEXTRACTIONWIDGET_H
