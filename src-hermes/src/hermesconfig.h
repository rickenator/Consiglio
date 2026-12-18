#pragma once

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QString>
#include <functional>

class QWidget;

// Every change Consiglio makes to Hermes's own config goes through here, and
// nowhere else:
//   1. read the current values (`hermes config get`),
//   2. show exactly what will change — key, old value, new value — and wait
//      for an explicit confirm (Cancel writes nothing),
//   3. copy config.yaml to config.yaml.consiglio-bak-YYYYMMDD-HHMMSS,
//   4. write with `hermes config set` (Hermes owns the file; we never edit it).
// Backups can be listed and restored (byte-identical), again behind a confirm,
// and the file being replaced is itself backed up first.
//
// Hermes's self-update (`hermes update`, its checkout and venv) is never
// touched by any of this.
namespace HermesConfig {

struct Change {
    QString key;
    QString oldValue;
    bool wasSet = false;
    QString newValue;
    bool changes() const { return !wasSet || oldValue != newValue; }
};

struct Backup {
    QString path;
    QDateTime when;
    qint64 size = 0;
};

// Hermes's config file for the HERMES_HOME Consiglio launches Hermes with.
QString hermesHome();
QString configPath();

// The backup file name for `when` (config.yaml.consiglio-bak-YYYYMMDD-HHMMSS).
QString backupName(const QDateTime &when);
// Copy config.yaml to a new timestamped backup beside it. Returns the backup
// path; "" with no error when there is no config.yaml to back up yet.
QString backupNow(QString *error);
// Back up everything an update or upgrade could replace in ~/.hermes:
// config.yaml and .env (when present), under consiglio-backups with one
// timestamp. `backedUp` receives the file names actually copied. Returns the
// config backup path (or "" if only .env existed); sets `error` on failure.
QString backupForUpdate(QStringList *backedUp, QString *error);
// <HERMES_HOME>/consiglio-backups: Consiglio's own copies, never pruned.
QString backupsDir();
// Newest first.
QList<Backup> backups();
// Restore `backupPath` over config.yaml byte for byte. The current file is
// backed up first (`*safetyBackup`).
bool restore(const QString &backupPath, QString *safetyBackup, QString *error);

// Plain-text summary of a change list ("model.default: (not set) → qwen").
QString describe(const QList<Change> &changes);

// Extra wording for a specific kind of apply (e.g. the Hermes default model
// change, which has an explicit Session vs Hermes-default scope consequence).
struct ConfirmDetails {
    QString title;       // defaults to "Change Hermes settings?"
    QString intro;       // defaults to the generic explanation
    QString appliesTo;   // e.g. "Applies to: Hermes default for new sessions. Current session: …"
};

// Confirm hook (tests replace it). Default: ConfirmChangesDialog.
using ConfirmHandler = std::function<bool(QWidget *parent, const QList<Change> &changes, const QString &configPath)>;
void setConfirmHandler(ConfirmHandler handler);   // empty = the default dialog
bool confirm(QWidget *parent, const QList<Change> &changes, const QString &configPath,
             const ConfirmDetails &details = {});

using RestoreConfirmHandler = std::function<bool(QWidget *parent, const Backup &backup, const QString &configPath)>;
void setRestoreConfirmHandler(RestoreConfirmHandler handler);
bool confirmRestore(QWidget *parent, const Backup &backup, const QString &configPath);

// Hermes's own interactive wizards (`hermes setup`, `hermes model`) edit
// config.yaml themselves, so the exact keys can't be shown in advance. Before
// one opens: confirm, naming the command and the file, and back the file up.
// Returns false (nothing launched) on cancel or a failed backup.
using ExternalEditConfirmHandler = std::function<bool(QWidget *parent, const QString &command, const QString &configPath)>;
void setExternalEditConfirmHandler(ExternalEditConfirmHandler handler);
bool prepareExternalEdit(QWidget *parent, const QString &command, QString *backupPath, QString *error);

enum class Outcome { Applied, Unchanged, Cancelled, Failed };
struct Result {
    Outcome outcome = Outcome::Failed;
    QList<Change> changes;     // the ones that were (or would have been) written
    QString backupPath;
    QString commitId;          // config-history commit (short hash) when made
    QString historyWarning;    // fallback/damage warning to surface to the user
    QString error;
};

// The async UI path: read → confirm → back up → write. `done` runs on the
// GUI thread once. `context` going away cancels quietly.
void apply(const QList<QPair<QString, QString>> &wanted, QWidget *parent,
           std::function<void(const Result &)> done, const ConfirmDetails &details = {});

// Read current values for `keys` (in parallel). `done(values, error)`;
// each Change has key/oldValue/wasSet filled.
void read(const QStringList &keys, QObject *context,
          std::function<void(const QList<Change> &, const QString &error)> done);

// Synchronous variants for the headless helpers. `confirmFn` gets the
// change list and decides.
QList<Change> readSync(const QList<QPair<QString, QString>> &wanted, QString *error);
Result applySync(const QList<QPair<QString, QString>> &wanted,
                 const std::function<bool(const QList<Change> &)> &confirmFn);

} // namespace HermesConfig
