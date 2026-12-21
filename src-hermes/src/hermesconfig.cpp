#include "hermesconfig.h"

#include "confighistory.h"
#include "hermescli.h"
#include "hermessetup.h"
#include "uiutil.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QApplication>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSharedPointer>
#include <QTableWidget>
#include <QVBoxLayout>

namespace HermesConfig {

namespace {

ConfirmHandler &confirmHandler() {
    static ConfirmHandler h;
    return h;
}
ExternalEditConfirmHandler &externalHandler() {
    static ExternalEditConfirmHandler h;
    return h;
}
RestoreConfirmHandler &restoreHandler() {
    static RestoreConfirmHandler h;
    return h;
}

const char kBackupTag[] = ".consiglio-bak-";

// `hermes config get KEY` output → (set, value).
QPair<bool, QString> parseGet(int code, const QString &out) {
    const QString text = HermesCli::stripAnsi(out).trimmed();
    if (code != 0 || text.startsWith(QLatin1String("Config key not set"))) return {false, QString()};
    return {true, text};
}

QString shown(const Change &c, bool old) {
    if (old && !c.wasSet) return QObject::tr("(not set)");
    const QString v = old ? c.oldValue : c.newValue;
    if (v.isEmpty()) return QObject::tr("(empty)");
    return ui::maskSecrets(v);
}

bool runSync(const QStringList &args, QString *out, int *code, int timeoutMs = 30000) {
    QProcess p;
    p.setProcessEnvironment(HermesSetup::processEnvironment());
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(HermesCli::executable(), args);
    if (!p.waitForStarted(10000)) {
        if (out) *out = p.errorString();
        if (code) *code = -1;
        return false;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(2000);
        if (out) *out = QObject::tr("timed out");
        if (code) *code = -1;
        return false;
    }
    if (out) *out = QString::fromUtf8(p.readAll());
    if (code) *code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    return true;
}

class ConfirmChangesDialog : public QDialog {
public:
    ConfirmChangesDialog(const QList<Change> &changes, const QString &path, const ConfirmDetails &details,
                         QWidget *parent) : QDialog(parent) {
        setObjectName(QStringLiteral("confirmConfigChanges"));
        setWindowTitle(details.title.isEmpty() ? tr("Change Hermes settings?") : details.title);
        auto *l = new QVBoxLayout(this);
        auto *intro = new QLabel(details.intro.isEmpty()
            ? tr("Consiglio will change these settings in Hermes's config file. "
                 "Nothing is written until you click Apply.")
            : details.intro, this);
        intro->setObjectName(QStringLiteral("configChangesIntro"));
        intro->setWordWrap(true);
        l->addWidget(intro);
        if (!details.appliesTo.isEmpty()) {
            auto *applies = new QLabel(details.appliesTo, this);
            applies->setObjectName(QStringLiteral("configChangesAppliesTo"));
            applies->setProperty("role", "muted");
            applies->setWordWrap(true);
            applies->setTextInteractionFlags(Qt::TextSelectableByMouse);
            l->addWidget(applies);
        }
        auto *table = new QTableWidget(changes.size(), 3, this);
        table->setObjectName(QStringLiteral("configChangesTable"));
        table->setHorizontalHeaderLabels({tr("Setting"), tr("Current value"), tr("New value")});
        table->verticalHeader()->hide();
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionMode(QAbstractItemView::NoSelection);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setStretchLastSection(true);
        for (int i = 0; i < changes.size(); ++i) {
            table->setItem(i, 0, new QTableWidgetItem(changes[i].key));
            table->setItem(i, 1, new QTableWidgetItem(shown(changes[i], true)));
            table->setItem(i, 2, new QTableWidgetItem(shown(changes[i], false)));
        }
        table->setMinimumHeight(table->horizontalHeader()->sizeHint().height()
                                + table->verticalHeader()->defaultSectionSize() * (changes.size() + 1));
        l->addWidget(table);
        const bool exists = QFileInfo::exists(path);
        auto *where = new QLabel(exists
            ? tr("File: %1\nA copy is saved first as %2, and every change is also committed to the "
                 "Config Versions history in Settings.")
                  .arg(path, QFileInfo(path).fileName() + QLatin1String(kBackupTag)
                                + QStringLiteral("YYYYMMDD-HHMMSS"))
            : tr("File: %1 (doesn't exist yet; Hermes will create it). Every change is also tracked "
                 "in the Config Versions history in Settings.").arg(path), this);
        where->setObjectName(QStringLiteral("configChangesWhere"));
        where->setWordWrap(true);
        where->setProperty("role", "faint");
        where->setTextInteractionFlags(Qt::TextSelectableByMouse);
        l->addWidget(where);
        auto *box = new QDialogButtonBox(this);
        auto *cancel = box->addButton(QDialogButtonBox::Cancel);
        auto *ok = box->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
        ok->setObjectName(QStringLiteral("confirmApply"));
        ok->setAutoDefault(false);
        cancel->setDefault(true);
        connect(box, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
        l->addWidget(box);
        resize(560, sizeHint().height());
    }
};

} // namespace

QString hermesHome() {
    const QProcessEnvironment env = HermesSetup::processEnvironment();
    const QString h = env.value(QStringLiteral("HERMES_HOME"));
    if (!h.isEmpty()) return QDir::cleanPath(h);
    return QDir(QDir::homePath()).filePath(QStringLiteral(".hermes"));
}

QString configPath() { return QDir(hermesHome()).filePath(QStringLiteral("config.yaml")); }

QString backupName(const QDateTime &when) {
    return QStringLiteral("config.yaml") + QLatin1String(kBackupTag) + when.toString(QStringLiteral("yyyyMMdd-HHmmss"));
}

QString backupsDir() { return QDir(hermesHome()).filePath(QStringLiteral("consiglio-backups")); }

bool copyFile(const QString &src, const QString &dst, QString *error) {
    QFile in(src);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error) *error = QObject::tr("Couldn't read %1: %2").arg(src, in.errorString());
        return false;
    }
    const QByteArray bytes = in.readAll();
    QFile out(dst);
    if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly) || out.write(bytes) != bytes.size() || !out.flush()) {
        if (error) *error = QObject::tr("Couldn't write the backup %1: %2").arg(dst, out.errorString());
        out.remove();
        return false;
    }
    out.close();
    out.setPermissions(in.permissions());
    return true;
}

