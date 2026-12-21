#include "installprocess.h"

#include "hermescli.h"

#include <QStandardPaths>
#include <QTimer>

#ifdef Q_OS_UNIX
#include <signal.h>
#include <sys/types.h>
#endif

InstallProcess::InstallProcess(QObject *parent) : QObject(parent) {}

InstallProcess::~InstallProcess() {
    if (isRunning()) {
        disconnect(m_proc, nullptr, this, nullptr);
        cancel();
        if (m_proc) m_proc->waitForFinished(2000);
    }
}

bool InstallProcess::isRunning() const { return m_proc && m_proc->state() != QProcess::NotRunning; }

bool InstallProcess::start(const QString &script, const QProcessEnvironment &env) {
    if (isRunning()) return false;
    if (m_proc) m_proc->deleteLater();
    m_cancelled = false;
    m_done = false;
    auto *p = new QProcess(this);
    m_proc = p;
    QProcessEnvironment e = env;
    // Plain output: no colour codes or progress redraws in the log.
    e.insert(QStringLiteral("NO_COLOR"), QStringLiteral("1"));
    e.insert(QStringLiteral("TERM"), QStringLiteral("dumb"));
    p->setProcessEnvironment(e);
    p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p, &QProcess::readyRead, this, [this, p]() {
        const QString chunk = HermesCli::stripAnsi(QString::fromUtf8(p->readAll()));
        if (!chunk.isEmpty()) emit output(chunk);
    });
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, p](int code, QProcess::ExitStatus status) {
                const QString rest = HermesCli::stripAnsi(QString::fromUtf8(p->readAll()));
                if (!rest.isEmpty()) emit output(rest);
                finish(status == QProcess::NormalExit ? code : -1, QString());
            });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart)
            finish(-1, tr("Couldn't start the installer: %1").arg(p->errorString()));
    });
    // setsid (util-linux) gives the run its own process group; without it
    // (macOS) Cancel stops the shell and the installer notices its parent went.
    const QString setsid = QStandardPaths::findExecutable(QStringLiteral("setsid"));
    m_groupKill = !setsid.isEmpty();
    if (m_groupKill) p->start(setsid, {QStringLiteral("-w"), QStringLiteral("sh"), QStringLiteral("-c"), script});
    else p->start(QStringLiteral("sh"), {QStringLiteral("-c"), script});
    return true;
}

void InstallProcess::cancel() {
    if (!isRunning()) return;
    m_cancelled = true;
    QProcess *p = m_proc;
#ifdef Q_OS_UNIX
    const qint64 pid = p->processId();
    if (m_groupKill && pid > 0) {
        ::kill(-pid_t(pid), SIGTERM);
        p->terminate();
        QTimer::singleShot(3000, p, [p, pid]() {
            if (p->state() != QProcess::NotRunning) ::kill(-pid_t(pid), SIGKILL);
        });
        return;
    }
#endif
    p->terminate();
    QTimer::singleShot(3000, p, [p]() { if (p->state() != QProcess::NotRunning) p->kill(); });
}

void InstallProcess::finish(int code, const QString &error) {
    if (m_done) return;
    m_done = true;
    emit finished(code, m_cancelled, error);
}
