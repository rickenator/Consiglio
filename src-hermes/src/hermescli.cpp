#include "hermescli.h"

#include "acpclient.h"
#include "confighistory.h"
#include "hermessetup.h"
#include "uiutil.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

QString HermesCli::executableOverride() {
    return QSettings().value("hermes/executable").toString().trimmed();
}

bool HermesCli::setExecutableOverride(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed == executableOverride()) return true;
    QString error;
    if (!ConfigHistory::instance().settingsAboutToChange(&error)) return false;
    QSettings settings;
    if (trimmed.isEmpty()) settings.remove("hermes/executable");
    else settings.setValue("hermes/executable", trimmed);
    settings.sync();
    ConfigHistory::instance().settingsChanged(
        QStringLiteral("Consiglio settings: hermes/executable -> %1")
            .arg(trimmed.isEmpty() ? QStringLiteral("(automatic)") : trimmed));
    return true;
}

namespace {
int g_statusCounter = 0;
} // namespace

void HermesCli::setRunExecutable(const QString &path) { HermesSetup::setRunExecutable(path); }
QString HermesCli::runExecutable() { return HermesSetup::runExecutable(); }

QString HermesCli::executable() {
    if (!HermesSetup::runExecutable().isEmpty()) return HermesSetup::runExecutable();
    return AcpClient::resolveExecutable(HermesSetup::launchExecutable());
}

QStringList HermesCli::providerSetupArgs(const QList<QStringList> &terminalAuthArgs) {
    for (const QStringList &args : terminalAuthArgs) {
        if (args.isEmpty()) continue;
        if (args.first().startsWith(QLatin1Char('-')))
            return QStringList{QStringLiteral("acp")} + args;
        return args;   // already a subcommand
    }
    return {QStringLiteral("model")};
}

QString HermesCli::stripAnsi(const QString &text) {
    static const QRegularExpression ansi(QStringLiteral("\\x1B(?:\\[[0-?]*[ -/]*[@-~]|\\][^\\x07]*\\x07|[@-Z\\\\-_])"));
    QString out = text;
    out.remove(ansi);
    out.remove(QLatin1Char('\r'));
    return out;
}

QProcess *HermesCli::run(const QStringList &args, QObject *context,
                         std::function<void(int, const QString &)> done, int timeoutMs,
                         std::function<void(const QString &)> progress) {
    return runOn(QString(), args, context, std::move(done), timeoutMs, std::move(progress));
}

QProcess *HermesCli::runOn(const QString &executable, const QStringList &args, QObject *context,
                           std::function<void(int, const QString &)> done, int timeoutMs,
                           std::function<void(const QString &)> progress) {
    // Not a child of `context`: a widget deletes its children before its
    // QPointers clear, so a child process killed then would run `done` on a
    // half-destroyed widget. Instead, when the context goes away the process
    // is killed and `done` is dropped.
    auto *proc = new QProcess();
    auto dead = std::make_shared<bool>(false);
    if (context) {
        QObject::connect(context, &QObject::destroyed, proc, [proc, dead]() {
            *dead = true;
            proc->disconnect();
            if (proc->state() != QProcess::NotRunning) proc->kill();
            proc->deleteLater();
        });
    }
    QProcessEnvironment env = HermesSetup::processEnvironment();
    env.insert("NO_COLOR", "1");
    env.insert("TERM", "dumb");
    env.insert("PYTHONIOENCODING", "utf-8");
    env.insert("HERMES_NO_PAGER", "1");
    proc->setProcessEnvironment(env);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    auto output = std::make_shared<QString>();
    auto finished = std::make_shared<bool>(false);
    auto finish = [proc, done, output, finished, dead](int code) {
        if (*finished || *dead) return;
        *finished = true;
        if (done) done(code, stripAnsi(*output));
        proc->deleteLater();
    };
    QObject::connect(proc, &QProcess::readyRead, proc, [proc, output, progress]() {
        const QString chunk = QString::fromUtf8(proc->readAll());
        output->append(chunk);
        if (progress) progress(stripAnsi(chunk));
    });
    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), proc,
                     [proc, output, finish](int code, QProcess::ExitStatus status) {
                         output->append(QString::fromUtf8(proc->readAll()));
                         finish(status == QProcess::NormalExit ? code : -1);
                     });
    QObject::connect(proc, &QProcess::errorOccurred, proc, [proc, output, finish](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            output->append(QObject::tr("Could not start “%1”: %2").arg(proc->program(), proc->errorString()));
            finish(-1);
        }
    });
    if (timeoutMs > 0) {
        QTimer::singleShot(timeoutMs, proc, [proc, output, finish]() {
            if (proc->state() != QProcess::NotRunning) {
                output->append(QObject::tr("\n(timed out)"));
                proc->kill();
                finish(-1);
            }
        });
    }
    proc->start(executable.isEmpty() ? HermesCli::executable() : executable, args);
    return proc;
}

