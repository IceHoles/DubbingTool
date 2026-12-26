#include "chaptertimingsdialog.h"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>

ChapterTimingsDialog::ChapterTimingsDialog(const QList<ChapterTimingSeconds>& timings, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Тайминги глав"));

    auto* rootLayout = new QVBoxLayout(this);
    auto* scrollArea = new QScrollArea(this);
    scrollArea->setWidgetResizable(true);

    auto* contentWidget = new QWidget(scrollArea);
    m_rowsLayout = new QVBoxLayout(contentWidget);
    m_rowsLayout->setContentsMargins(8, 8, 8, 8);
    m_rowsLayout->setSpacing(6);

    if (timings.isEmpty())
    {
        auto* label = new QLabel(QStringLiteral("Главы не найдены."), contentWidget);
        m_rowsLayout->addWidget(label);
    }
    else
    {
        for (const ChapterTimingSeconds& row : timings)
        {
            auto* line = new QWidget(contentWidget);
            auto* lineLayout = new QHBoxLayout(line);
            lineLayout->setContentsMargins(0, 0, 0, 0);
            lineLayout->setSpacing(4);

            const QString startText = ChapterHelper::formatTimingHms(row.startSeconds);
            const QString endText = ChapterHelper::formatTimingHms(row.endSeconds);

            auto* titleLabel = new QLabel(row.title.isEmpty() ? QStringLiteral("Chapter") : row.title, line);
            auto* startValueLabel = new QLabel(startText, line);
            auto* endValueLabel = new QLabel(endText, line);
            auto* copyStartButton = new QPushButton(QStringLiteral("Копировать"), line);
            auto* copyEndButton = new QPushButton(QStringLiteral("Копировать"), line);
            titleLabel->setMinimumWidth(160);
            titleLabel->setMaximumWidth(260);
            startValueLabel->setMinimumWidth(65);
            endValueLabel->setMinimumWidth(65);
            copyStartButton->setMinimumWidth(95);
            copyEndButton->setMinimumWidth(95);

            connect(copyStartButton, &QPushButton::clicked, this,
                    [startText]() { QApplication::clipboard()->setText(startText); });
            connect(copyEndButton, &QPushButton::clicked, this,
                    [endText]() { QApplication::clipboard()->setText(endText); });

            lineLayout->addWidget(titleLabel, 0);
            lineLayout->addWidget(new QLabel(QStringLiteral("Начало:"), line));
            lineLayout->addWidget(startValueLabel);
            lineLayout->addWidget(copyStartButton);
            lineLayout->addSpacing(4);
            lineLayout->addWidget(new QLabel(QStringLiteral("Конец:"), line));
            lineLayout->addWidget(endValueLabel);
            lineLayout->addWidget(copyEndButton);
            lineLayout->addStretch(1);
            m_rowsLayout->addWidget(line);
        }
    }

    m_rowsLayout->addStretch();
    scrollArea->setWidget(contentWidget);
    rootLayout->addWidget(scrollArea);

    const int rowCount = timings.isEmpty() ? 1 : static_cast<int>(timings.size());
    const int visibleRows = std::clamp(rowCount, 1, 10);
    const int targetHeight = 110 + (visibleRows * 34);
    const int targetWidth = std::clamp(contentWidget->sizeHint().width() + 60, 620, 980);
    resize(targetWidth, targetHeight);
}
