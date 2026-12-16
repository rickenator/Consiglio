#include "confighistory.h"

#include "hermessetup.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QMutexLocker>
#include <QRecursiveMutex>
#include <QRegularExpression>

namespace {

QRecursiveMutex &historyMutex() {
    static QRecursiveMutex m;
    return m;
}

QString &overrideHermesHome() {
    static QString s;
    return s;
}
QString &overrideConsiglioSettings() {
    static QString s;
    return s;
}
QString &overrideRepoDir() {
    static QString s;
    return s;
}

ConfigHistory::RestoreConfirmHandler &restoreHandler() {
    static ConfigHistory::RestoreConfirmHandler h;
    return h;
}

QByteArray readBytes(const QString &path, bool *exists = nullptr) {
    if (exists) *exists = false;
    QFile f(path);
    if (!f.exists()) return {};
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (exists) *exists = true;
    return f.readAll();
}

bool writeBytes(const QString &path, const QByteArray &bytes, QString *error) {
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir)) {
        if (error) *error = QStringLiteral("couldn't create folder %1").arg(dir);
        return false;
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
        if (error) *error = QStringLiteral("couldn't write %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}

QString stampNow() {
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
}

} // namespace

ConfigHistory::ConfigHistory() = default;

ConfigHistory &ConfigHistory::instance() {
    static ConfigHistory h;
    return h;
}

// ─── Paths ────────────────────────────────────────────────────────────────

QString ConfigHistory::hermesConfigPath() {
    if (!overrideHermesHome().isEmpty())
        return QDir(overrideHermesHome()).filePath(QStringLiteral("config.yaml"));
    const QProcessEnvironment env = HermesSetup::processEnvironment();
    QString home = env.value(QStringLiteral("HERMES_HOME"));
    if (home.isEmpty()) home = QDir(QDir::homePath()).filePath(QStringLiteral(".hermes"));
    return QDir(QDir::cleanPath(home)).filePath(QStringLiteral("config.yaml"));
}

QString ConfigHistory::consiglioSettingsPath() {
    if (!overrideConsiglioSettings().isEmpty())
        return QDir::cleanPath(overrideConsiglioSettings());
    QString file = QSettings().fileName();
    if (file.isEmpty()) {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
        file = QDir(dir.isEmpty() ? QDir::homePath() : dir).filePath(QStringLiteral("Consiglio.ini"));
    }
    return QDir::cleanPath(file);
}

QString ConfigHistory::repoDir() {
    if (!overrideRepoDir().isEmpty()) return QDir::cleanPath(overrideRepoDir());
    const QString settings = consiglioSettingsPath();
    const QString parent = QFileInfo(settings).absolutePath();
    const QString base = parent.isEmpty() || parent == QLatin1String(".")
        ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        : parent;
    return QDir::cleanPath(QDir(base.isEmpty() ? QDir::homePath() : base).filePath(QStringLiteral("config-history")));
}

QStringList ConfigHistory::trackedPaths() {
    return {QStringLiteral("hermes/config.yaml"), QStringLiteral("consiglio/Consiglio.ini")};
}

QStringList ConfigHistory::excludedPaths() {
    return {QStringLiteral(".env"), QStringLiteral("auth.json"), QStringLiteral("sessions"),
            QStringLiteral("state.db"), QStringLiteral("skills"), QStringLiteral("caches"),
            QStringLiteral("logs"), QStringLiteral("consiglio-backups"), QStringLiteral("metrics.json")};
}

QStringList ConfigHistory::excludedLabels() {
    return {QStringLiteral(".env (API keys)"), QStringLiteral("auth.json"), QStringLiteral("sessions/"),
            QStringLiteral("state.db"), QStringLiteral("skills/"), QStringLiteral("caches/"),
            QStringLiteral("logs/"), QStringLiteral("consiglio-backups/"), QStringLiteral("metrics.json")};
}

void ConfigHistory::setPathOverrides(const QString &hermesHome, const QString &consiglioSettingsFile,
                                     const QString &repoDirectory) {
    overrideHermesHome() = hermesHome;
    overrideConsiglioSettings() = consiglioSettingsFile;
    overrideRepoDir() = repoDirectory;
}

void ConfigHistory::clearPathOverrides() {
    overrideHermesHome().clear();
    overrideConsiglioSettings().clear();
    overrideRepoDir().clear();
}

QString ConfigHistory::repoPath(const QString &rel) const {
    return QDir(repoDir()).filePath(rel);
}

QString ConfigHistory::snapshotsDir() const {
    return QDir(repoDir()).filePath(QStringLiteral("snapshots"));
}

QList<ConfigHistory::TrackedFile> ConfigHistory::presentSources() const {
    QList<TrackedFile> out;
    const QString hermes = hermesConfigPath();
    if (QFileInfo::exists(hermes) && QFileInfo(hermes).isFile())
        out.append({QStringLiteral("hermes/config.yaml"), hermes});
    QString settings = consiglioSettingsPath();
    if (QFileInfo::exists(settings) && QFileInfo(settings).isFile())
        out.append({QStringLiteral("consiglio/Consiglio.ini"), settings});
    return out;
}

// ─── Git plumbing ─────────────────────────────────────────────────────────

bool ConfigHistory::gitAvailable(QString *executable) const {
    const QString exe = QStandardPaths::findExecutable(QStringLiteral("git"));
    if (executable) *executable = exe;
    return !exe.isEmpty();
}

int ConfigHistory::runGit(const QStringList &args, QByteArray *out, QString *err, int timeoutMs) const {
    QString gitExe;
    if (!gitAvailable(&gitExe)) {
        if (out) out->clear();
        if (err) *err = QStringLiteral("git is not available on PATH");
        return -1;
    }
    QStringList full;
    full << QStringLiteral("-C") << repoDir()
         << QStringLiteral("-c") << QStringLiteral("user.name=Consiglio")
         << QStringLiteral("-c") << QStringLiteral("user.email=consiglio@localhost")
         << QStringLiteral("-c") << QStringLiteral("commit.gpgsign=false")
         << QStringLiteral("-c") << QStringLiteral("core.autocrlf=false")
         << QStringLiteral("-c") << QStringLiteral("core.quotepath=false")
         << args;
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    env.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
    p.setProcessEnvironment(env);
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.start(gitExe, full);
    if (!p.waitForStarted(10000)) {
        if (out) out->clear();
        if (err) *err = QStringLiteral("couldn't start git: %1").arg(p.errorString());
        return -1;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(2000);
        if (out) out->clear();
        if (err) *err = QStringLiteral("git timed out");
        return -1;
    }
    const QByteArray stdoutBytes = p.readAllStandardOutput();
    const QByteArray stderrBytes = p.readAllStandardError();
    if (out) *out = stdoutBytes;
    if (err) *err = QString::fromUtf8(stderrBytes).trimmed();
    if (p.exitStatus() != QProcess::NormalExit) {
        if (err && err->isEmpty()) *err = QStringLiteral("git crashed");
        return -1;
    }
    return p.exitCode();
}

bool ConfigHistory::hasRepo() const {
    return QFileInfo::exists(QDir(repoDir()).filePath(QStringLiteral(".git")));
}

bool ConfigHistory::repoValid(QString *error) const {
    if (!hasRepo()) {
        if (error) *error = QStringLiteral("no configuration history repository exists yet");
        return false;
    }
    QByteArray out;
    QString err;
    const int code = runGit({QStringLiteral("rev-parse"), QStringLiteral("--git-dir")}, &out, &err);
    if (code != 0) {
        if (error) *error = err.isEmpty() ? QStringLiteral("configuration history repository is damaged") : err;
        return false;
    }
    return true;
}

bool ConfigHistory::hasHead() const {
    QByteArray out;
    QString err;
    return runGit({QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("-q"), QStringLiteral("HEAD")},
                  &out, &err) == 0;
}

void ConfigHistory::writeRepoGitignore(QString *error) {
    const QByteArray content =
        "# Secrets, runtime state and caches are never versioned here.\n"
        ".env\n"
        "**/.env\n"
        "auth.json\n"
        "**/auth.json\n"
        "state.db\n"
        "**/state.db\n"
        "sessions/\n"
        "**/sessions/\n"
        "skills/\n"
        "**/skills/\n"
        "caches/\n"
        "**/caches/\n"
        "logs/\n"
        "**/logs/\n"
        "consiglio-backups/\n"
        "**/consiglio-backups/\n"
        "metrics.json\n"
        "**/metrics.json\n"
        "snapshots/\n";
    writeBytes(QDir(repoDir()).filePath(QStringLiteral(".gitignore")), content, error);
}

bool ConfigHistory::initRepo(QString *error) {
    if (!QDir().mkpath(repoDir())) {
        if (error) *error = QStringLiteral("couldn't create the configuration history folder %1").arg(repoDir());
        return false;
    }
    QByteArray out;
    QString err;
    const int code = runGit({QStringLiteral("init"), QStringLiteral("-q")}, &out, &err);
    if (code != 0) {
        if (error) *error = err.isEmpty() ? QStringLiteral("git init failed") : err;
        return false;
    }
    writeRepoGitignore(nullptr);
    return true;
}

bool ConfigHistory::syncWorktree(QString *error) {
    // Flush any pending QSettings writes before copying Consiglio's settings.
    QSettings().sync();
    const QList<TrackedFile> sources = presentSources();
    QStringList sourceRels;
    for (const TrackedFile &s : sources) sourceRels << s.rel;
    for (const QString &rel : trackedPaths()) {
        const QString dst = repoPath(rel);
        const bool present = sourceRels.contains(rel);
        if (present) {
            const TrackedFile s = sources.at(sourceRels.indexOf(rel));
            bool exists = false;
            const QByteArray bytes = readBytes(s.abs, &exists);
            if (!exists) {
                if (error) *error = QStringLiteral("couldn't read %1").arg(s.abs);
                return false;
            }
            if (!writeBytes(dst, bytes, error)) return false;
        } else if (QFileInfo::exists(dst)) {
            QFile::remove(dst);
        }
    }
    writeRepoGitignore(nullptr);
    return true;
}

// ─── Fallback snapshots ───────────────────────────────────────────────────

ConfigHistory::Result ConfigHistory::fallbackLocked(const QString &message, const QString &reason,
                                                    bool forceEvenIfSame) {
    Result r;
    r.message = message;
    const QList<TrackedFile> sources = presentSources();
    if (sources.isEmpty()) {
        r.outcome = Outcome::Unchanged;
        return r;
    }
    if (!forceEvenIfSame) {
        QString latest;
        if (latestFallbackMatchesSources(&latest)) {
            r.outcome = Outcome::Unchanged;
            r.snapshotPath = latest;
            r.warning = QStringLiteral("%1; keeping the latest timestamped snapshot in %2.").arg(reason, latest);
            return r;
        }
    }
    auto fail = [&](const QString &msg) {
        r.outcome = Outcome::Failed;
        r.error = msg;
        emit notice(QStringLiteral("Config history backup failed: %1").arg(msg), true);
        return r;
    };
    const QString root = snapshotsDir();
    if (!QDir().mkpath(root)) {
        return fail(QStringLiteral("Couldn't create the snapshot folder %1; the configuration was not changed.").arg(root));
    }
    const QString base = stampNow();
    QString name = base;
    for (int n = 2; QFileInfo::exists(QDir(root).filePath(name)); ++n)
        name = base + QLatin1Char('-') + QString::number(n);
    const QString dir = QDir(root).filePath(name);
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("Couldn't create the snapshot folder %1; the configuration was not changed.").arg(dir));
    }
    QStringList written;
    for (const TrackedFile &s : sources) {
        bool exists = false;
        const QByteArray bytes = readBytes(s.abs, &exists);
        if (!exists) {
            return fail(QStringLiteral("Couldn't read %1 to snapshot it; the configuration was not changed.").arg(s.abs));
        }
        QString err;
        if (!writeBytes(QDir(dir).filePath(s.rel), bytes, &err)) {
            return fail(QStringLiteral("Couldn't write the fallback snapshot: %1; the configuration was not changed.").arg(err));
        }
        written << s.rel;
    }
    QString err;
    if (!writeBytes(QDir(dir).filePath(QStringLiteral("message.txt")), (message + QLatin1Char('\n')).toUtf8(), &err)) {
        return fail(QStringLiteral("Couldn't write the fallback snapshot manifest: %1").arg(err));
    }
    const QString manifest = QStringLiteral("created: %1\nreason: %2\nmessage: %3\nfiles:\n  %4\n")
                                 .arg(QDateTime::currentDateTime().toString(Qt::ISODate), reason, message,
                                      written.join(QStringLiteral("\n  ")));
    writeBytes(QDir(dir).filePath(QStringLiteral("manifest.txt")), manifest.toUtf8(), nullptr);
    r.outcome = Outcome::Fallback;
    r.files = written;
    r.snapshotPath = dir;
    r.warning = QStringLiteral("%1. Saved a timestamped snapshot at %2 instead.").arg(reason, dir);
    emit notice(QStringLiteral("Config backup warning: %1").arg(r.warning), true);
    return r;
}

