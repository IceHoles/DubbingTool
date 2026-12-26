#include "styleselectordialog.h"

#include "ui_styleselectordialog.h"

#include <QFile>
#include <QListWidgetItem>
#include <QSet>
#include <QTextStream>

StyleSelectorDialog::StyleSelectorDialog(QWidget* parent) : QDialog(parent), ui(new Ui::StyleSelectorDialog)
{
    ui->setupUi(this);
}

StyleSelectorDialog::~StyleSelectorDialog()
{
    delete ui;
}

void StyleSelectorDialog::analyzeFile(const QString& filePath)
{
    ui->stylesListWidget->clear();
    ui->actorsListWidget->clear();

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return;
    }

    QSet<QString> foundStyles;
    QSet<QString> foundActors;

    QTextStream in(&file);
    in.setEncoding(QStringConverter::Utf8);
    bool inStyles = false;
    bool inEvents = false;
    while (!in.atEnd())
    {
        const QString line = in.readLine();
        const QString trimmed = line.trimmed();
        if (trimmed == QLatin1String("[V4+ Styles]"))
        {
            inStyles = true;
            inEvents = false;
            continue;
        }
        if (trimmed == QLatin1String("[Events]"))
        {
            inStyles = false;
            inEvents = true;
            continue;
        }
        if (trimmed.startsWith(QLatin1String("[Fonts]")) || trimmed.startsWith(QLatin1String("[Graphics]")))
        {
            inStyles = false;
            inEvents = false;
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('[')))
        {
            inStyles = false;
            inEvents = false;
            continue;
        }

        if (inStyles && line.startsWith(QLatin1String("Style:")))
        {
            const qsizetype commaPos = line.indexOf(QLatin1Char(','));
            const QString head = (commaPos >= 0) ? line.left(commaPos) : line;
            const qsizetype colonPos = head.indexOf(QLatin1Char(':'));
            const QString styleName = (colonPos >= 0 ? head.mid(colonPos + 1) : head).trimmed();
            if (!styleName.isEmpty())
            {
                foundStyles.insert(styleName);
            }
        }
        else if (inEvents && line.startsWith(QLatin1String("Dialogue:")))
        {
            QStringList parts = line.split(QChar(','), Qt::KeepEmptyParts);
            if (parts.size() > 4)
            {
                QString style = parts[3].trimmed();
                QString actor = parts[4].trimmed();
                if (!style.isEmpty())
                    foundStyles.insert(style);
                if (!actor.isEmpty())
                    foundActors.insert(actor);
            }
        }
    }

    for (const QString& style : foundStyles)
    {
        QListWidgetItem* item = new QListWidgetItem(style, ui->stylesListWidget);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    ui->stylesListWidget->sortItems();
    for (const QString& actor : foundActors)
    {
        QListWidgetItem* item = new QListWidgetItem(actor, ui->actorsListWidget);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    ui->actorsListWidget->sortItems();
}

QStringList StyleSelectorDialog::getSelectedStyles() const
{
    QStringList selected;
    QSet<QString> seen;
    auto collect = [&](QListWidget* list)
    {
        for (int i = 0; i < list->count(); ++i)
        {
            QListWidgetItem* item = list->item(i);
            if (item && item->checkState() == Qt::Checked && !seen.contains(item->text()))
            {
                seen.insert(item->text());
                selected.append(item->text());
            }
        }
    };
    collect(ui->stylesListWidget);
    collect(ui->actorsListWidget);
    return selected;
}