static QString shellQuote(const QString &s) {
    QString q = s;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

QStringList HermesCli::terminalCommand(const QStringList &args) {
    QStringList parts{shellQuote(executable())};
    for (const QString &a : args) parts << shellQuote(a);
#if defined(Q_OS_WIN)
    QStringList cmd{"cmd.exe", "/c", "start", "Hermes", "cmd.exe", "/k", executable()};
    cmd += args;
    return cmd;
#else
    return terminalCommandForScript(parts.join(' '));
#endif
}

QStringList HermesCli::terminalCommandForScript(const QString &command) {
    const QString script = command
        + QStringLiteral("; status=$?; echo; printf 'Press Enter to close… '; read _; exit $status");
#if defined(Q_OS_MACOS)
    QString escaped = script;
    escaped.replace('\\', "\\\\").replace('"', "\\\"");
    return {"osascript", "-e", QStringLiteral("tell application \"Terminal\" to do script \"%1\"").arg(escaped),
            "-e", "tell application \"Terminal\" to activate"};
#elif defined(Q_OS_WIN)
    Q_UNUSED(script);
    return {};
#else
    struct Term { const char *bin; QStringList prefix; };
    const QList<Term> terms = {
        // The desktop's default first (Debian alternatives, then the
        // freedesktop default-terminal launcher), then known terminals —
        // Ptyxis and GNOME Console are the defaults on current Fedora/GNOME.
        {"x-terminal-emulator", {"-e"}}, {"xdg-terminal-exec", {}}, {"ptyxis", {"--"}}, {"kgx", {"--"}},
        {"gnome-terminal", {"--"}}, {"konsole", {"-e"}}, {"xfce4-terminal", {"-x"}}, {"mate-terminal", {"-x"}},
        {"lxterminal", {"-e"}}, {"qterminal", {"-e"}}, {"terminator", {"-x"}}, {"ghostty", {"-e"}},
        {"kitty", {}}, {"alacritty", {"-e"}}, {"wezterm", {"start", "--"}}, {"foot", {}}, {"tilix", {"-e"}},
        {"xterm", {"-e"}},
    };
    QStringList candidates;
    const QString preferred = qEnvironmentVariable("TERMINAL");
    if (!preferred.isEmpty()) {
        const QString path = QStandardPaths::findExecutable(preferred);
        if (!path.isEmpty()) return {path, "-e", "sh", "-c", script};
    }
    for (const auto &t : terms) {
        const QString path = QStandardPaths::findExecutable(QString::fromLatin1(t.bin));
        if (path.isEmpty()) continue;
        QStringList cmd{path};
        cmd += t.prefix;
        cmd << "sh" << "-c" << script;
        return cmd;
    }
    return {};
#endif
}

bool HermesCli::terminalAvailable() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return true;
#else
    return !terminalCommandForScript(QStringLiteral("true")).isEmpty();
#endif
}

namespace {
bool hermesExists(QString *exe) {
    const QString e = HermesCli::executable();
    if (exe) *exe = e;
    if (QFileInfo(e).isAbsolute() || e.contains(QLatin1Char('/')) || e.contains(QLatin1Char('\\')))
        return QFileInfo(e).isFile() && QFileInfo(e).isExecutable();
    return !QStandardPaths::findExecutable(e).isEmpty();
}
} // namespace