bool ConfigHistory::latestFallbackMatchesSources(QString *path) const {
    const QList<Snapshot> snaps = fallbackSnapshotsLocked();
    if (snaps.isEmpty()) return false;
    const QString dir = snaps.first().path;
    if (path) *path = dir;
    for (const QString &rel : trackedPaths()) {
        const bool srcExists = QFileInfo::exists(repoPathForSource(rel));
        const QString snapFile = QDir(dir).filePath(rel);
        const bool snapExists = QFileInfo::exists(snapFile);
        if (srcExists != snapExists) return false;
        if (srcExists) {
            const QByteArray a = readBytes(repoPathForSource(rel));
            const QByteArray b = readBytes(snapFile);
            if (a != b) return false;
        }
    }
    return true;
}

QString ConfigHistory::repoPathForSource(const QString &rel) const {
    if (rel == QLatin1String("hermes/config.yaml")) return hermesConfigPath();
    if (rel == QLatin1String("consiglio/Consiglio.ini")) return consiglioSettingsPath();
    return QString();
}

// ─── Snapshots / commits ──────────────────────────────────────────────────

ConfigHistory::Result ConfigHistory::snapshotLocked(const QString &message, bool allowEmpty) {
    Result r;
    r.message = message;
    const QList<TrackedFile> sources = presentSources();
    if (sources.isEmpty() && !allowEmpty) {
        r.outcome = Outcome::Unchanged;
        return r;
    }
    QString gitExe;
    if (!gitAvailable(&gitExe)) {
        return fallbackLocked(message, QStringLiteral("git is not available on PATH"), true);
    }
    // A .git that exists but cannot be read is damaged: never touch it, and
    // keep the user's bytes safe in a timestamped snapshot instead.
    if (hasRepo()) {
        QString validErr;
        if (!repoValid(&validErr)) {
            return fallbackLocked(message, QStringLiteral("the configuration history repository is damaged (%1)").arg(validErr), true);
        }
    } else if (!sources.isEmpty()) {
        QString err;
        if (!initRepo(&err)) {
            return fallbackLocked(message, QStringLiteral("couldn't initialize the configuration history repository (%1)").arg(err), true);
        }
    } else {
        // allowEmpty with no config at all still needs a repo for the operation record.
        QString err;
        if (!initRepo(&err)) {
            r.outcome = Outcome::Failed;
            r.error = err;
            emit notice(QStringLiteral("Config history failed: %1").arg(err), true);
            return r;
        }
    }
    QString syncErr;
    if (!syncWorktree(&syncErr)) {
        return fallbackLocked(message, QStringLiteral("couldn't prepare the history working tree (%1)").arg(syncErr), true);
    }
    QByteArray out;
    QString err;
    int code = runGit({QStringLiteral("add"), QStringLiteral("-A"), QStringLiteral("--")}, &out, &err);
    if (code != 0) {
        return fallbackLocked(message, QStringLiteral("git add failed (%1)").arg(err.isEmpty() ? QString::number(code) : err), true);
    }
    const bool head = hasHead();
    bool hasStaged = true;
    if (head) {
        QByteArray diffOut;
        QString diffErr;
        const int diffCode = runGit({QStringLiteral("diff"), QStringLiteral("--cached"), QStringLiteral("--quiet")},
                                    &diffOut, &diffErr);
        if (diffCode == 0) hasStaged = false;
        else if (diffCode != 1) {
            return fallbackLocked(message, QStringLiteral("git diff failed (%1)").arg(diffErr.isEmpty() ? QString::number(diffCode) : diffErr), true);
        }
    }
    if (!hasStaged && !allowEmpty) {
        r.outcome = Outcome::Unchanged;
        return r;
    }
    if (!hasStaged && allowEmpty) {
        // Still record the operation with an empty commit.
        if (!head) {
            // No files yet; create an empty commit to record the operation.
        }
    }
    QStringList commitArgs{QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), message};
    if (!hasStaged) commitArgs << QStringLiteral("--allow-empty");
    code = runGit(commitArgs, &out, &err);
    if (code != 0) {
        return fallbackLocked(message, QStringLiteral("git commit failed (%1)").arg(err.isEmpty() ? QString::number(code) : err), true);
    }
    QByteArray fullOut;
    QString revErr;
    if (runGit({QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &fullOut, &revErr) == 0)
        r.fullCommitId = QString::fromUtf8(fullOut).trimmed();
    QByteArray shortOut;
    if (runGit({QStringLiteral("rev-parse"), QStringLiteral("--short"), QStringLiteral("HEAD")}, &shortOut, &revErr) == 0)
        r.commitId = QString::fromUtf8(shortOut).trimmed();
    QByteArray filesOut;
    if (runGit({QStringLiteral("show"), QStringLiteral("--name-only"), QStringLiteral("--format="),
                QStringLiteral("HEAD")}, &filesOut, &revErr) == 0) {
        for (const QString &line : QString::fromUtf8(filesOut).split(QLatin1Char('\n'))) {
            const QString f = line.trimmed();
            if (!f.isEmpty()) r.files << f;
        }
    }
    r.outcome = Outcome::Committed;
    emit notice(QStringLiteral("Config history: %1 — %2")
                    .arg(r.commitId.isEmpty() ? QStringLiteral("committed") : r.commitId, message),
                false);
    emit changed();
    return r;
}

