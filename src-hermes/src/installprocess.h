#pragma once

#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>

// Runs the official Hermes installer inside Consiglio when there is no
// terminal to run it in: `sh -c <script>`, output streamed line by line,
// cancellable. On Linux the script gets its own session (setsid) so Cancel
// stops the installer's children (curl, git, uv) too, not just the shell.
class InstallProcess : public QObject {
    Q_OBJECT
public:
    explicit InstallProcess(QObject *parent = nullptr);
    ~InstallProcess() override;

    bool isRunning() const;
    // Starts `sh -c script`. Returns false if a run is already in progress.
    bool start(const QString &script, const QProcessEnvironment &env = QProcessEnvironment::systemEnvironment());
    // Stops the run (SIGTERM to the process group, then SIGKILL). finished()
    // follows with cancelled = true.
    void cancel();

signals:
    void output(const QString &text);   // ANSI codes and \r stripped
    // exitCode is -1 when the shell couldn't start or crashed.
    void finished(int exitCode, bool cancelled, const QString &error);

private:
    void finish(int code, const QString &error);

    QPointer<QProcess> m_proc;
    bool m_cancelled = false;
    bool m_groupKill = false;
    bool m_done = true;
};
