#include "processmanager.h"

#include <QFileInfo>

ProcessManager::ProcessManager(QObject* parent) : IProcessRunner{parent}
{
}

ProcessManager::~ProcessManager()
{
    m_destroying = true;
    killActiveProcesses();
}

static QString formatCommand(const QString& program, const QStringList& arguments)
{
    QStringList escapedArgs;
    for (const QString& arg : arguments)
    {
        if (arg.contains(' '))
        {
            escapedArgs.append(QString("\"%1\"").arg(arg));
        }
        else
        {
            escapedArgs.append(arg);
        }
    }
    return QString("%1 %2").arg(program, escapedArgs.join(" "));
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

void ProcessManager::startProcess(const QString& program, const QStringList& arguments)
{
    m_wasKilled = false;
    emit processOutput(QString("Запуск (асинхронный): %1").arg(formatCommand(program, arguments)));

    QProcess* newProcess = new QProcess(this);
    if (!m_workingDir.isEmpty())
    {
        newProcess->setWorkingDirectory(m_workingDir);
    }
    m_activeProcesses.append(newProcess);

    connect(newProcess, &QProcess::readyReadStandardOutput, this, &ProcessManager::onReadyReadStandardOutput);
    connect(newProcess, &QProcess::readyReadStandardError, this, &ProcessManager::onReadyReadStandardError);

    connect(newProcess, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error)
            {
                QProcess* p = qobject_cast<QProcess*>(sender());
                if (p == nullptr)
                {
                    return;
                }
                if (!m_destroying && !m_wasKilled)
                {
                    emit processError("Не удалось запустить процесс: " + p->errorString());
                }
                if (error == QProcess::FailedToStart)
                {
                    m_activeProcesses.removeOne(p);
                    m_stdoutBuffers.remove(p);
                    m_stderrBuffers.remove(p);
                    p->deleteLater();
                    if (!m_destroying)
                    {
                        emit processFinished(-1, QProcess::CrashExit);
                    }
                }
            });

    // Когда процесс завершается, очищаем состояние и отправляем сигнал
    connect(newProcess, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, newProcess](int exitCode, QProcess::ExitStatus exitStatus)
            {
                if (!m_destroying)
                {
                    flushProcessBuffers(newProcess);
                }
                m_activeProcesses.removeOne(newProcess);
                m_stdoutBuffers.remove(newProcess);
                m_stderrBuffers.remove(newProcess);
                newProcess->deleteLater();
                if (!m_destroying)
                {
                    emit processOutput(QString("Процесс (асинхронный) завершен с кодом %1.").arg(exitCode));
                    emit processFinished(exitCode, exitStatus);
                }
            });

    m_workingDir.clear();
    newProcess->start(program, arguments);
}

bool ProcessManager::executeAndWait(const QString& program, const QStringList& arguments, QByteArray& output,
                                    int timeoutMs)
{
    emit processOutput(QString("Запуск (синхронный): %1").arg(formatCommand(program, arguments)));

    QProcess syncProcess;
    if (!m_workingDir.isEmpty())
    {
        syncProcess.setWorkingDirectory(m_workingDir);
    }
    syncProcess.start(program, arguments);

    if (!syncProcess.waitForFinished(timeoutMs))
    {
        if (syncProcess.error() == QProcess::FailedToStart)
        {
            emit processError("Не удалось запустить процесс '" + program + "': " + syncProcess.errorString());
        }
        else
        {
            syncProcess.kill();
            syncProcess.waitForFinished(1000);
            emit processError("Процесс '" + program + "' не завершился за " + QString::number(timeoutMs) +
                              " мс (timeout).");
        }
        m_workingDir.clear();
        return false;
    }

    if (syncProcess.exitStatus() != QProcess::NormalExit || syncProcess.exitCode() != 0)
    {
        QString errorString = QString("Процесс '%1' завершился с ошибкой. Код: %2, Статус: %3.")
                                  .arg(QFileInfo(program).fileName())
                                  .arg(syncProcess.exitCode())
                                  .arg(syncProcess.exitStatus() == QProcess::NormalExit ? "Normal" : "Crash");
        emit processError(errorString);
        QByteArray stderrData = syncProcess.readAllStandardError();
        if (!stderrData.isEmpty())
        {
            emit processError("STDERR: " + QString::fromUtf8(stderrData));
        }
        m_workingDir.clear();
        return false;
    }

    output = syncProcess.readAllStandardOutput();
    QString outStr = QString::fromUtf8(output);
    emit processOutput("Процесс успешно завершен. Получено " + QString::number(output.size()) + " байт данных:\n" +
                       trimTrailingAsciiSpaces(outStr));
    m_workingDir.clear();
    return true;
}

void ProcessManager::killProcess()
{
    killActiveProcesses();
}

void ProcessManager::killActiveProcesses()
{
    m_wasKilled = true;
    if (m_activeProcesses.isEmpty())
        return;

    if (!m_destroying)
    {
        emit processOutput(
            QString("Принудительное завершение %1 дочерних процессов...").arg(m_activeProcesses.count()));
    }

    // Копируем список, так как он может изменяться во время итерации
    QList<QProcess*> processesToKill = m_activeProcesses;
    m_activeProcesses.clear();

    for (QProcess* process : processesToKill)
    {
        if (!process)
        {
            continue;
        }
        if (m_destroying)
        {
            process->disconnect(this);
            m_stdoutBuffers.remove(process);
            m_stderrBuffers.remove(process);
        }
        if (process->state() != QProcess::NotRunning)
        {
            process->terminate();
            if (!process->waitForFinished(500))
            {
                process->kill();
                process->waitForFinished(1000);
            }
        }
    }
}

bool ProcessManager::wasKilled() const
{
    return m_wasKilled;
}

void ProcessManager::onReadyReadStandardOutput()
{
    QProcess* process = qobject_cast<QProcess*>(sender());
    if (!process)
        return;
    emitBufferedLines(process, process->readAllStandardOutput(), false);
}

void ProcessManager::onReadyReadStandardError()
{
    QProcess* process = qobject_cast<QProcess*>(sender());
    if (!process)
        return;
    emitBufferedLines(process, process->readAllStandardError(), true);
}

void ProcessManager::emitBufferedLines(QProcess* process, const QByteArray& chunk, bool isStdErr)
{
    QByteArray& buffer = isStdErr ? m_stderrBuffers[process] : m_stdoutBuffers[process];
    QByteArray incoming = chunk;
    incoming.replace("\r\n", "\n");
    incoming.replace('\r', '\n');
    buffer += incoming;

    qsizetype lineEnd = buffer.indexOf('\n');
    while (lineEnd >= 0)
    {
        const QByteArray rawLine = buffer.left(lineEnd);
        buffer.remove(0, lineEnd + 1);
        if (!rawLine.isEmpty())
        {
            const QString line = QString::fromUtf8(rawLine);
            if (isStdErr)
            {
                emit processStdErr(line);
            }
            else
            {
                emit processOutput(line);
            }
        }
        lineEnd = buffer.indexOf('\n');
    }
}

void ProcessManager::flushProcessBuffers(QProcess* process)
{
    auto flushOne = [&](QHash<QProcess*, QByteArray>& map, bool isStdErr)
    {
        if (!map.contains(process))
        {
            return;
        }
        const QString tail = QString::fromUtf8(map.value(process));
        if (!tail.trimmed().isEmpty())
        {
            if (isStdErr)
            {
                emit processStdErr(tail);
            }
            else
            {
                emit processOutput(tail);
            }
        }
        map.remove(process);
    };

    flushOne(m_stdoutBuffers, false);
    flushOne(m_stderrBuffers, true);
}