QString backupNow(QString *error) {
    const QString src = configPath();
    if (!QFileInfo::exists(src)) return QString();
    // Consiglio's own folder, apart from config.yaml and from Hermes's own
    // rolling copies (<home>/backups/config, which keep only a few). Nothing
    // here is ever deleted by Consiglio, so the first copy — the config as it
    // was before Consiglio changed anything — stays for good.
    if (!QDir().mkpath(backupsDir())) {
        if (error) *error = QObject::tr("Couldn't create the backups folder %1").arg(backupsDir());
        return QString();
    }
    const QDir dir(backupsDir());
    const QString base = backupName(QDateTime::currentDateTime());
    QString name = base;
    for (int n = 2; dir.exists(name); ++n) name = base + QLatin1Char('-') + QString::number(n);
    const QString dst = dir.filePath(name);
    if (!copyFile(src, dst, error)) return QString();
    // .env travels with it (Hermes's own wizards may rewrite it).
    const QString env = QDir(hermesHome()).filePath(QStringLiteral(".env"));
    if (QFileInfo::exists(env) && !copyFile(env, QDir(backupsDir()).filePath(QStringLiteral(".env") + name.mid(QStringLiteral("config.yaml").size())), error)) {
        QFile::remove(dst);
        return QString();
    }
    return dst;
}

QString backupForUpdate(QStringList *backedUp, QString *error) {
    if (backedUp) backedUp->clear();
    const QString home = hermesHome();
    const QString cfg = QDir(home).filePath(QStringLiteral("config.yaml"));
    const QString env = QDir(home).filePath(QStringLiteral(".env"));
    const bool hasCfg = QFileInfo::exists(cfg);
    const bool hasEnv = QFileInfo::exists(env);
    if (!hasCfg && !hasEnv) return QString();
    if (!QDir().mkpath(backupsDir())) {
        if (error) *error = QObject::tr("Couldn't create the backups folder %1").arg(backupsDir());
        return QString();
    }
    const QDir dir(backupsDir());
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString base = QLatin1String(kBackupTag) + stamp;
    QString tag = base;
    for (int n = 2; dir.exists(QStringLiteral("config.yaml") + tag)
                    || dir.exists(QStringLiteral(".env") + tag); ++n)
        tag = base + QLatin1Char('-') + QString::number(n);
    QString cfgBackup;
    if (hasCfg) {
        cfgBackup = dir.filePath(QStringLiteral("config.yaml") + tag);
        if (!copyFile(cfg, cfgBackup, error)) return QString();
        if (backedUp) *backedUp << QStringLiteral("config.yaml");
    }
    if (hasEnv) {
        const QString envBackup = dir.filePath(QStringLiteral(".env") + tag);
        if (!copyFile(env, envBackup, error)) {
            if (!cfgBackup.isEmpty()) QFile::remove(cfgBackup);
            return QString();
        }
        if (backedUp) *backedUp << QStringLiteral(".env");
    }
    return cfgBackup;
}