ConfigHistory::Result ConfigHistory::snapshot(const QString &message, bool allowEmpty) {
    QMutexLocker locker(&historyMutex());
    return snapshotLocked(message, allowEmpty);
}

ConfigHistory::Result ConfigHistory::ensureInitializedLocked() {
    Result r;
    const QList<TrackedFile> sources = presentSources();
    if (sources.isEmpty()) {
        r.outcome = Outcome::Unchanged;
        return r;
    }
    QString gitExe;
    if (!gitAvailable(&gitExe)) {
        Result f = fallbackLocked(QStringLiteral("Initial configuration snapshot"),
                                  QStringLiteral("git is not available on PATH"), false);
        if (f.outcome == Outcome::Unchanged && !f.warning.isEmpty()) {
            // Make the git-unavailable warning visible even when the latest
            // fallback already matches the current bytes.
            emit notice(QStringLiteral("Config backup warning: %1").arg(f.warning), true);
        }
        return f;
    }
    if (hasRepo()) {
        QString validErr;
        if (!repoValid(&validErr)) {
            Result f = fallbackLocked(QStringLiteral("Initial configuration snapshot"),
                                      QStringLiteral("the configuration history repository is damaged (%1)").arg(validErr), true);
            return f;
        }
        if (!hasHead()) return snapshotLocked(QStringLiteral("Initial configuration snapshot"), false);
        return snapshotLocked(QStringLiteral("Configuration changed outside Consiglio"), false);
    }
    return snapshotLocked(QStringLiteral("Initial configuration snapshot"), false);
}

