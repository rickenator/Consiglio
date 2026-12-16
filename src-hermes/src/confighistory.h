#pragma once

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>

class QWidget;

// Versioned configuration backups.
//
// A dedicated local git repository under Consiglio's state folder (never inside
// ~/.hermes or Hermes's own checkout) records snapshots of:
//   - Hermes's config file (config.yaml)
//   - Consiglio's own settings file (Consiglio.ini / QSettings)
// Secret and runtime material (.env, auth.json, sessions, state.db, caches,
// logs, skills, Consiglio's rolling backups) is never copied into the repo;
// excludedPaths()/excludedLabels() list it for the UI, and the repo's own
// .gitignore repeats it.
//
// Every write path prepares a backup first: ensureInitialized()/prepareWrite()
// (called at startup and before each change) make sure the current bytes are
// stored in a commit or a timestamped fallback snapshot before any
// modification. Git is the primary backend: if the git binary is missing, or a
// git command fails, a timestamped snapshot directory under
// <repoDir>/snapshots is written instead and a visible warning is emitted. If
// even that fails, the caller must abort the config write.
//
// All mutating operations are serialized by an internal recursive mutex, so
// rapid concurrent writes queue cleanly instead of racing on the git index.
class ConfigHistory : public QObject {
    Q_OBJECT
public:
    enum class Outcome { Committed, Unchanged, Fallback, Failed };

    struct Result {
        Outcome outcome = Outcome::Failed;
        QString commitId;       // short hash when a git commit was made
        QString fullCommitId;
        QString message;
        QString warning;        // visible warning (fallback / damaged repo)
        QString error;          // failure reason when outcome == Failed
        QStringList files;      // files changed by the commit
        QString snapshotPath;   // timestamped fallback directory, if used
        bool ok() const { return outcome != Outcome::Failed; }
        bool committed() const { return outcome == Outcome::Committed; }
    };

    struct Commit {
        QString id;             // full hash
        QString shortId;
        QDateTime when;
        QString message;
        QStringList files;
    };

    struct Snapshot {
        QString path;
        QDateTime when;
        QString message;
        QStringList files;
    };

    static ConfigHistory &instance();

    // Production paths respect --sandbox / XDG / QSettings and HERMES_HOME.
    static QString repoDir();
    static QString hermesConfigPath();
    static QString consiglioSettingsPath();
    // Repo-relative tracked paths and human-readable exclusions.
    static QStringList trackedPaths();
    static QStringList excludedPaths();
    static QStringList excludedLabels();

    // Deterministic path overrides for tests. Empty values restore production
    // derivation for that path (and clearPathOverrides restores all).
    static void setPathOverrides(const QString &hermesHome, const QString &consiglioSettingsFile,
                                 const QString &repoDirectory);
    static void clearPathOverrides();

    bool gitAvailable(QString *executable = nullptr) const;
    bool hasRepo() const;
    bool repoValid(QString *error = nullptr) const;

    // Startup / pre-write initialization. If a configuration exists and is not
    // yet versioned, the repository is created and an initial snapshot is
    // committed (or timestamped fallback written) before anything modifies it.
    Result ensureInitialized();

    // Record the current configuration with a meaningful message. `allowEmpty`
    // lets an operation that lives outside the tracked files (e.g. an ACP
    // session setting in the fake agent) still leave an operation record.
    Result snapshot(const QString &message, bool allowEmpty = false);

    // Ensure the current configuration is safely backed up before a write.
    // Returns ok()==false when no backup could be made (caller must abort).
    Result prepareWrite(const QString &beforeMessage = QString());

    // Convenience for Consiglio settings setters: false + error blocks the
    // QSettings write. settingsChanged() commits the new state with a message.
    bool settingsAboutToChange(QString *error = nullptr);
    Result settingsChanged(const QString &message, bool allowEmpty = false);

    QList<Commit> history(QString *error = nullptr) const;
    QString diff(const QString &commit, QString *error = nullptr) const;
    QString fileAt(const QString &commit, const QString &relativePath, QString *error = nullptr) const;
    bool commitExists(const QString &commit) const;
    QList<Snapshot> fallbackSnapshots() const;

    // Restore all tracked files present in `commit` back to the real paths,
    // byte for byte. Snapshots the current state first (so the restore itself
    // can be undone) and records a new commit afterwards. Validates the commit
    // and aborts safely on any error.
    bool restore(const QString &commit, QString *error = nullptr);

    // Confirmation hook used by the Settings UI (tests replace it).
    using RestoreConfirmHandler = std::function<bool(QWidget *parent, const Commit &commit)>;
    static void setRestoreConfirmHandler(RestoreConfirmHandler handler);
    static RestoreConfirmHandler restoreConfirmHandler();

    // Startup notice queued by ensureInitialized() for the main window banner.
    QString takeStartupNotice();
    QString startupNotice() const { return m_startupNotice; }

    // "abc1234: message" style summary for notices.
    static QString describeResult(const Result &r);

signals:
    // Every configuration operation emits a visible notice; warning=true marks
    // fallback/damage/failure notices.
    void notice(const QString &text, bool warning);
    void changed();

private:
    ConfigHistory();
    struct TrackedFile { QString rel; QString abs; };
    QList<TrackedFile> presentSources() const;

    int runGit(const QStringList &args, QByteArray *out, QString *err, int timeoutMs = 30000) const;
    bool hasHead() const;
    bool initRepo(QString *error);
    bool syncWorktree(QString *error);
    Result snapshotLocked(const QString &message, bool allowEmpty);
    Result fallbackLocked(const QString &message, const QString &reason, bool forceEvenIfSame = true);
    Result ensureInitializedLocked();
    Result prepareWriteLocked(const QString &beforeMessage);
    void writeRepoGitignore(QString *error);
    QString repoPath(const QString &rel) const;
    QString repoPathForSource(const QString &rel) const;
    QString snapshotsDir() const;
    bool latestFallbackMatchesSources(QString *path = nullptr) const;
    QList<Snapshot> fallbackSnapshotsLocked() const;

    QString m_startupNotice;
};
