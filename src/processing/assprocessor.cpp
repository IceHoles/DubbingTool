#include "assprocessor.h"

#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QTextStream>

static bool writeAssFile(const QString& path, const QStringList& lines)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return false;
    }
    QTextStream out(&file);
    out.setEncoding(QStringConverter::Utf8);
    out.setGenerateByteOrderMark(true);
    for (const QString& line : lines)
    {
        out << line << "\n";
    }
    file.close();
    return true;
}

AssProcessor::AssProcessor(QObject* parent) : QObject{parent}
{
}

bool AssProcessor::processExistingFile(const QString& inputPath, const QString& outputPathBase,
                                       const ReleaseTemplate& t)
{
    emit logMessage("Начало обработки файла субтитров: " + inputPath, LogCategory::APP);

    QFile inputFile(inputPath);
    if (!inputFile.open(QIODevice::ReadOnly))
    {
        emit logMessage("Ошибка: не удалось открыть для чтения файл " + inputPath, LogCategory::APP, LogLevel::Error);
        return false;
    }

    QTextStream in(&inputFile);
    in.setEncoding(QStringConverter::Utf8);
    int playResX = 0;
    QStringList originalLines;
    while (!in.atEnd())
    {
        QString line = in.readLine();
        originalLines << line;
        if (line.startsWith("PlayResX:"))
        {
            playResX = line.split(':').last().trimmed().toInt();
        }
    }
    inputFile.close();

    if (playResX == 0)
    {
        emit logMessage("Предупреждение: не удалось определить PlayResX. Будет использован стиль по умолчанию.",
                        LogCategory::APP, LogLevel::Warning);
    }
    else
    {
        emit logMessage(QString("Определено разрешение субтитров: %1px по ширине.").arg(playResX), LogCategory::APP);
    }

    int eventsIndex = -1;
    for (int i = 0; i < originalLines.size(); ++i)
    {
        if (originalLines[i].trimmed() == "[Events]")
        {
            eventsIndex = i;
            break;
        }
    }
    if (eventsIndex == -1)
    {
        emit logMessage("Критическая ошибка: секция [Events] не найдена в файле субтитров.", LogCategory::APP,
                        LogLevel::Error);
        return false;
    }
    // +2 чтобы захватить и [Events] и строку Format:
    QStringList headers = originalLines.mid(0, eventsIndex + 2);
    QStringList events = originalLines.mid(eventsIndex + 2);

    QStringList fullSubsEvents, signsOnlyEvents;
    for (const QString& line : events)
    {
        if (!line.startsWith("Dialogue:"))
            continue;
        QStringList parts = line.split(',');
        if (parts.size() < 10)
            continue;
        QString style = parts[3].trimmed();
        QString actor = parts[4].trimmed();
        if (t.signStyles.contains(style, Qt::CaseInsensitive) || t.signStyles.contains(actor, Qt::CaseInsensitive))
        {
            fullSubsEvents.append(line);
            signsOnlyEvents.append(line);
        }
        else
        {
            fullSubsEvents.append(line);
        }
    }

    if (!writeAssFile(outputPathBase + "_full.ass", headers + fullSubsEvents))
    {
        emit logMessage("Ошибка записи в файл: " + outputPathBase + "_full.ass", LogCategory::APP, LogLevel::Error);
        return false;
    }
    emit logMessage("Создан файл с полными субтитрами: " + outputPathBase + "_full.ass", LogCategory::APP);

    if (!writeAssFile(outputPathBase + "_signs.ass", headers + signsOnlyEvents))
    {
        emit logMessage("Ошибка записи в файл: " + outputPathBase + "_signs.ass", LogCategory::APP, LogLevel::Error);
        return false;
    }
    emit logMessage("Создан файл только с надписями: " + outputPathBase + "_signs.ass", LogCategory::APP);
    return true;
}

bool AssProcessor::copySignsFile(const QString& inputPath, const QString& outputPath)
{
    emit logMessage("Копирование файла надписей: " + inputPath, LogCategory::APP);
    if (QFileInfo(inputPath) == QFileInfo(outputPath))
    {
        return true;
    }
    if (QFile::exists(outputPath))
    {
        QFile::remove(outputPath);
    }
    if (!QFile::copy(inputPath, outputPath))
    {
        emit logMessage("Ошибка копирования в файл: " + outputPath, LogCategory::APP, LogLevel::Error);
        return false;
    }
    emit logMessage("Создан файл только с надписями: " + outputPath, LogCategory::APP);
    return true;
}