ConfigHistory::Result ConfigHistory::ensureInitialized() {
    QMutexLocker locker(&historyMutex());
    Result r = ensureInitializedLocked();
    if (r.outcome == Outcome::Committed) {
        m_startupNotice = QStringLiteral("Config history initialized: snapshot %1 (%2)")
                              .arg(r.commitId, r.files.join(QStringLiteral(", ")));
    } else if (r.outcome == Outcome::Fallback && !r.warning.isEmpty()) {
        m_startupNotice = r.warning;
    } else if (r.outcome == Outcome::Failed && !r.error.isEmpty()) {
        m_startupNotice = r.error;
    }
    return r;
}

QString ConfigHistory::takeStartupNotice() {
    const QString s = m_startupNotice;
    m_startupNotice.clear();
    return s;
}

ConfigHistory::Result ConfigHistory::prepareWriteLocked(const QString &beforeMessage) {
    Result r;
    const QString msg = beforeMessage.isEmpty() ? QStringLiteral("Snapshot before configuration change") : beforeMessage;
    const QList<TrackedFile> sources = presentSources();
    if (sources.isEmpty()) {
        r.outcome = Outcome::Unchanged;
        return r;
    }
    QString gitExe;
    if (!gitAvailable(&gitExe)) {
        return fallbackLocked(msg, QStringLiteral("git is not available on PATH"), true);
    }
    if (hasRepo()) {
        QString validErr;
        if (!repoValid(&validErr)) {
            return fallbackLocked(msg, QStringLiteral("the configuration history repository is damaged (%1)").arg(validErr), true);
        }
        if (!hasHead()) {
            Result init = snapshotLocked(QStringLiteral("Initial configuration snapshot"), false);
            if (!init.ok()) return init;
        }
        return snapshotLocked(msg, false);
    }
    // No repository yet: initialize and commit the original bytes first.
    return snapshotLocked(QStringLiteral("Initial configuration snapshot"), false);
}