QString HermesCli::openInTerminalTracked(const QStringList &args, QString *error) {
#if defined(Q_OS_WIN)
    return openInTerminal(args, error) ? QString() : QString();
#else
    QString exe;
    if (!hermesExists(&exe)) {
        if (error) *error = QObject::tr("Hermes isn't installed (couldn't find “%1”), so there's nothing to run. "
                                        "Install Hermes first.").arg(exe);
        return QString();
    }
    const QString status = QDir::temp().filePath(QStringLiteral("consiglio-hermes-%1-%2.status")
                                                     .arg(QCoreApplication::applicationPid()).arg(++g_statusCounter));
    QFile::remove(status);
    QStringList parts{shellQuote(executable())};
    for (const QString &a : args) parts << shellQuote(a);
    const QString f = shellQuote(status);
    const QString script = QStringLiteral("trap 'echo 129 > %1; exit 129' HUP INT TERM; %2; s=$?; echo $s > %1; (exit $s)")
                               .arg(f, parts.join(' '));
    const QStringList cmd = terminalCommandForScript(script);
    QString err;
    if (cmd.isEmpty()) {
        err = QObject::tr("No terminal emulator was found. Run this in a terminal instead:\n\n%1 %2")
                  .arg(executable(), args.join(' '));
    } else {
        QProcess proc;
        proc.setProgram(cmd.first());
        proc.setArguments(cmd.mid(1));
        proc.setProcessEnvironment(HermesSetup::processEnvironment());
        if (!proc.startDetached()) err = QObject::tr("Could not open a terminal (%1).").arg(cmd.first());
    }
    if (!err.isEmpty()) {
        if (error) *error = err;
        return QString();
    }
    return status;
#endif
}

bool HermesCli::openInTerminal(const QStringList &args, QString *error) {
    QString exe;
    const QString found = QFileInfo(exe).isAbsolute() || exe.contains(QLatin1Char('/'))
                              ? (QFileInfo(exe).isExecutable() ? exe : QString())
                              : QStandardPaths::findExecutable(exe);
    if (!hermesExists(&exe)) {
        if (error) *error = QObject::tr("Hermes isn't installed (couldn't find “%1”), so there's nothing to run. "
                                        "Install Hermes first.").arg(exe);
        return false;
    }
    const QStringList cmd = terminalCommand(args);
    if (cmd.isEmpty()) {
        if (error) {
            *error = QObject::tr("No terminal emulator was found. Run this in a terminal instead:\n\n%1 %2")
                         .arg(executable(), args.join(' '));
        }
        return false;
    }
    // The terminal (and the hermes in it) gets the same environment as every
    // other Hermes process Consiglio starts: a separate copy keeps its own
    // HERMES_HOME instead of configuring the user's main Hermes.
    QProcess proc;
    proc.setProgram(cmd.first());
    proc.setArguments(cmd.mid(1));
    proc.setProcessEnvironment(HermesSetup::processEnvironment());
    if (!proc.startDetached()) {
        if (error) *error = QObject::tr("Could not open a terminal (%1).").arg(cmd.first());
        return false;
    }
    return true;
}