bool AssProcessor::processFromTwoSources(const QString& subsInputPath, const QString& signsInputPath,
                                         const QString& outputPathBase, const ReleaseTemplate& t)
{
    emit logMessage(QString("Объединение субтитров: диалоги из '%1', надписи из '%2'")
                        .arg(QFileInfo(subsInputPath).fileName())
                        .arg(QFileInfo(signsInputPath).fileName()),
                    LogCategory::APP);

    // 1. Читаем файл с диалогами для заголовков и разрешения
    QFile subsFile(subsInputPath);
    if (!subsFile.open(QIODevice::ReadOnly))
        return false;
    QTextStream inDialogues(&subsFile);
    inDialogues.setEncoding(QStringConverter::Utf8);

    int playResX = 0;
    int playResXSigns = 0;
    QStringList headers;
    QStringList fullSubsEvents;
    QStringList trailingSections;
    bool inEvents = false;
    bool afterEvents = false;

    while (!inDialogues.atEnd())
    {
        QString line = inDialogues.readLine();
        const QString trimmed = line.trimmed();
        if (line.startsWith("PlayResX:"))
            playResX = line.split(':').last().trimmed().toInt();
        if (trimmed == "[Events]")
        {
            inEvents = true;
            afterEvents = false;
            headers << line;
            continue;
        }
        if (inEvents && trimmed.startsWith(QLatin1Char('[')))
        {
            inEvents = false;
            afterEvents = true;
        }

        if (afterEvents)
        {
            trailingSections << line;
        }
        else if (!inEvents || !line.startsWith("Dialogue:"))
        {
            headers << line;
        }
        else
        {
            // Берем только строки, которые НЕ являются надписями
            QStringList parts = line.split(',');
            if (parts.size() < 5)
                continue;
            if (!t.signStyles.contains(parts[3].trimmed(), Qt::CaseInsensitive) &&
                !t.signStyles.contains(parts[4].trimmed(), Qt::CaseInsensitive))
            {
                fullSubsEvents.append(line);
            }
        }
    }
    subsFile.close();

    // 2. Читаем файл с надписями
    QFile signsFile(signsInputPath);
    if (!signsFile.open(QIODevice::ReadOnly))
        return false;
    QTextStream inSigns(&signsFile);
    inSigns.setEncoding(QStringConverter::Utf8);
    QStringList signsOnlyEvents;
    QStringList signsStyles;
    bool signsInStyles = false;
    inEvents = false;
    while (!inSigns.atEnd())
    {
        const QString line = inSigns.readLine();
        const QString trimmed = line.trimmed();
        if (line.startsWith("PlayResX:"))
            playResXSigns = line.split(':').last().trimmed().toInt();
        if (trimmed == QLatin1String("[V4+ Styles]"))
        {
            signsInStyles = true;
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('[')))
        {
            signsInStyles = false;
        }
        if (signsInStyles && line.startsWith(QLatin1String("Style:")))
        {
            signsStyles.append(line);
        }
        if (trimmed == "[Events]")
        {
            inEvents = true;
            continue;
        }
        if (inEvents && trimmed.startsWith(QLatin1Char('[')))
        {
            inEvents = false;
        }
        if (inEvents && line.startsWith("Dialogue:"))
        {
            fullSubsEvents.append(line);
            signsOnlyEvents.append(line);
        }
    }
    signsFile.close();

    // Слияние отсутствующих стилей из надписей в общий заголовок [V4+ Styles] (по имени стиля!)
    if (!signsStyles.isEmpty())
    {
        auto extractStyleName = [](const QString& styleLine) -> QString
        {
            const qsizetype commaPos = styleLine.indexOf(QLatin1Char(','));
            const QString head = (commaPos >= 0) ? styleLine.left(commaPos) : styleLine;
            const qsizetype colonPos = head.indexOf(QLatin1Char(':'));
            return (colonPos >= 0 ? head.mid(colonPos + 1) : head).trimmed().toLower();
        };

        QSet<QString> existingStyleNames;
        qsizetype insertPos = -1;
        bool inHeaderStyles = false;
        for (qsizetype i = 0; i < headers.size(); ++i)
        {
            const QString tLine = headers.at(i).trimmed();
            if (tLine == QLatin1String("[V4+ Styles]"))
            {
                inHeaderStyles = true;
                continue;
            }
            if (inHeaderStyles && tLine.startsWith(QLatin1Char('[')))
            {
                insertPos = i;
                break;
            }
            if (inHeaderStyles && headers.at(i).startsWith(QLatin1String("Style:")))
            {
                existingStyleNames.insert(extractStyleName(headers.at(i)));
            }
        }
        if (inHeaderStyles && insertPos < 0)
        {
            insertPos = headers.size();
        }
        if (insertPos >= 0)
        {
            for (const QString& stLine : std::as_const(signsStyles))
            {
                const QString nameKey = extractStyleName(stLine);
                if (!nameKey.isEmpty() && !existingStyleNames.contains(nameKey))
                {
                    existingStyleNames.insert(nameKey);
                    headers.insert(insertPos++, stLine);
                }
            }
        }
    }

    if (playResX != playResXSigns)
        emit logMessage(QString("PlayResX из субтитров и надписей не совпадают, отображение надписей может быть "
                                "некорректным: Субтитры %1 px, надписи %2 px ")
                            .arg(playResX)
                            .arg(playResXSigns),
                        LogCategory::APP);

    // 3. Записываем файлы
    const bool okFull = writeAssFile(outputPathBase + "_full.ass", headers + fullSubsEvents + trailingSections);
    const bool okSigns = writeAssFile(outputPathBase + "_signs.ass", headers + signsOnlyEvents + trailingSections);
    return okFull && okSigns;
}