ConfigHistory::Result ConfigHistory::prepareWrite(const QString &beforeMessage) {
    QMutexLocker locker(&historyMutex());
    return prepareWriteLocked(beforeMessage);
}

bool ConfigHistory::settingsAboutToChange(QString *error) {
    QMutexLocker locker(&historyMutex());
    const Result r = prepareWriteLocked(QStringLiteral("Snapshot before Consiglio settings change"));
    if (!r.ok()) {
        if (error) *error = r.error;
        emit notice(QStringLiteral("Config settings change blocked: %1").arg(r.error), true);
        return false;
    }
    return true;
}

ConfigHistory::Result ConfigHistory::settingsChanged(const QString &message, bool allowEmpty) {
    QMutexLocker locker(&historyMutex());
    return snapshotLocked(message, allowEmpty);
}

// ─── History browsing ─────────────────────────────────────────────────────

QList<ConfigHistory::Commit> ConfigHistory::history(QString *error) const {
    QMutexLocker locker(&historyMutex());
    QList<Commit> list;
    if (error) error->clear();
    QString gitExe;
    if (!gitAvailable(&gitExe)) {
        if (error) *error = QStringLiteral("git is not available on PATH");
        return list;
    }
    if (!hasRepo()) return list;
    QString validErr;
    if (!repoValid(&validErr)) {
        if (error) *error = validErr;
        return list;
    }
    if (!hasHead()) return list;
    QByteArray out;
    QString err;
    const int code = runGit({QStringLiteral("log"), QStringLiteral("--format=%x1e%H%x1f%h%x1f%ct%x1f%s"),
                             QStringLiteral("--name-only")}, &out, &err, 30000);
    if (code != 0) {
        if (error) *error = err.isEmpty() ? QStringLiteral("git log failed") : err;
        return list;
    }
    const QString text = QString::fromUtf8(out);
    const QStringList records = text.split(QChar(0x1e), Qt::SkipEmptyParts);
    for (const QString &rec : records) {
        QStringList lines = rec.split(QLatin1Char('\n'));
        if (lines.isEmpty()) continue;
        const QStringList fields = lines.takeFirst().split(QChar(0x1f));
        if (fields.size() < 4) continue;
        Commit c;
        c.id = fields.at(0);
        c.shortId = fields.at(1);
        c.when = QDateTime::fromSecsSinceEpoch(fields.at(2).toLongLong());
        c.message = fields.at(3);
        for (const QString &line : lines) {
            const QString f = line.trimmed();
            if (!f.isEmpty()) c.files << f;
        }
        list << c;
    }
    return list;
}