QList<Backup> backups() {
    QList<Backup> list;
    static const QRegularExpression re(QStringLiteral("^config\\.yaml\\.consiglio-bak-(\\d{8}-\\d{6})(?:-\\d+)?$"));
    // Consiglio's backups folder, plus copies earlier builds left beside config.yaml.
    QList<QFileInfo> files = QDir(backupsDir()).entryInfoList({QStringLiteral("config.yaml.consiglio-bak-*")}, QDir::Files);
    files += QFileInfo(configPath()).dir().entryInfoList({QStringLiteral("config.yaml.consiglio-bak-*")}, QDir::Files);
    for (const QFileInfo &fi : files) {
        const auto m = re.match(fi.fileName());
        if (!m.hasMatch()) continue;
        Backup b;
        b.path = fi.absoluteFilePath();
        b.when = QDateTime::fromString(m.captured(1), QStringLiteral("yyyyMMdd-HHmmss"));
        b.size = fi.size();
        list << b;
    }
    std::sort(list.begin(), list.end(), [](const Backup &a, const Backup &b) {
        return a.when != b.when ? a.when > b.when : a.path > b.path;
    });
    return list;
}

bool restore(const QString &backupPath, QString *safetyBackup, QString *error) {
    bool known = false;
    for (const Backup &b : backups())
        if (QFileInfo(b.path).absoluteFilePath() == QFileInfo(backupPath).absoluteFilePath()) known = true;
    if (!known) {
        if (error) *error = QObject::tr("%1 isn't one of Consiglio's config backups.").arg(backupPath);
        return false;
    }
    QFile in(backupPath);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error) *error = QObject::tr("Couldn't read %1: %2").arg(backupPath, in.errorString());
        return false;
    }
    const QByteArray bytes = in.readAll();
    QString err;
    const QString safety = backupNow(&err);
    if (!err.isEmpty()) {
        if (error) *error = err;
        return false;
    }
    if (safetyBackup) *safetyBackup = safety;
    const ConfigHistory::Result prep =
        ConfigHistory::instance().prepareWrite(QStringLiteral("Snapshot before restoring Hermes config backup"));
    if (!prep.ok()) {
        if (error) *error = prep.error;
        return false;
    }
    QSaveFile out(configPath());
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
        if (error) *error = QObject::tr("Couldn't write %1: %2").arg(configPath(), out.errorString());
        return false;
    }
    const QFileInfo bi(backupPath);
    const QString envBackup = bi.dir().filePath(QStringLiteral(".env") + bi.fileName().mid(QStringLiteral("config.yaml").size()));
    if (QFileInfo::exists(envBackup)) {
        QFile ein(envBackup);
        const QString env = QDir(hermesHome()).filePath(QStringLiteral(".env"));
        QSaveFile eout(env);
        if (!ein.open(QIODevice::ReadOnly) || !eout.open(QIODevice::WriteOnly)) {
            if (error) *error = QObject::tr("config.yaml was restored, but %1 couldn't be.").arg(env);
            return false;
        }
        eout.write(ein.readAll());
        if (!eout.commit()) {
            if (error) *error = QObject::tr("config.yaml was restored, but %1 couldn't be.").arg(env);
            return false;
        }
    }
    ConfigHistory::instance().snapshot(
        QStringLiteral("Restored Hermes config from backup %1").arg(QFileInfo(backupPath).fileName()));
    return true;
}

QString describe(const QList<Change> &changes) {
    QStringList lines;
    for (const Change &c : changes)
        lines << QStringLiteral("%1: %2 → %3").arg(c.key, shown(c, true), shown(c, false));
    return lines.join(QLatin1Char('\n'));
}

namespace {
QString historyMessage(const QList<Change> &changes) {
    QStringList parts;
    for (const Change &c : changes) {
        const QString oldV = c.wasSet ? (c.oldValue.isEmpty() ? QStringLiteral("(empty)") : ui::maskSecrets(c.oldValue))
                                      : QStringLiteral("(not set)");
        const QString newV = c.newValue.isEmpty() ? QStringLiteral("(empty)") : ui::maskSecrets(c.newValue);
        parts << QStringLiteral("%1: %2 -> %3").arg(c.key, oldV, newV);
    }
    return parts.join(QStringLiteral("; "));
}
} // namespace

void setConfirmHandler(ConfirmHandler handler) { confirmHandler() = std::move(handler); }