QString AssProcessor::convertAssTagsToSrt(const QString& assText)
{
    QString result;
    QString text = assText;

    // Regex для поиска всех блоков с тегами (включая пустые {})
    static const QRegularExpression tagBlockRegex(QStringLiteral(R"(\{[^}]*\})"));

    qsizetype lastPos = 0;
    auto it = tagBlockRegex.globalMatch(text);

    while (it.hasNext())
    {
        auto match = it.next();
        // Добавляем обычный текст, который был перед тегом
        result.append(text.mid(lastPos, match.capturedStart() - lastPos));
        lastPos = match.capturedEnd();

        // Обрабатываем содержимое блока тегов
        QString blockContent = match.captured(0);
        blockContent = blockContent.mid(1, blockContent.length() - 2); // убираем {}
        if (!blockContent.contains(QLatin1Char('\\')))
        {
            continue; // Комментарий или пустой блок без ASS-тегов
        }

        // Блок может содержать несколько тегов, например {\i1\b1\fs30}
        const QStringList tags = blockContent.split(QLatin1Char('\\'), Qt::SkipEmptyParts);

        for (const QString& tag : tags)
        {
            if (tag == "i1")
                result.append("<i>");
            else if (tag == "i0")
                result.append("</i>");
            else if (tag == "b1")
                result.append("<b>");
            else if (tag == "b0")
                result.append("</b>");
            else if (tag == "u1")
                result.append("<u>");
            else if (tag == "u0")
                result.append("</u>");
            else if (tag.startsWith("an") && tag.length() == 3 && tag[2].isDigit() && tag[2] != '0' && tag[2] != '2')
            {
                // Восстанавливаем оригинальный тег для SRT
                result.append("{\\" + tag + "}");
            }
            // Все остальные теги (fs, fn, c, fad, и т.д.) просто игнорируются
        }
    }
    // Добавляем оставшийся текст после последнего тега
    result.append(text.mid(lastPos));

    // Тег \N обрабатывается отдельно и заменяется на стандартный перенос строки; \h — пробел
    result.replace(QRegularExpression(QStringLiteral(R"(\\[Nn])")), QStringLiteral("\n"));
    result.replace(QStringLiteral("\\h"), QStringLiteral(" "));

    return result;
}