bool ConfigHistory::commitExists(const QString &commit) const {
    if (commit.trimmed().isEmpty()) return false;
    if (!hasRepo()) return false;
    QByteArray out;
    QString err;
    return runGit({QStringLiteral("cat-file"), QStringLiteral("-e"), commit + QStringLiteral("^{commit}")},
                  &out, &err) == 0;
}

QString ConfigHistory::diff(const QString &commit, QString *error) const {
    QMutexLocker locker(&historyMutex());
    if (error) error->clear();
    QString gitExe;
    if (!gitAvailable(&gitExe)) {
        if (error) *error = QStringLiteral("git is not available on PATH");
        return QString();
    }
    if (!commitExists(commit)) {
        if (error) *error = QStringLiteral("That configuration version no longer exists.");
        return QString();
    }
    QByteArray out;
    QString err;
    const int code = runGit({QStringLiteral("show"), QStringLiteral("--date=short"),
                             QStringLiteral("--format=commit %H  (%ad)%n%n%s%n"),
                             QStringLiteral("--unified=1"), QStringLiteral("--patch"), commit}, &out, &err, 30000);
    if (code != 0) {
        if (error) *error = err.isEmpty() ? QStringLiteral("git show failed") : err;
        return QString();
    }
    // Compact the patch for the details viewer: keep the commit header,
    // message, file header and hunks, dropping redundant index/---/+++ lines
    // and collapsing repeated blank lines so changed lines stay visible in the
    // Settings pane without scrolling.
    static const QRegularExpression fileHdr(QStringLiteral("^\\+\\+\\+ (/dev/null|b/)"));
    static const QRegularExpression oldHdr(QStringLiteral("^--- (/dev/null|a/)"));
    static const QRegularExpression idxLine(QStringLiteral("^index [0-9a-f]+\\.\\.[0-9a-f]+"));
    QStringList kept;
    for (const QString &line : QString::fromUtf8(out).split(QLatin1Char('\n'))) {
        if (fileHdr.match(line).hasMatch() || oldHdr.match(line).hasMatch() || idxLine.match(line).hasMatch())
            continue;
        if (line.trimmed().isEmpty()) continue;
        kept << line;
    }
    return kept.join(QLatin1Char('\n')).trimmed() + QLatin1Char('\n');
}