QList<HermesCli::ConfigSection> HermesCli::parseConfigShow(const QString &raw) {
    QList<ConfigSection> sections;
    const QString text = stripAnsi(raw);
    static const QRegularExpression colon(QStringLiteral("^\\s{1,4}([^:]{1,40}?):\\s+(.*)$"));
    static const QRegularExpression spaced(QStringLiteral("^\\s{1,4}(\\S.*?)\\s{2,}(\\S.*)$"));
    static const QRegularExpression notSet(QStringLiteral("^\\s{1,4}(\\S.*?)\\s+\\(not set\\)\\s*$"));
    bool inApiKeys = false;
    for (const QString &line : text.split('\n')) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) continue;
        const QChar first = trimmed.at(0);
        if (first == QChar(0x250C) || first == QChar(0x2502) || first == QChar(0x2514)) continue;  // ┌ │ └
        if (first == QChar(0x2500)) break;  // ──── footer
        if (first == QChar(0x25C6)) {       // ◆ Section
            ConfigSection s;
            s.title = trimmed.mid(1).trimmed();
            inApiKeys = s.title.contains(QLatin1String("key"), Qt::CaseInsensitive)
                        || s.title.contains(QLatin1String("secret"), Qt::CaseInsensitive);
            sections.append(s);
            continue;
        }
        if (sections.isEmpty()) continue;
        ConfigRow row;
        if (const auto m = notSet.match(line); m.hasMatch()) {
            row.key = m.captured(1).trimmed();
            if (row.key.endsWith(':')) row.key.chop(1);
            row.value = QObject::tr("Not set");
            row.set = false;
        } else if (const auto c = colon.match(line); c.hasMatch()) {
            row.key = c.captured(1).trimmed();
            row.value = c.captured(2).trimmed();
        } else if (const auto s = spaced.match(line); s.hasMatch()) {
            row.key = s.captured(1).trimmed();
            row.value = s.captured(2).trimmed();
        } else {
            row.key = trimmed;
        }
        if (inApiKeys) {
            row.secret = true;
            if (row.set) row.value = QObject::tr("Configured");
        } else {
            row.value = ui::maskSecrets(row.value);
            if (row.value == QLatin1String("not configured")) row.set = false;
        }
        // Python dict values ("{'default': 'x', 'provider': 'custom'}") → one row each.
        if (row.value.startsWith('{') && row.value.endsWith('}')) {
            static const QRegularExpression pair(
                QStringLiteral("'([\\w.-]+)'\\s*:\\s*(?:'([^']*)'|\"([^\"]*)\"|([^,}]+))"));
            auto it = pair.globalMatch(row.value);
            bool any = false;
            while (it.hasNext()) {
                const auto m = it.next();
                ConfigRow sub;
                QString k = m.captured(1);
                k.replace('_', ' ');
                if (k == QLatin1String("base url")) k = QStringLiteral("base URL");
                if (!k.isEmpty()) k[0] = k.at(0).toUpper();
                sub.key = row.key + QStringLiteral(" · ") + k;
                QString v = m.captured(2);
                if (v.isEmpty()) v = m.captured(3);
                if (v.isEmpty()) v = m.captured(4).trimmed();
                sub.value = ui::maskSecrets(v);
                sections.last().rows.append(sub);
                any = true;
            }
            if (any) continue;
        }
        sections.last().rows.append(row);
    }
    return sections;
}

QString HermesCli::installerTerminalScript(const HermesSetup::InstallCommand &command) {
    if (command.statusFile.isEmpty()) return command.posixScript;
    // Report how the installer ended: its exit code, or 129 when the terminal
    // window is closed mid-install. The dialog watches this file instead of
    // guessing from whether a hermes binary has appeared yet.
    const QString f = HermesSetup::shellQuote(command.statusFile);
    return QStringLiteral("trap 'echo 129 > %1; exit 129' HUP INT TERM; "
                          "CONSIGLIO_HINT_FILE=%2 sh -c %3; s=$?; echo $s > %1; (exit $s)")
        .arg(f, HermesSetup::shellQuote(command.statusFile + QStringLiteral(".hint")),
             HermesSetup::shellQuote(command.posixScript));
}

bool HermesCli::openInstallerInTerminal(const HermesSetup::InstallCommand &command, QString *error) {
#if defined(Q_OS_WIN)
    if (command.windowsArgv.isEmpty()) {
        if (error) *error = QObject::tr("This install isn't available on Windows.");
        return false;
    }
    // A new console window, so the user sees (and can answer) the installer.
    if (!QProcess::startDetached(command.windowsArgv.first(), command.windowsArgv.mid(1))) {
        if (error) *error = QObject::tr("Could not start PowerShell. Run this in PowerShell instead:\n\n%1").arg(command.display);
        return false;
    }
    return true;
#else
    const QStringList cmd = terminalCommandForScript(installerTerminalScript(command));
    if (cmd.isEmpty()) {
        if (error) *error = QObject::tr("No terminal emulator was found. Run this in a terminal instead:\n\n%1").arg(command.display);
        return false;
    }
    if (!QProcess::startDetached(cmd.first(), cmd.mid(1))) {
        if (error) *error = QObject::tr("Could not open a terminal (%1).").arg(cmd.first());
        return false;
    }
    return true;
#endif
}