bool AssProcessor::convertToSrt(const QString& inputAssPath, const QString& outputSrtPath,
                                const QStringList& signStyles, bool skipDefaultSignActor)
{
    emit logMessage("Конвертация в SRT: " + QFileInfo(inputAssPath).fileName(), LogCategory::APP);

    QFile inputFile(inputAssPath);
    if (!inputFile.open(QIODevice::ReadOnly))
        return false;

    QFile outputFile(outputSrtPath);
    if (!outputFile.open(QIODevice::WriteOnly))
        return false;

    QTextStream in(&inputFile);
    in.setEncoding(QStringConverter::Utf8);
    QTextStream out(&outputFile);
    out.setEncoding(QStringConverter::Utf8);
    out.setGenerateByteOrderMark(true);

    QMap<QString, QPair<QString, QString>> styleInfo; // Карта "Имя стиля" -> "SRT тег, тег \an"
    bool inStylesSection = false;

    while (!in.atEnd())
    {
        QString line = in.readLine();
        if (line.trimmed() == "[V4+ Styles]")
        {
            inStylesSection = true;
            continue;
        }
        if (inStylesSection && line.trimmed().startsWith(QLatin1Char('[')))
        {
            break;
        }

        if (inStylesSection && line.startsWith("Style:"))
        {
            // Используем split с KeepEmptyParts, чтобы не сдвигались индексы
            QStringList parts = line.split(',', Qt::KeepEmptyParts);
            // Формат v4+ имеет 23 поля, но Alignment - 19-е (индекс 18)
            if (parts.size() < 19)
                continue;

            const qsizetype colonPos = parts[0].indexOf(QLatin1Char(':'));
            QString styleName = (colonPos >= 0 ? parts[0].mid(colonPos + 1) : parts[0]).trimmed();

            // Теги форматирования (жирный, курсив)
            const QString boldToken = parts[7].trimmed();
            const QString italicToken = parts[8].trimmed();
            bool isBold = (boldToken == QLatin1String("-1") || boldToken == QLatin1String("1"));
            bool isItalic = (italicToken == QLatin1String("-1") || italicToken == QLatin1String("1"));
            QString formatTags;
            if (isBold)
                formatTags += "<b>";
            if (isItalic)
                formatTags += "<i>";

            // Тег выравнивания
            int alignment = parts[18].trimmed().toInt();
            QString alignmentTag;
            if (alignment != 0 && alignment != 2)
            {
                // Стандартные значения для SRT: 7, 8, 9, 4, 5, 6, 1, 2, 3
                alignmentTag = QString("{\\an%1}").arg(alignment);
            }
            styleInfo[styleName] = {formatTags, alignmentTag};
        }
    }

    auto parseAssTimeToMs = [](const QString& timeStr, QString& outFormatted) -> qint64
    {
        outFormatted = QStringLiteral("00:00:00,000");
        const QStringList parts = timeStr.split(QLatin1Char(':'));
        if (parts.size() != 3)
        {
            return 0;
        }
        const int h = parts[0].toInt();
        const int m = parts[1].toInt();
        const QStringList secParts = parts[2].split(QLatin1Char('.'));
        if (secParts.isEmpty() || secParts.size() > 2)
        {
            return 0;
        }
        const int s = secParts[0].toInt();
        QString frac = (secParts.size() == 2) ? secParts[1] : QStringLiteral("0");
        while (frac.length() < 3)
        {
            frac.append(QLatin1Char('0'));
        }
        if (frac.length() > 3)
        {
            frac = frac.left(3);
        }
        const int ms = frac.toInt();
        outFormatted = QString::asprintf("%02d:%02d:%02d,%03d", h, m, s, ms);
        return (static_cast<qint64>(h) * 3600 + static_cast<qint64>(m) * 60 + s) * 1000LL + ms;
    };

    struct SrtCue
    {
        qint64 startMs = 0;
        QString startStr;
        QString endStr;
        QString text;
    };
    QList<SrtCue> cues;

    in.seek(0);
    bool inEvents = false;

    while (!in.atEnd())
    {
        QString line = in.readLine();
        if (line.trimmed() == "[Events]")
        {
            inEvents = true;
            continue;
        }
        if (!inEvents || !line.startsWith("Dialogue:"))
            continue;

        QStringList parts = line.split(',');
        if (parts.size() < 10)
            continue;

        // Пропускаем надписи и ТБ
        QString style = parts[3].trimmed();
        QString actor = parts[4].trimmed();
        if (signStyles.contains(style, Qt::CaseInsensitive) || signStyles.contains(actor, Qt::CaseInsensitive) ||
            (skipDefaultSignActor && actor.compare(QStringLiteral("НАДПИСЬ"), Qt::CaseInsensitive) == 0))
        {
            continue;
        }

        const QString rawText = parts.mid(9).join(',');
        static const QRegularExpression drawingTagRe(QStringLiteral(R"(\{[^}]*\\p[1-9][^}]*\})"));
        if (drawingTagRe.match(rawText).hasMatch())
        {
            continue;
        }

        // Форматируем время для SRT
        QString srtStartTime;
        const qint64 startMs = parseAssTimeToMs(parts[1].trimmed(), srtStartTime);
        QString srtEndTime;
        parseAssTimeToMs(parts[2].trimmed(), srtEndTime);

        // Собираем текст и конвертируем теги
        QString text = rawText;
        text = convertAssTagsToSrt(text);
        if (text.trimmed().isEmpty())
        {
            continue;
        }

        QString finalLine = text;

        if (styleInfo.contains(style))
        {
            const auto& info = styleInfo.value(style);
            const QString openingTags = info.first; // e.g. <b><i>
            const QString alignmentTag = text.contains(QLatin1String("{\\an")) ? QString() : info.second;

            QString closingTags;
            if (openingTags.contains(QLatin1String("<b>")))
                closingTags.prepend(QStringLiteral("</b>"));
            if (openingTags.contains(QLatin1String("<i>")))
                closingTags.prepend(QStringLiteral("</i>"));

            // Собираем финальную строку: Сначала выравнивание, потом теги форматирования
            finalLine = alignmentTag + openingTags + text + closingTags;
        }

        cues.append({startMs, srtStartTime, srtEndTime, finalLine.trimmed()});
    }

    std::stable_sort(cues.begin(), cues.end(), [](const SrtCue& a, const SrtCue& b) { return a.startMs < b.startMs; });

    int lineCounter = 1;
    for (const auto& cue : std::as_const(cues))
    {
        out << lineCounter << "\n";
        out << cue.startStr << " --> " << cue.endStr << "\n";
        out << cue.text << "\n\n";
        lineCounter++;
    }

    emit logMessage("Файл SRT успешно создан: " + QFileInfo(outputSrtPath).fileName(), LogCategory::APP);
    return true;
}