QString ConfigHistory::fileAt(const QString &commit, const QString &relativePath, QString *error) const {
    QMutexLocker locker(&historyMutex());
    if (error) error->clear();
    if (!trackedPaths().contains(relativePath)) {
        if (error) *error = QStringLiteral("Not a tracked configuration file.");
        return QString();
    }
    if (!commitExists(commit)) {
        if (error) *error = QStringLiteral("That configuration version no longer exists.");
        return QString();
    }
    QByteArray out;
    QString err;
    const int code = runGit({QStringLiteral("show"), commit + QLatin1Char(':') + relativePath}, &out, &err);
    if (code != 0) {
        if (error) *error = err.isEmpty() ? QStringLiteral("File not present in that version.") : err;
        return QString();
    }
    return QString::fromUtf8(out);
}

QList<ConfigHistory::Snapshot> ConfigHistory::fallbackSnapshotsLocked() const {
    QList<Snapshot> list;
    const QDir root(snapshotsDir());
    const QFileInfoList dirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
    for (const QFileInfo &fi : dirs) {
        Snapshot s;
        s.path = fi.absoluteFilePath();
        const QDateTime fromName = QDateTime::fromString(fi.fileName().left(15), QStringLiteral("yyyyMMdd-HHmmss"));
        s.when = fromName.isValid() ? fromName : fi.lastModified();
        QFile msg(QDir(s.path).filePath(QStringLiteral("message.txt")));
        if (msg.open(QIODevice::ReadOnly)) s.message = QString::fromUtf8(msg.readAll()).trimmed();
        for (const QString &rel : trackedPaths()) {
            if (QFileInfo::exists(QDir(s.path).filePath(rel))) s.files << rel;
        }
        list << s;
    }
    return list;
}

QList<ConfigHistory::Snapshot> ConfigHistory::fallbackSnapshots() const {
    QMutexLocker locker(&historyMutex());
    return fallbackSnapshotsLocked();
}

// ─── Restore ──────────────────────────────────────────────────────────────

