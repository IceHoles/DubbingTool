#include "appsettings.h"
#include "mainwindow.h"
#include "setupwizarddialog.h"

#include <QApplication>
#include <QFileInfo>

int main(int argc, char* argv[])
{
    QApplication a(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("MyCompany"));
    QCoreApplication::setApplicationName(QStringLiteral("DubbingTool"));
#ifndef DUBBINGTOOL_VERSION_STR
#define DUBBINGTOOL_VERSION_STR "1.1.0"
#endif
    QCoreApplication::setApplicationVersion(QStringLiteral(DUBBINGTOOL_VERSION_STR));

    AppSettings::instance().load();

    const auto& settings = AppSettings::instance();
    bool toolsMissing = !QFileInfo::exists(settings.ffmpegPath()) || !QFileInfo::exists(settings.ffprobePath()) ||
                        !QFileInfo::exists(settings.mkvmergePath()) || !QFileInfo::exists(settings.mkvextractPath()) ||
                        !QFileInfo::exists(settings.mp4boxPath());

    if (!settings.isSetupCompleted() || toolsMissing)
    {
        SetupWizardDialog wizard;
        wizard.exec();
    }

    MainWindow w;
    w.show();
    return QApplication::exec();
}