bool AssProcessor::applySubstitutions(const QString& filePath, const QMap<QString, QString>& substitutions)
{
    if (substitutions.isEmpty() || filePath.isEmpty() || !QFileInfo::exists(filePath))
    {
        return true;
    }

    emit logMessage("Применение автоматических замен в файле: " + QFileInfo(filePath).fileName(), LogCategory::APP);

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        emit logMessage("Ошибка: не удалось открыть файл для замен: " + filePath, LogCategory::APP, LogLevel::Error);
        return false;
    }

    QTextStream in(&file);
    in.setEncoding(QStringConverter::Utf8);
    QStringList lines = in.readAll().split('\n');
    file.close();

    int substitutionsCount = 0;
    for (QString& line : lines)
    {
        if (line.startsWith("Dialogue:"))
        {
            QStringList parts = line.split(',');
            if (parts.size() >= 10)
            {
                QString textPart = parts.mid(9).join(',');
                QString originalText = textPart;

                for (auto it = substitutions.constBegin(); it != substitutions.constEnd(); ++it)
                {
                    textPart.replace(it.key(), it.value());
                }

                if (textPart != originalText)
                {
                    substitutionsCount++;
                    // Собираем строку обратно
                    QStringList newLineParts = parts.mid(0, 9);
                    newLineParts.append(textPart);
                    line = newLineParts.join(',');
                }
            }
        }
    }

    if (substitutionsCount > 0)
    {
        emit logMessage(QString("Выполнено %1 замен.").arg(substitutionsCount), LogCategory::APP);
        return writeAssFile(filePath, lines);
    }
    else
    {
        emit logMessage("Замены не потребовались.", LogCategory::APP);
        return true;
    }
}