bool ConfigHistory::restore(const QString &commit, QString *error) {
    QMutexLocker locker(&historyMutex());
    if (error) error->clear();
    QString gitExe;
    if (!gitAvailable(&gitExe)) {
        if (error) *error = QStringLiteral("git is not available on PATH, so versions can't be restored.");
        return false;
    }
    if (!hasRepo()) {
        if (error) *error = QStringLiteral("No configuration history repository exists yet.");
        return false;
    }
    QString validErr;
    if (!repoValid(&validErr)) {
        if (error) *error = QStringLiteral("The configuration history repository is damaged: %1").arg(validErr);
        return false;
    }
    if (!commitExists(commit)) {
        if (error) *error = QStringLiteral("That configuration version no longer exists.");
        return false;
    }
    QByteArray nameOut;
    QString err;
    if (runGit({QStringLiteral("show"), QStringLiteral("--name-only"), QStringLiteral("--format="), commit},
               &nameOut, &err) != 0) {
        if (error) *error = err.isEmpty() ? QStringLiteral("Couldn't read that configuration version.") : err;
        return false;
    }
    QStringList files;
    for (const QString &line : QString::fromUtf8(nameOut).split(QLatin1Char('\n'))) {
        const QString f = line.trimmed();
        if (!f.isEmpty()) files << f;
    }
    QStringList restorable;
    for (const QString &rel : trackedPaths()) {
        if (files.contains(rel)) restorable << rel;
    }
    if (restorable.isEmpty()) {
        if (error) *error = QStringLiteral("That version doesn't contain any tracked configuration file.");
        return false;
    }
    // Read every historical byte before changing anything on disk.
    QList<QPair<QString, QByteArray>> contents;
    for (const QString &rel : restorable) {
        QByteArray out;
        QString showErr;
        const int code = runGit({QStringLiteral("show"), commit + QLatin1Char(':') + rel}, &out, &showErr);
        if (code != 0) {
            if (error) *error = QStringLiteral("Couldn't read %1 from that version: %2").arg(rel, showErr);
            return false;
        }
        const QString dest = (rel == QLatin1String("hermes/config.yaml")) ? hermesConfigPath() : consiglioSettingsPath();
        contents.append({dest, out});
    }
    // Snapshot current state first so the restore can itself be undone.
    QByteArray shortOut;
    QString shortErr;
    QString shortId = commit;
    if (runGit({QStringLiteral("rev-parse"), QStringLiteral("--short"), commit}, &shortOut, &shortErr) == 0)
        shortId = QString::fromUtf8(shortOut).trimmed();
    const Result pre = snapshotLocked(QStringLiteral("Snapshot before restoring %1").arg(shortId), false);
    if (!pre.ok()) {
        if (error) *error = QStringLiteral("Couldn't snapshot the current configuration before restoring: %1").arg(pre.error);
        return false;
    }
    for (const auto &pair : contents) {
        QString writeErr;
        if (!writeBytes(pair.first, pair.second, &writeErr)) {
            if (error) *error = QStringLiteral("Restore failed: %1").arg(writeErr);
            emit notice(QStringLiteral("Config restore failed: %1").arg(writeErr), true);
            return false;
        }
    }
    // Reload only what QSettings can safely re-read; UI applies on restart.
    QSettings().sync();
    QByteArray msgOut;
    QString msgErr;
    QString subject = shortId;
    if (runGit({QStringLiteral("show"), QStringLiteral("-s"), QStringLiteral("--format=%s"), commit}, &msgOut, &msgErr) == 0) {
        const QString s = QString::fromUtf8(msgOut).trimmed();
        if (!s.isEmpty()) subject = shortId + QStringLiteral(" (") + s + QLatin1Char(')');
    }
    const Result post = snapshotLocked(QStringLiteral("Restored configuration to %1").arg(subject), false);
    if (!post.ok()) {
        const QString warning = QStringLiteral("Configuration files were restored, but the restore couldn't be recorded in history: %1")
                                    .arg(post.error);
        if (error) *error = warning;
        emit notice(QStringLiteral("Config restore warning: %1").arg(warning), true);
        return true;
    }
    if (!post.warning.isEmpty()) {
        if (error) *error = post.warning;
    }
    return true;
}

void ConfigHistory::setRestoreConfirmHandler(RestoreConfirmHandler handler) {
    restoreHandler() = std::move(handler);
}

ConfigHistory::RestoreConfirmHandler ConfigHistory::restoreConfirmHandler() {
    return restoreHandler();
}

QString ConfigHistory::describeResult(const Result &r) {
    switch (r.outcome) {
    case Outcome::Committed:
        return QStringLiteral("%1: %2").arg(r.commitId.isEmpty() ? QStringLiteral("commit") : r.commitId, r.message);
    case Outcome::Unchanged:
        return r.warning.isEmpty() ? QStringLiteral("No configuration changes to snapshot.") : r.warning;
    case Outcome::Fallback:
        return r.warning;
    case Outcome::Failed:
        return r.error;
    }
    return QString();
}