bool confirm(QWidget *parent, const QList<Change> &changes, const QString &path,
             const ConfirmDetails &details) {
    if (confirmHandler()) return confirmHandler()(parent, changes, path);
    ConfirmChangesDialog dlg(changes, path, details, parent);
    return dlg.exec() == QDialog::Accepted;
}

void setRestoreConfirmHandler(RestoreConfirmHandler handler) { restoreHandler() = std::move(handler); }

bool confirmRestore(QWidget *parent, const Backup &backup, const QString &path) {
    if (restoreHandler()) return restoreHandler()(parent, backup, path);
    QMessageBox box(QMessageBox::Question, QObject::tr("Restore this backup?"),
                    QObject::tr("Replace Hermes's config file with the backup from %1?\n\n"
                                "Backup: %2\nReplaces: %3\n\nThe current file is backed up first, so this can "
                                "be undone too. New sessions use the restored settings.")
                        .arg(QLocale().toString(backup.when, QLocale::LongFormat), backup.path, path),
                    QMessageBox::Cancel, parent);
    auto *ok = box.addButton(QObject::tr("Restore"), QMessageBox::AcceptRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.setTextInteractionFlags(Qt::TextSelectableByMouse);
    box.exec();
    return box.clickedButton() == ok;
}

void setExternalEditConfirmHandler(ExternalEditConfirmHandler handler) { externalHandler() = std::move(handler); }

bool prepareExternalEdit(QWidget *parent, const QString &command, QString *backupPath, QString *error) {
    const QString path = configPath();
    bool ok = false;
    if (externalHandler()) {
        ok = externalHandler()(parent, command, path);
    } else {
        QMessageBox box(QMessageBox::Question, QObject::tr("Open Hermes's setup?"),
                        QObject::tr("“%1” opens in a terminal. It is Hermes's own wizard: the settings you choose "
                                    "there are written to its config file by Hermes, so Consiglio can't list them in "
                                    "advance.\n\nFile: %2\n\nConsiglio saves a copy first; you can roll back from "
                                    "Settings › Configuration › Backups.").arg(command, path),
                        QMessageBox::Cancel, parent);
        auto *go = box.addButton(QObject::tr("Back Up and Open"), QMessageBox::AcceptRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.setTextInteractionFlags(Qt::TextSelectableByMouse);
        box.exec();
        ok = box.clickedButton() == go;
    }
    if (!ok) return false;
    QString err;
    const QString b = backupNow(&err);
    if (!err.isEmpty()) {
        if (error) *error = err;
        return false;
    }
    const ConfigHistory::Result prep = ConfigHistory::instance().prepareWrite(
        QStringLiteral("Snapshot before external edit: %1").arg(command));
    if (!prep.ok()) {
        if (error) *error = prep.error;
        return false;
    }
    if (backupPath) *backupPath = b;
    return true;
}

QList<Change> readSync(const QList<QPair<QString, QString>> &wanted, QString *error) {
    QList<Change> out;
    for (const auto &w : wanted) {
        QString text;
        int code = -1;
        if (!runSync({QStringLiteral("config"), QStringLiteral("get"), w.first}, &text, &code)) {
            if (error) *error = QObject::tr("Couldn't read %1: %2").arg(w.first, text);
            return {};
        }
        Change c;
        c.key = w.first;
        c.newValue = w.second;
        const auto got = parseGet(code, text);
        c.wasSet = got.first;
        c.oldValue = got.second;
        out << c;
    }
    return out;
}

Result applySync(const QList<QPair<QString, QString>> &wanted,
                 const std::function<bool(const QList<Change> &)> &confirmFn) {
    Result r;
    QString err;
    const QList<Change> all = readSync(wanted, &err);
    if (!err.isEmpty()) {
        r.error = err;
        return r;
    }
    for (const Change &c : all) if (c.changes()) r.changes << c;
    if (r.changes.isEmpty()) {
        r.outcome = Outcome::Unchanged;
        return r;
    }
    if (!confirmFn || !confirmFn(r.changes)) {
        r.outcome = Outcome::Cancelled;
        return r;
    }
    r.backupPath = backupNow(&err);
    if (!err.isEmpty()) {
        r.error = err;
        return r;
    }
    const ConfigHistory::Result prep =
        ConfigHistory::instance().prepareWrite(QStringLiteral("Snapshot before Hermes config change"));
    if (!prep.ok()) {
        r.error = QObject::tr("Couldn't back up the configuration before changing it, so nothing was "
                              "changed: %1").arg(prep.error);
        return r;
    }
    for (const Change &c : r.changes) {
        QString text;
        int code = -1;
        runSync({QStringLiteral("config"), QStringLiteral("set"), c.key, c.newValue}, &text, &code, 60000);
        if (code != 0) {
            r.error = QObject::tr("hermes config set %1 failed: %2").arg(c.key, text.trimmed().right(300));
            return r;
        }
    }
    const ConfigHistory::Result snap = ConfigHistory::instance().snapshot(historyMessage(r.changes));
    r.commitId = snap.commitId;
    r.historyWarning = !snap.warning.isEmpty() ? snap.warning : snap.error;
    r.outcome = Outcome::Applied;
    return r;
}

void read(const QStringList &keys, QObject *context,
          std::function<void(const QList<Change> &, const QString &)> done) {
    struct State { QList<Change> all; int pending = 0; QString error; };
    auto st = QSharedPointer<State>::create();
    for (const QString &k : keys) {
        Change c;
        c.key = k;
        st->all << c;
    }
    st->pending = keys.size();
    if (keys.isEmpty()) {
        done({}, QString());
        return;
    }
    for (int i = 0; i < keys.size(); ++i) {
        HermesCli::run({QStringLiteral("config"), QStringLiteral("get"), keys[i]}, context,
            [st, i, done](int code, const QString &out) {
                if (code == -1 && st->error.isEmpty())
                    st->error = QObject::tr("Couldn't run hermes to read %1: %2").arg(st->all[i].key, out.trimmed());
                const auto got = parseGet(code, out);
                st->all[i].wasSet = got.first;
                st->all[i].oldValue = got.second;
                if (--st->pending == 0) done(st->all, st->error);
            }, 30000);
    }
}

void apply(const QList<QPair<QString, QString>> &wanted, QWidget *parent,
           std::function<void(const Result &)> done, const ConfirmDetails &details) {
    QPointer<QWidget> guard(parent);
    QObject *context = parent ? static_cast<QObject *>(parent) : qApp;
    if (wanted.isEmpty()) {
        Result r;
        r.outcome = Outcome::Unchanged;
        done(r);
        return;
    }
    QStringList keys;
    QHash<QString, QString> target;
    for (const auto &w : wanted) {
        keys << w.first;
        target.insert(w.first, w.second);
    }
    auto result = QSharedPointer<Result>::create();
    auto next = QSharedPointer<int>::create(0);

    // Step 4: sequential writes.
    auto writeNext = QSharedPointer<std::function<void()>>::create();
    QWeakPointer<std::function<void()>> weakNext = writeNext;
    *writeNext = [result, next, context, done, weakNext]() {
        auto writeNext = weakNext.toStrongRef();   // held by the running callback
        if (*next >= result->changes.size()) {
            const ConfigHistory::Result snap = ConfigHistory::instance().snapshot(
                historyMessage(result->changes));
            result->commitId = snap.commitId;
            result->historyWarning = !snap.warning.isEmpty() ? snap.warning : snap.error;
            result->outcome = Outcome::Applied;
            done(*result);
            return;
        }
        const Change c = result->changes.at(*next);
        HermesCli::run({QStringLiteral("config"), QStringLiteral("set"), c.key, c.newValue}, context,
            [result, next, c, done, writeNext](int code, const QString &out) {
                if (code != 0) {
                    result->outcome = Outcome::Failed;
                    result->error = QObject::tr("hermes config set %1 failed: %2").arg(c.key, out.trimmed().right(300));
                    done(*result);
                    return;
                }
                ++*next;
                (*writeNext)();
            }, 60000);
    };

    // Steps 1–3: read, confirm, back up.
    read(keys, context, [=](const QList<Change> &current, const QString &error) {
        if (parent && !guard) return;
        if (!error.isEmpty()) {
            result->error = error;
            done(*result);
            return;
        }
        for (Change c : current) {
            c.newValue = target.value(c.key);
            if (c.changes()) result->changes << c;
        }
        if (result->changes.isEmpty()) {
            result->outcome = Outcome::Unchanged;
            done(*result);
            return;
        }
        if (!confirm(guard.data(), result->changes, configPath(), details)) {
            result->outcome = Outcome::Cancelled;
            done(*result);
            return;
        }
        QString err;
        result->backupPath = backupNow(&err);
        if (!err.isEmpty()) {
            result->error = err;
            done(*result);
            return;
        }
        const ConfigHistory::Result prep =
            ConfigHistory::instance().prepareWrite(QStringLiteral("Snapshot before Hermes config change"));
        if (!prep.ok()) {
            result->error = QObject::tr("Couldn't back up the configuration before changing it, so nothing was "
                                        "changed: %1").arg(prep.error);
            done(*result);
            return;
        }
        (*writeNext)();
    });
}

} // namespace HermesConfig
