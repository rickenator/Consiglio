// First-run Hermes detection and consent: an existing Hermes is found,
// shown, and used as-is by default; nothing in it is ever changed without an
// explicit choice.
#include <QCryptographicHash>
#include <QDirIterator>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QCheckBox>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include "hermescli.h"
#include "hermessetup.h"
#include "hermessetupdialog.h"

namespace {
using Snapshot = QMap<QString, QString>;

Snapshot snapshot(const QString &root) {
    Snapshot out;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo fi = it.fileInfo();
        QString sig = fi.isDir() ? QStringLiteral("dir") : QString::number(fi.size());
        sig += QLatin1Char('|') + QString::number(fi.lastModified().toMSecsSinceEpoch());
        if (fi.isFile()) {
            QFile f(path);
            if (f.open(QIODevice::ReadOnly))
                sig += QLatin1Char('|') + QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex();
        }
        out.insert(QDir(root).relativeFilePath(path), sig);
    }
    return out;
}

bool writeFile(const QString &path, const QByteArray &data, bool exec = false) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(data);
    f.close();
    if (exec) f.setPermissions(f.permissions() | QFileDevice::ExeOwner | QFileDevice::ReadOwner);
    return true;
}

// A fake `hermes` that prints a version and nothing else.
QString writeFakeHermes(const QString &dir, const QString &version = QStringLiteral("Hermes Agent v0.23.3")) {
#ifdef Q_OS_WIN
    const QString path = QDir(dir).filePath("hermes.cmd");
    writeFile(path, QStringLiteral("@echo off\r\necho %1\r\n").arg(version).toUtf8(), true);
#else
    const QString path = QDir(dir).filePath("hermes");
    writeFile(path, QStringLiteral("#!/bin/sh\necho '%1'\n").arg(version).toUtf8(), true);
#endif
    return path;
}

bool isWindows() {
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}
} // namespace

class HermesSetupTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_settingsDir;
    QScopedPointer<QTemporaryDir> m_root;
    QString m_home;

    HermesSetup::Environment env() const {
        HermesSetup::Environment e;
        e.home = m_home;
        e.windows = isWindows();
        if (e.windows) e.localAppData = QDir(m_root->path()).filePath("localappdata");
        return e;
    }
    // A realistic existing install: launcher, checkout, config, keys,
    // sessions and skills.
    QString makeExistingInstall() {
        const QString hermesDir = QDir(m_home).filePath(".hermes");
        writeFile(hermesDir + "/config.yaml", "model:\n  default: qwen2.5\n");
        writeFile(hermesDir + "/.env", "OPENROUTER_API_KEY=sk-or-secret\n");
        writeFile(hermesDir + "/state.db", QByteArray(4096, 'x'));
        writeFile(hermesDir + "/skills/one/SKILL.md", "# one\n");
        writeFile(hermesDir + "/skills/two/SKILL.md", "# two\n");
        writeFile(hermesDir + "/hermes-agent/README.md", "checkout\n");
        const QString bin = isWindows() ? QDir(env().localAppData).filePath("hermes/bin")
                                        : QDir(m_home).filePath(".local/bin");
        return writeFakeHermes(bin);
    }
    // A stand-in for the official installer: prints progress and drops a
    // launcher in <home>/.local/bin, like install.sh does.
    // What the terminal wrapper does when the installer ends.
    static void finishTerminal(const HermesSetupDialog &dlg, int code, const QString &hint = QString()) {
        QVERIFY(!dlg.terminalStatusFile().isEmpty());
        if (!hint.isEmpty()) writeFile(dlg.terminalStatusFile() + ".hint", hint.toUtf8() + "\n");
        writeFile(dlg.terminalStatusFile(), QByteArray::number(code) + "\n");
    }
    // A bin dir with only the given tools (symlinks into /bin or /usr/bin).
    QString bareBin(const QStringList &tools) {
        const QString bin = QDir(m_root->path()).filePath("bare-bin");
        QDir().mkpath(bin);
        for (const QString &t : tools) {
            for (const char *dir : {"/usr/bin/", "/bin/"}) {
                const QString src = QString::fromLatin1(dir) + t;
                if (QFileInfo::exists(src)) { QFile::link(src, bin + "/" + t); break; }
            }
        }
        return bin;
    }
    QString fakeInstaller(int exitCode = 0, bool dropLauncher = true, const QString &extra = QString()) {
        const QString path = QDir(m_root->path()).filePath("fake-install.sh");
        QString body = QStringLiteral("#!/bin/sh\necho 'Hermes installer (fake): cloning'\n%1\n").arg(extra);
        if (dropLauncher)
            body += QStringLiteral("mkdir -p '%1/.local/bin'\nprintf '#!/bin/sh\\necho Hermes Agent v0.23.3\\n' > '%1/.local/bin/hermes'\n"
                                   "chmod +x '%1/.local/bin/hermes'\necho 'installed'\n").arg(m_home);
        body += QStringLiteral("exit %1\n").arg(exitCode);
        writeFile(path, body.toUtf8(), true);
        return QStringLiteral("sh '%1'").arg(path);
    }

    QPushButton *button(QDialog &d, const char *name) { return d.findChild<QPushButton *>(name); }
    bool dialogShows(QDialog &d, const QString &needle) {
        for (QLabel *l : d.findChildren<QLabel *>()) if (l->text().contains(needle)) return true;
        return false;
    }

private slots:
    void initTestCase() {
        QVERIFY(m_settingsDir.isValid());
        QCoreApplication::setOrganizationName("AnivizaTest");
        QCoreApplication::setApplicationName("ConsiglioHermesSetupTest");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
    }
    void init() {
        m_root.reset(new QTemporaryDir);
        QVERIFY(m_root->isValid());
        m_home = QDir(m_root->path()).filePath("home");
        QDir().mkpath(m_home);
        QSettings().clear();
    }

    void detectsAnExistingInstall() {
        const QString exe = makeExistingInstall();
        const auto d = HermesSetup::detect(env());
        QCOMPARE(QDir::fromNativeSeparators(d.executable), QDir::fromNativeSeparators(exe));
        QCOMPARE(d.source, QStringLiteral("standard location"));
        QCOMPARE(d.version, QStringLiteral("Hermes Agent v0.23.3"));
        QVERIFY(d.dataExists);
        QVERIFY(d.hasConfig);
        QVERIFY(d.hasKeys);
        QVERIFY(d.hasSessions);
        QCOMPARE(d.sessionsBytes, qint64(4096));
        QCOMPARE(d.skillCount, 2);
        QVERIFY(d.hasCheckout);
    }

    void hermesBinThenPathThenStandardFolders() {
        makeExistingInstall();
        const QString other = writeFakeHermes(QDir(m_root->path()).filePath("other"), "Hermes Agent v9.9.9");
        auto e = env();
        e.hermesBin = other;
        auto d = HermesSetup::detect(e);
        QCOMPARE(d.source, QStringLiteral("HERMES_BIN"));
        QCOMPARE(d.version, QStringLiteral("Hermes Agent v9.9.9"));

        e.hermesBin.clear();
        e.path = QDir::toNativeSeparators(QDir(m_root->path()).filePath("other"));
        d = HermesSetup::detect(e);
        QCOMPARE(d.source, QStringLiteral("PATH"));

        e.path.clear();
        e.hermesBin = QDir(m_root->path()).filePath("missing/hermes");
        d = HermesSetup::detect(e);
        QVERIFY(!d.hermesBinProblem.isEmpty());
        QCOMPARE(d.source, QStringLiteral("standard location"));
    }

    void detectionIsReadOnly() {
        makeExistingInstall();
        const Snapshot before = snapshot(m_root->path());
        HermesSetup::detect(env());
        QCOMPARE(snapshot(m_root->path()), before);
    }

    void existingInstallPromptsAndDefaultsToUseExisting() {
        makeExistingInstall();
        QVERIFY(HermesSetup::needsSetup());
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        QVERIFY(dlg.isOptionAvailable(HermesSetupDialog::Option::UseExisting));
        QVERIFY(dlg.isOptionAvailable(HermesSetupDialog::Option::ChooseExecutable));
        QVERIFY(dlg.isOptionAvailable(HermesSetupDialog::Option::InstallSeparate));
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
        QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::UseExisting);
        QVERIFY(dlg.commandPreview().contains("Nothing is installed"));
        QVERIFY(dialogShows(dlg, "Hermes Agent v0.23.3"));
        QVERIFY(dialogShows(dlg, QDir::toNativeSeparators(QDir(m_home).filePath(".hermes"))));
        QCOMPARE(button(dlg, "setupContinue")->text(), QStringLiteral("Continue"));
    }

    void useExistingChangesNoFiles() {
        makeExistingInstall();
        const Snapshot before = snapshot(m_root->path());
        int launches = 0;
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &, QString *) { ++launches; return true; });
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(dlg.result(), int(QDialog::Accepted));
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::UseExisting);
        QCOMPARE(launches, 0);
        // Nothing pinned: no executable path, no version, no HERMES_HOME.
        QVERIFY(!QSettings().contains("hermes/executable"));
        QCOMPARE(HermesSetup::launchExecutable(), QString());
        QVERIFY(!HermesSetup::processEnvironment(QProcessEnvironment()).contains("HERMES_HOME"));
        QVERIFY(!HermesSetup::needsSetup());
        QCOMPARE(snapshot(m_root->path()), before);
    }

    void nothingFoundOffersInstallAndSkip() {
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        QVERIFY(dlg.isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
        QVERIFY(dlg.isOptionAvailable(HermesSetupDialog::Option::ChooseExecutable));
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::UseExisting));
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::InstallSeparate));
        QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::InstallOfficial);
        QVERIFY(dlg.commandPreview().contains(isWindows() ? "install.ps1" : "install.sh"));
        QTest::mouseClick(button(dlg, "setupSkip"), Qt::LeftButton);
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::Skipped);
        QVERIFY(QDir(m_home).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));
    }

    void officialInstallRunsOnlyWhenChosen() {
        QList<HermesSetup::InstallCommand> launched;
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &c, QString *) { launched << c; return true; });
        QCOMPARE(launched.size(), 0);
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(launched.size(), 1);
        QVERIFY(dlg.installerStarted());
        QCOMPARE(button(dlg, "setupContinue")->text(), QStringLiteral("Check again"));
        QVERIFY(!dlg.isVisible() || dlg.result() != int(QDialog::Accepted));
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::None);
        // A hermes shows up while the installer still runs (it then asks its
        // setup questions): Check again doesn't take it yet.
        makeExistingInstall();
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::None);
        QVERIFY2(dlg.statusText().contains("still running"), qPrintable(dlg.statusText()));
        // The installer finishes (exit 0): the next check picks it up, nothing pinned.
        finishTerminal(dlg, 0);
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::Installed);
        QCOMPARE(HermesSetup::launchExecutable(), QString());
    }

    // ── Never install over an existing Hermes (acceptance) ───────────────

    void existingDataIsNeverInstalledOver() {
        writeFile(QDir(m_home).filePath(".hermes/config.yaml"), "model: x\n");
        const Snapshot before = snapshot(m_root->path());
        int launches = 0;
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &, QString *) { ++launches; return true; });
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::UseExisting));
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::InstallIntoExistingData));
        QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::ChooseExecutable);
        QVERIFY(!button(dlg, "setupContinue")->isEnabled());
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(launches, 0);
        QCOMPARE(snapshot(m_root->path()), before);
    }

    void existingInstallOutsidePathIsDetected() {
        if (isWindows()) QSKIP("POSIX install layout");
        // Only the installer's own launcher, deep in ~/.hermes; nothing on PATH,
        // no ~/.local/bin.
        writeFakeHermes(QDir(m_home).filePath(".hermes/hermes-agent/.hermes/bin"));
        auto d = HermesSetup::detect(env());
        QVERIFY(d.executableFound());
        QVERIFY(d.executable.contains(".hermes/hermes-agent/.hermes/bin"));
        // A HERMES_HOME somewhere else, with only a config, counts too.
        init();
        auto e = env();
        e.hermesHome = QDir(m_root->path()).filePath("elsewhere/hermes-home");
        writeFile(e.hermesHome + "/config.yaml", "model: {}\n");
        d = HermesSetup::detect(e);
        QVERIFY(d.dataExists);
        QCOMPARE(QDir::fromNativeSeparators(d.dataDir), e.hermesHome);
        HermesSetupDialog dlg(e, d);
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
    }

    void hermesAppearingBeforeInstallIsNotOverwritten() {
        // Nothing when the dialog opened; a Hermes turns up before the click.
        int launches = 0, confirms = 0;
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([&](const QString &, const QString &) { ++confirms; return true; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &, QString *) { ++launches; return true; });
        QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::InstallOfficial);
        makeExistingInstall();
        const Snapshot before = snapshot(m_root->path());
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(launches, 0);
        QCOMPARE(confirms, 0);
        QVERIFY2(dlg.statusText().contains("never installs over"), qPrintable(dlg.statusText()));
        QCOMPARE(snapshot(m_root->path()), before);
    }

    void cancelAtConfirmWritesNothing() {
        const QString fake = isWindows() ? QString() : fakeInstaller(0);
        const Snapshot before = snapshot(m_root->path());
        int launches = 0;
        QString shownText;
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([&](const QString &, const QString &text) { shownText = text; return false; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &, QString *) { ++launches; return true; });
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QVERIFY(shownText.contains("hermes-agent.nousresearch.com"));
        // Says what it would create (the platform's data folder).
        const QString dataDir = QDir::toNativeSeparators(HermesSetup::officialInstall(env()).hermesHome);
        QVERIFY2(!dataDir.isEmpty() && shownText.contains(dataDir), qPrintable(shownText));
        QCOMPARE(launches, 0);
        QVERIFY(!dlg.installerStarted());
        QVERIFY(!dlg.installRunning());
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::None);
        QCOMPARE(snapshot(m_root->path()), before);
        // The in-app path is gated the same way.
        if (!isWindows()) {
            HermesSetupDialog dlg2(env(), HermesSetup::detect(env()));
            dlg2.setConfirmHandler([](const QString &, const QString &) { return false; });
            dlg2.setTerminalAvailable(false);
            dlg2.setInAppScriptOverride(fake);
            QTest::mouseClick(button(dlg2, "setupContinue"), Qt::LeftButton);
            QVERIFY(!dlg2.installRunning());
            QTest::qWait(300);
            QCOMPARE(snapshot(m_root->path()), before);
        }
    }

    void installerScriptRefusesAnExistingHermes() {
        if (isWindows()) QSKIP("POSIX scripts");
        // Last line of defence: the script itself exits before downloading.
        makeExistingInstall();
        const Snapshot before = snapshot(m_root->path());
        for (const QString &script : {HermesSetup::officialInstall(env()).inAppScript,
                                      HermesSetup::officialInstall(env()).posixScript}) {
            QProcess p;
            QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
            pe.insert("HOME", m_home);
            pe.remove("HERMES_HOME");
            p.setProcessEnvironment(pe);
            p.setProcessChannelMode(QProcess::MergedChannels);
            p.start("sh", {"-c", script});
            QVERIFY(p.waitForFinished(10000));
            QCOMPARE(p.exitCode(), 3);
            QVERIFY(QString::fromUtf8(p.readAll()).contains("never installs over"));
        }
        QCOMPARE(snapshot(m_root->path()), before);
        // The separate copy refuses a folder that already holds a Hermes.
        const QString root = QDir(m_root->path()).filePath("taken");
        writeFile(root + "/.hermes/config.yaml", "x: 1\n");
        const Snapshot before2 = snapshot(m_root->path());
        QProcess p;
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start("sh", {"-c", HermesSetup::separateInstall(env(), root).inAppScript});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 3);
        QCOMPARE(snapshot(m_root->path()), before2);
    }

    void separateCopyIsIsolated() {
        if (isWindows()) QSKIP("Separate copies are not offered on Windows");
        makeExistingInstall();
        const QString realData = QDir(m_home).filePath(".hermes");
        const Snapshot before = snapshot(m_home);
        QList<HermesSetup::InstallCommand> launched;
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &c, QString *) { launched << c; return true; });
        dlg.selectOption(HermesSetupDialog::Option::InstallSeparate);
        // Folders that would overlap the existing Hermes are refused.
        dlg.setSeparateRoot(m_home);
        QVERIFY(!button(dlg, "setupContinue")->isEnabled());
        dlg.setSeparateRoot(realData + "/copy");
        QVERIFY(!button(dlg, "setupContinue")->isEnabled());
        const QString root = QDir(m_root->path()).filePath("separate hermes");
        dlg.setSeparateRoot(root);
        QVERIFY(button(dlg, "setupContinue")->isEnabled());
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(launched.size(), 1);
        const QString script = launched.first().posixScript;
        QVERIFY(script.contains(QStringLiteral("HOME=%1").arg(HermesSetup::shellQuote(root))));
        QVERIFY(script.contains(QStringLiteral("HERMES_HOME=%1").arg(HermesSetup::shellQuote(root + "/.hermes"))));
        QVERIFY(script.contains("--hermes-home"));
        QVERIFY2(!script.contains(realData), qPrintable(script));
        // The copy appears and the installer ends; it is used with its own HERMES_HOME.
        writeFakeHermes(root + "/.local/bin");
        finishTerminal(dlg, 0);
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::Separate);
        QCOMPARE(HermesSetup::launchExecutable(), root + "/.local/bin/hermes");
        QCOMPARE(HermesSetup::processEnvironment(QProcessEnvironment()).value("HERMES_HOME"), root + "/.hermes");
        QCOMPARE(snapshot(m_home), before);
        // A path set later in Settings wins, and then no HERMES_HOME is forced.
        QSettings().setValue("hermes/executable", "/opt/other/hermes");
        QCOMPARE(HermesSetup::launchExecutable(), QStringLiteral("/opt/other/hermes"));
        QVERIFY(!HermesSetup::processEnvironment(QProcessEnvironment()).contains("HERMES_HOME"));
    }

    void windowsDoesNotOfferSeparateCopies() {
        makeExistingInstall();
        auto e = env();
        e.windows = true;
        QVERIFY(!HermesSetup::separateInstallSupported(e));
        HermesSetupDialog dlg(e, HermesSetup::detect(env()));
        QVERIFY(dlg.isOptionAvailable(HermesSetupDialog::Option::InstallSeparate));
        QVERIFY(!dlg.isOptionEnabled(HermesSetupDialog::Option::InstallSeparate));
        QVERIFY(HermesSetup::officialInstall(e).windowsArgv.join(' ').contains("install.ps1"));
    }

    void chooseExecutableStoresOnlyThatPath() {
        makeExistingInstall();
        const QString other = writeFakeHermes(QDir(m_root->path()).filePath("other"));
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.selectOption(HermesSetupDialog::Option::ChooseExecutable);
        dlg.setExecutablePath(other);
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::Custom);
        QCOMPARE(HermesSetup::launchExecutable(), other);
    }

    // #139: a bogus override saved in Settings is called out explicitly in the
    // first-run setup screen, not hidden behind the generic "Existing Hermes
    // found"; continuing with the existing Hermes clears it and recovers.
    void bogusOverrideShowsInvalidPathErrorInSetup() {
        makeExistingInstall();
        const QString bogus = QDir(m_root->path()).filePath("nonexistent/hermes-bogus");
        HermesCli::setExecutableOverride(bogus);
        QVERIFY(HermesSetup::shouldPrompt(env()));
        const auto d = HermesSetup::detect(env());
        QVERIFY2(!d.executableProblem.isEmpty(), "detection missed the invalid override");
        QVERIFY2(d.executableProblem.contains(bogus), qPrintable(d.executableProblem));

        HermesSetupDialog dlg(env(), d);
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        QVERIFY(dialogShows(dlg, bogus));
        QVERIFY(dialogShows(dlg, QStringLiteral("can't be used")));
        QVERIFY(!dialogShows(dlg, QStringLiteral("Existing Hermes found")));
        QVERIFY2(dlg.statusText().contains(bogus), qPrintable(dlg.statusText()));
        // Continuing with the discovered Hermes clears the invalid override.
        QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::UseExisting);
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(dlg.result(), int(QDialog::Accepted));
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::UseExisting);
        QCOMPARE(HermesSetup::launchExecutable(), QString());
        QVERIFY(HermesSetup::executableResolves(env()));
    }

    // ── First run without a terminal (DIAGNOSIS issue 1) ─────────────────
    void inAppScriptIsNonInteractiveAndChecksPrerequisites() {
        if (isWindows()) QSKIP("The in-app installer is POSIX-only (Windows always has PowerShell)");
        const auto official = HermesSetup::officialInstall(env());
        QVERIFY(official.inAppScript.contains("--non-interactive"));
        QVERIFY(official.inAppScript.contains(HermesSetup::kInstallShUrl));
        QVERIFY(official.inAppScript.contains("command -v curl"));
        QVERIFY(official.inAppScript.contains("command -v git"));
        QVERIFY2(!official.inAppScript.contains("| bash"), "download failures must not be swallowed by a pipe");
        // Nothing version-specific: the latest official installer, every time.
        QVERIFY(!official.inAppScript.contains("--commit"));
        QVERIFY(!official.inAppScript.contains("--branch"));
        const QString root = QDir(m_root->path()).filePath("sep");
        const auto sep = HermesSetup::separateInstall(env(), root);
        QVERIFY(sep.inAppScript.contains(QStringLiteral("HOME=%1").arg(HermesSetup::shellQuote(root))));
        QVERIFY(sep.inAppScript.contains("--hermes-home"));
        QVERIFY(sep.inAppScript.contains("--non-interactive"));
    }

    void noTerminalRunsInstallerInAppAndContinues() {
        if (isWindows()) QSKIP("POSIX-only");
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setTerminalAvailable(false);
        dlg.setInAppScriptOverride(fakeInstaller(0, true, "sleep 0.3"));
        dlg.show();
        QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::InstallOfficial);
        QCOMPARE(button(dlg, "setupContinue")->text(), QStringLiteral("Install"));
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QVERIFY(dlg.installRunning());
        QVERIFY(dlg.findChild<QPlainTextEdit *>("setupLog")->isVisible());
        QVERIFY(button(dlg, "setupCancel")->isVisible());
        QVERIFY(!button(dlg, "setupContinue")->isEnabled());
        // Live output, then the dialog continues by itself once hermes exists.
        QTRY_VERIFY_WITH_TIMEOUT(dlg.logText().contains("cloning"), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(dlg.result(), int(QDialog::Accepted), 10000);
        QVERIFY(dlg.installedNow());
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::Installed);
        // Nothing pinned: the next launch resolves hermes again, so `hermes
        // update` (or a reinstall elsewhere) keeps working.
        QVERIFY(!QSettings().contains("hermes/executable"));
        QCOMPARE(HermesSetup::launchExecutable(), QString());
        QVERIFY(HermesSetup::executableResolves(env()));
        QVERIFY(!HermesSetup::shouldPrompt(env()));
    }

    void inAppInstallerFailureIsShownAndCanBeRetried() {
        if (isWindows()) QSKIP("POSIX-only");
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setTerminalAvailable(false);
        dlg.setInAppScriptOverride(fakeInstaller(7, false, "echo 'error: git is not installed' >&2"));
        dlg.show();
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.installRunning(), 10000);
        QVERIFY(dlg.isVisible());
        QVERIFY(dlg.logText().contains("git is not installed"));   // stderr is in the log too
        QVERIFY2(dlg.statusText().contains("exit code 7"), qPrintable(dlg.statusText()));
        QCOMPARE(button(dlg, "setupContinue")->text(), QStringLiteral("Try again"));
        QVERIFY(button(dlg, "setupContinue")->isEnabled());
        QVERIFY(button(dlg, "setupSkip")->isVisible());
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::None);
        // Fixed: the retry installs and continues.
        dlg.setInAppScriptOverride(fakeInstaller(0));
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(dlg.result(), int(QDialog::Accepted), 10000);
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::Installed);
    }

    void inAppInstallerCanBeCancelled() {
        if (isWindows()) QSKIP("POSIX-only");
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setTerminalAvailable(false);
        const QString marker = QDir(m_root->path()).filePath("child-still-running");
        // A child process stands in for curl/git: Cancel must stop it too.
        dlg.setInAppScriptOverride(fakeInstaller(0, true, QStringLiteral("(sleep 3; touch '%1') & wait").arg(marker)));
        dlg.show();
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(dlg.logText().contains("cloning"), 5000);
        QTest::mouseClick(button(dlg, "setupCancel"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.installRunning(), 5000);
        QVERIFY(dlg.isVisible());
        QVERIFY2(dlg.statusText().contains("cancelled"), qPrintable(dlg.statusText()));
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::None);
        QVERIFY(!QFileInfo::exists(QDir(m_home).filePath(".local/bin/hermes")));
#ifdef Q_OS_LINUX
        if (!QStandardPaths::findExecutable("setsid").isEmpty()) {
            QTest::qWait(3500);
            QVERIFY2(!QFileInfo::exists(marker), "the installer's child kept running after Cancel");
        }
#endif
        // Escape while installing cancels instead of closing.
        dlg.setInAppScriptOverride(fakeInstaller(0, false, "sleep 30"));
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QVERIFY(dlg.installRunning());
        dlg.reject();
        QVERIFY(dlg.isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.installRunning(), 5000);
    }

    void missingCurlOrGitGivesAnActionableHint() {
        if (isWindows()) QSKIP("POSIX-only");
        // A bare system: only sh and uname on PATH. The real in-app script runs
        // (no override) and stops before downloading anything.
        const QString bin = QDir(m_root->path()).filePath("bare-bin");
        QDir().mkpath(bin);
        for (const char *tool : {"sh", "uname", "sed", "bash"}) {
            const QString target = QStandardPaths::findExecutable(QString::fromLatin1(tool));
            QVERIFY(!target.isEmpty());
            QFile::link(target, QDir(bin).filePath(QString::fromLatin1(tool)));
        }
        const QByteArray savedPath = qgetenv("PATH"), savedHome = qgetenv("HOME");
        qputenv("PATH", bin.toUtf8());
        qputenv("HOME", m_home.toUtf8());
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setTerminalAvailable(false);
        dlg.show();
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.installRunning(), 10000);
        qputenv("PATH", savedPath);
        qputenv("HOME", savedHome);
        QVERIFY2(dlg.statusText().contains("needs") && dlg.statusText().contains("curl"), qPrintable(dlg.statusText()));
#ifndef Q_OS_MACOS
        QVERIFY2(dlg.statusText().contains("curl and git"), qPrintable(dlg.statusText()));
#endif
        QVERIFY(dlg.statusText().contains("Try again"));
        QCOMPARE(button(dlg, "setupContinue")->text(), QStringLiteral("Try again"));
        QVERIFY(!QFileInfo::exists(QDir(m_home).filePath(".local/bin/hermes")));
    }

    void skipIsNotPermanent() {
        // Nothing installed: Skip, then "restart" — the setup is offered again.
        QVERIFY(HermesSetup::shouldPrompt(env()));
        {
            HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
            dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
            QTest::mouseClick(button(dlg, "setupSkip"), Qt::LeftButton);
        }
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::Skipped);
        QVERIFY(!HermesSetup::needsSetup());
        QVERIFY2(HermesSetup::shouldPrompt(env()), "Skip for now must not silence setup while hermes is missing");
        // Once a hermes resolves, the skipped choice is respected.
        makeExistingInstall();
        QVERIFY(!HermesSetup::shouldPrompt(env()));
        // A saved choice whose hermes disappeared prompts again too.
        HermesSetup::saveChoice(HermesSetup::Choice::Custom, QDir(m_root->path()).filePath("gone/hermes"));
        QVERIFY(HermesSetup::shouldPrompt(env()));
    }

    void sandboxOnlyPromptsWhenMissingAndInstallsInside() {
        if (isWindows()) QSKIP("Separate copies are not offered on Windows");
        auto e = env();
        e.sandboxRoot = QDir(m_root->path()).filePath("sandbox");
        e.hermesHome = e.sandboxRoot + "/.hermes";
        QDir().mkpath(e.hermesHome);
        QVERIFY(HermesSetup::shouldPrompt(e));
        QList<HermesSetup::InstallCommand> launched;
        HermesSetupDialog dlg(e, HermesSetup::detect(e));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &c, QString *) { launched << c; return true; });
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
        QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::InstallIntoExistingData));
        QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::InstallSeparate);
        QCOMPARE(dlg.separateRoot(), e.sandboxRoot);
        QVERIFY(button(dlg, "setupContinue")->isEnabled());
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(launched.size(), 1);
        QVERIFY(launched.first().posixScript.contains(QStringLiteral("HOME=%1").arg(HermesSetup::shellQuote(e.sandboxRoot))));
        QVERIFY2(!launched.first().posixScript.contains(QStringLiteral("HOME=%1 ").arg(HermesSetup::shellQuote(m_home))),
                 "a sandbox install must not write to the real home");
        // With a hermes on hand, the sandbox doesn't prompt (old behaviour).
        makeExistingInstall();
        QVERIFY(!HermesSetup::shouldPrompt(e));
    }

    void terminalInstallIsDetectedWithoutClicking() {
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setInstallerLauncher([](const HermesSetup::InstallCommand &, QString *) { return true; });
        dlg.setPollInterval(100);
        dlg.show();
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QVERIFY(dlg.installerStarted());
        makeExistingInstall();   // hermes appears mid-install…
        QTest::qWait(600);
        QVERIFY(dlg.result() != int(QDialog::Accepted));   // …but the installer hasn't ended (bug 05)
        finishTerminal(dlg, 0);  // the terminal's installer finishes
        QTRY_COMPARE_WITH_TIMEOUT(dlg.result(), int(QDialog::Accepted), 5000);
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::Installed);
        QVERIFY(dlg.installedNow());
    }

    // ── QA first-run bugs 01–05 ──────────────────────────────────────────

    void terminalInstallFailureIsShownAndCanBeRetried() {   // bug 01
        int launches = 0;
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &c, QString *) {
            ++launches;
            return !c.statusFile.isEmpty();
        });
        dlg.setPollInterval(100);
        dlg.show();
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(launches, 1);
        finishTerminal(dlg, 127, "The Hermes installer needs curl and git, not installed on this computer yet. "
                                 "Run this in a terminal (or your software center), then click Try again:  sudo apt install curl git");
        QTRY_VERIFY_WITH_TIMEOUT(dlg.statusText().contains("sudo apt install curl git"), 3000);
        QVERIFY(!dlg.installerStarted());
        QCOMPARE(button(dlg, "setupContinue")->text(), QStringLiteral("Try again"));
        QVERIFY(dlg.result() != int(QDialog::Accepted));
        // Try again runs the installer again.
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(launches, 2);
        // The terminal is closed mid-install.
        finishTerminal(dlg, 129);
        QTRY_VERIFY_WITH_TIMEOUT(dlg.statusText().contains("terminal was closed"), 3000);
        QCOMPARE(button(dlg, "setupContinue")->text(), QStringLiteral("Try again"));
        // A plain failure with no hint says so, with the code.
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        finishTerminal(dlg, 1);
        QTRY_VERIFY_WITH_TIMEOUT(dlg.statusText().contains("exit code 1"), 3000);
        QCOMPARE(HermesSetup::savedChoice(), HermesSetup::Choice::None);
    }

    void terminalScriptReportsMissingCurlInsteadOfSucceeding() {   // bugs 01 + 02, the real wrapper and script
        if (isWindows()) QSKIP("POSIX scripts");
        auto cmd = HermesSetup::officialInstall(env());
        QVERIFY(!cmd.posixScript.contains("| bash"));   // no pipeline that hides a missing curl
        cmd.statusFile = QDir(m_root->path()).filePath("install.status");
        const QString bin = bareBin({"sh", "uname", "sed", "bash", "mktemp", "rm"});
        QProcess p;
        QProcessEnvironment pe;
        pe.insert("PATH", bin);
        pe.insert("HOME", m_home);
        p.setProcessEnvironment(pe);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(bin + "/sh", {"-c", HermesCli::installerTerminalScript(cmd)});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 127);
        QFile st(cmd.statusFile);
        QVERIFY(st.open(QIODevice::ReadOnly));
        QCOMPARE(st.readAll().trimmed(), QByteArray("127"));
        QFile hint(cmd.statusFile + ".hint");
        QVERIFY(hint.open(QIODevice::ReadOnly));
        const QString h = QString::fromUtf8(hint.readAll());
#ifdef Q_OS_MACOS
        // macOS ships git via the Command Line Tools prompt; only curl is checked.
        QVERIFY2(h.contains("needs curl"), qPrintable(h));
        QVERIFY(h.contains("install curl"));
#else
        QVERIFY2(h.contains("curl and git"), qPrintable(h));
        QVERIFY(h.contains("install curl git"));
#endif
        QVERIFY(!QFileInfo::exists(QDir(m_home).filePath(".hermes")));   // nothing was written
    }

    // Playtest: the real installer failed mid-way (network) after writing its
    // launcher; that launcher doesn't run ("no dependency environment is
    // committed"). Try again must be able to finish the install, unless the
    // user has data there or the hermes runs.
    void brokenLeftoverLauncherCanBeFinishedByInstallingAgain() {
        if (isWindows()) QSKIP("POSIX install layout");
        const QString launcher = QDir(m_home).filePath(".hermes/hermes-agent/.hermes/bin/hermes");
        writeFile(launcher, "#!/bin/sh\necho 'hermes: no dependency environment is committed for this install; "
                            "run `hermes pm repair`' >&2\nexit 1\n", true);
        writeFile(QDir(m_home).filePath(".hermes/logs/install.log"), "pm install failed");
        auto d = HermesSetup::detect(env());
        QVERIFY(d.executableFound());
        QVERIFY(d.versionFailed);
        QVERIFY(!d.brokenExecutable.isEmpty());
        QVERIFY(!d.anythingFound());
        int launches = 0;
        {
            HermesSetupDialog dlg(env(), d);
            dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
            dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &, QString *) { ++launches; return true; });
            QVERIFY(dlg.isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
            QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::UseExisting));
            QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::InstallOfficial);
            QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
            QCOMPARE(launches, 1);
        }
        // The script guard lets it through as well (stops at the missing-curl
        // preflight: 127, not 3).
        const QString bin = bareBin({"sh", "uname", "sed", "bash", "mktemp", "rm"});
        auto runGuard = [&]() {
            QProcess p;
            QProcessEnvironment pe;
            pe.insert("PATH", bin);
            pe.insert("HOME", m_home);
            p.setProcessEnvironment(pe);
            p.start(bin + "/sh", {"-c", HermesSetup::officialInstall(env()).inAppScript});
            p.waitForFinished(15000);
            return p.exitCode();
        };
        QCOMPARE(runGuard(), 127);
        // The same broken launcher next to the user's data: protected.
        writeFile(QDir(m_home).filePath(".hermes/config.yaml"), "model: {}\n");
        d = HermesSetup::detect(env());
        QVERIFY(d.brokenExecutable.isEmpty());
        QVERIFY(d.anythingFound());
        QCOMPARE(runGuard(), 3);
        QFile::remove(QDir(m_home).filePath(".hermes/config.yaml"));
        // A launcher that runs is an existing Hermes, even without data.
        writeFakeHermes(QFileInfo(launcher).absolutePath());
        d = HermesSetup::detect(env());
        QVERIFY(d.brokenExecutable.isEmpty());
        QVERIFY(d.workingHermesFound());
        {
            HermesSetupDialog dlg(env(), d);
            QVERIFY(!dlg.isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
        }
        QCOMPARE(runGuard(), 3);
    }

    void leftoverFromFailedInstallStillOffersFreshInstall() {   // bug 03
        writeFile(QDir(m_home).filePath(".hermes/telemetry/shared_metrics/pending_installs/x.json"), "{}");
        writeFile(QDir(m_home).filePath(".hermes/hermes-agent/README.md"), "partial checkout");
        writeFile(QDir(m_home).filePath(".hermes/logs/install.log"), "pm install failed");
        const auto d = HermesSetup::detect(env());
        QVERIFY(!d.dataExists);
        QVERIFY(!d.executableFound());
        QVERIFY(d.leftoverDir.endsWith(".hermes"));
        int launches = 0;
        HermesSetupDialog dlg(env(), d);
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setInstallerLauncher([&](const HermesSetup::InstallCommand &, QString *) { ++launches; return true; });
        QVERIFY(dlg.isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
        QCOMPARE(dlg.selectedOption(), HermesSetupDialog::Option::InstallOfficial);
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QCOMPARE(launches, 1);
        // The script's own guard lets the retry through too (it stops at the
        // missing-curl preflight here, after the guard; exit 127, not 3).
        if (!isWindows()) {
            const QString bin = bareBin({"sh", "uname", "sed", "bash"});
            QProcess p;
            QProcessEnvironment pe;
            pe.insert("PATH", bin);
            pe.insert("HOME", m_home);
            p.setProcessEnvironment(pe);
            p.start(bin + "/sh", {"-c", HermesSetup::officialInstall(env()).inAppScript});
            QVERIFY(p.waitForFinished(10000));
            QCOMPARE(p.exitCode(), 127);
        }
        // Real data still blocks it.
        writeFile(QDir(m_home).filePath(".hermes/.env"), "OPENROUTER_API_KEY=x\n");
        QVERIFY(HermesSetup::detect(env()).dataExists);
    }

    void terminalListIncludesPtyxisAndConsole() {   // bug 04
        if (isWindows() || QSysInfo::productType() == "macos" || QSysInfo::productType() == "osx") QSKIP("Linux terminals");
        const QByteArray savedPath = qgetenv("PATH"), savedTerm = qgetenv("TERMINAL");
        qunsetenv("TERMINAL");
        for (const char *term : {"ptyxis", "kgx"}) {
            const QString bin = QDir(m_root->path()).filePath(QStringLiteral("term-%1").arg(term));
            QDir().mkpath(bin);
            writeFile(bin + "/" + term, "#!/bin/sh\n");
            QFile(bin + "/" + term).setPermissions(QFileDevice::ReadOwner | QFileDevice::ExeOwner);
            qputenv("PATH", bin.toUtf8());
            QVERIFY(HermesCli::terminalAvailable());
            const QStringList cmd = HermesCli::terminalCommandForScript("true");
            QVERIFY2(!cmd.isEmpty() && cmd.first().endsWith(term), qPrintable(cmd.join(' ')));
            QCOMPARE(cmd.value(1), QStringLiteral("--"));
            QCOMPARE(cmd.value(2), QStringLiteral("sh"));
        }
        qputenv("PATH", savedPath);
        if (!savedTerm.isEmpty()) qputenv("TERMINAL", savedTerm);
    }

    void statusTextIsVisibleAt600px() {
        if (isWindows()) QSKIP("POSIX-only");
        HermesSetupDialog dlg(env(), HermesSetup::detect(env()));
        dlg.setConfirmHandler([](const QString &, const QString &) { return true; });
        dlg.setTerminalAvailable(false);
        dlg.setInAppScriptOverride(fakeInstaller(3, false));
        dlg.resize(600, 300);
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        QTest::mouseClick(button(dlg, "setupContinue"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.installRunning(), 10000);
        auto *status = dlg.findChild<QLabel *>("setupStatus");
        QVERIFY(status && status->isVisible());
        QVERIFY(status->textInteractionFlags() & Qt::TextSelectableByMouse);
        // The whole wrapped status fits: nothing clipped or squeezed.
        QVERIFY2(status->height() >= status->heightForWidth(status->width()),
                 qPrintable(QStringLiteral("%1 < %2").arg(status->height()).arg(status->heightForWidth(status->width()))));
        const QRect inDialog(status->mapTo(&dlg, QPoint(0, 0)), status->size());
        QVERIFY(dlg.rect().contains(inDialog));
        auto *cont = button(dlg, "setupContinue");
        QVERIFY(dlg.rect().contains(QRect(cont->mapTo(&dlg, QPoint(0, 0)), cont->size())));
    }

    // API keys + provider in an existing environment: read-only detection
    // (names only, never values), the dialog's include question, the copy
    // into a separate install, and the env-key exclusion.
    void detectsKeysAndProviderReadOnly() {
        makeExistingInstall();
        // A key in the process environment, too (a shell export).
        qputenv("CONSIGLIO_TEST_PROV_API_KEY", "sk-test-process-value");
        qputenv("OPENROUTER_API_KEY", "sk-test-dup");
        writeFile(QDir(m_home).filePath(".hermes/.env"),
                  "OPENROUTER_API_KEY=sk-or-secret-value\nPLAIN_SETTING=not-a-key\n");
        writeFile(QDir(m_home).filePath(".hermes/config.yaml"),
                  "# cfg\nmodel:\n  provider: openrouter\n  default: anthropic/claude-sonnet-4.5\n"
                  "  base_url: https://openrouter.ai/api/v1\n");
        const auto d = HermesSetup::detect(env(), 0);
        QCOMPARE(d.envKeyNames, QStringList{QStringLiteral("OPENROUTER_API_KEY")});
        QVERIFY(!d.envKeyNames.contains(QStringLiteral("PLAIN_SETTING")));
        QVERIFY(d.processKeyNames.contains(QStringLiteral("CONSIGLIO_TEST_PROV_API_KEY")));
        // The same name in .env and the environment is listed once.
        QCOMPARE(d.allKeyNames().count(QStringLiteral("OPENROUTER_API_KEY")), 1);
        QCOMPARE(d.provider, QStringLiteral("openrouter"));
        QCOMPARE(d.modelDefault, QStringLiteral("anthropic/claude-sonnet-4.5"));
        QCOMPARE(d.modelBaseUrl, QStringLiteral("https://openrouter.ai/api/v1"));
        QCOMPARE(HermesSetup::providerForKeyName(QStringLiteral("OPENROUTER_API_KEY")), QStringLiteral("openrouter"));
        QCOMPARE(HermesSetup::providerForKeyName(QStringLiteral("MYPROV_API_KEY")), QStringLiteral("myprov"));
        qunsetenv("CONSIGLIO_TEST_PROV_API_KEY");
        qunsetenv("OPENROUTER_API_KEY");
    }

    void dialogShowsKeysAndAsksBeforeIncluding() {
        makeExistingInstall();
        writeFile(QDir(m_home).filePath(".hermes/.env"), "OPENROUTER_API_KEY=sk-or-secret-value\n");
        writeFile(QDir(m_home).filePath(".hermes/config.yaml"),
                  "model:\n  provider: openrouter\n  default: anthropic/claude-sonnet-4.5\n");
        HermesSetupDialog dlg(env(), HermesSetup::detect(env(), 0));
        dlg.show();
        auto *box = dlg.findChild<QCheckBox *>(QStringLiteral("setupIncludeExisting"));
        QVERIFY(box && box->isVisible());
        QVERIFY(dialogShows(dlg, QStringLiteral("OPENROUTER_API_KEY")));
        QVERIFY(dialogShows(dlg, QStringLiteral("openrouter")));
        QVERIFY(dialogShows(dlg, QStringLiteral("anthropic/claude-sonnet-4.5")));
        QVERIFY2(!dialogShows(dlg, QStringLiteral("sk-or-secret-value")), "key values must never be shown");
        // Use-existing: keys/provider belong to that Hermes; the box says so
        // and cannot be unticked (nothing would change either way).
        QVERIFY(box->isChecked());
        QVERIFY(!box->isEnabled());
        // A separate, fresh copy: the user is asked; default is not to copy keys.
        dlg.selectOption(HermesSetupDialog::Option::InstallSeparate);
        QVERIFY(box->isEnabled());
        QVERIFY(!box->isChecked());
        QVERIFY(box->text().contains(QStringLiteral("new copy")));
        dlg.setIncludeExisting(true);
        QVERIFY(dlg.includeExistingChecked());
        QCOMPARE(dlg.detectedKeyNames(), QStringList{QStringLiteral("OPENROUTER_API_KEY")});
        QCOMPARE(dlg.detectedProvider(), QStringLiteral("openrouter"));
    }

    void includeKeysAndProviderInSeparateCopy() {
        if (isWindows()) QSKIP("separate copies are POSIX only");
        makeExistingInstall();
        writeFile(QDir(m_home).filePath(".hermes/.env"), "OPENROUTER_API_KEY=sk-or-secret-value\n");
        writeFile(QDir(m_home).filePath(".hermes/config.yaml"),
                  "model:\n  provider: openrouter\n  default: anthropic/claude-sonnet-4.5\n"
                  "  base_url: https://openrouter.ai/api/v1\n");
        const auto d = HermesSetup::detect(env(), 0);
        const QString root = QDir(m_root->path()).filePath("separate-include");
        // The separate copy's fake hermes records `config set` calls.
        const QString exe = HermesSetup::separateExecutableCandidates(root, false).first();
        writeFile(exe, QStringLiteral("#!/bin/sh\necho \"$*\" >> '%1/.hermes/set.log'\nexit 0\n").arg(root).toUtf8(), true);
        QDir().mkpath(root + "/.hermes");
        QString err;
        QVERIFY2(HermesSetup::includeExistingInSeparate(env(), d, root, &err), qPrintable(err));
        QFile envCopy(root + "/.hermes/.env");
        QVERIFY(envCopy.open(QIODevice::ReadOnly));
        QCOMPARE(envCopy.readAll(), QByteArray("OPENROUTER_API_KEY=sk-or-secret-value\n"));
        QCOMPARE(envCopy.permissions() & (QFileDevice::ReadOther | QFileDevice::WriteOther), QFileDevice::Permission(0));
        QFile log(root + "/.hermes/set.log");
        QVERIFY(log.open(QIODevice::ReadOnly));
        const QString calls = QString::fromUtf8(log.readAll());
        QVERIFY2(calls.contains("config set model.provider openrouter"), qPrintable(calls));
        QVERIFY2(calls.contains("config set model.default anthropic/claude-sonnet-4.5"), qPrintable(calls));
        QVERIFY2(calls.contains("config set model.base_url https://openrouter.ai/api/v1"), qPrintable(calls));
    }

    void excludedKeysAreStrippedFromHermesEnvironment() {
        qputenv("CONSIGLIO_TEST_STRIP_API_KEY", "sk-secret");
        HermesSetup::saveIncludeExistingKeys(false, QStringList{QStringLiteral("CONSIGLIO_TEST_STRIP_API_KEY")});
        QVERIFY(!HermesSetup::processEnvironment().contains(QStringLiteral("CONSIGLIO_TEST_STRIP_API_KEY")));
        QVERIFY(HermesSetup::processEnvironment().contains(QStringLiteral("PATH")));
        HermesSetup::saveIncludeExistingKeys(true);
        QVERIFY(HermesSetup::processEnvironment().contains(QStringLiteral("CONSIGLIO_TEST_STRIP_API_KEY")));
        QVERIFY(HermesSetup::includeExistingKeys());
        qunsetenv("CONSIGLIO_TEST_STRIP_API_KEY");
    }

    // Sandbox: Hermes processes must see a HOME inside the sandbox, otherwise
    // Hermes's own launcher shims land in the real ~/.local/bin.
    void sandboxHermesGetsHomeInsideTheSandbox() {
        const QByteArray saved = qgetenv("CONSIGLIO_SANDBOX");
        const QString root = QDir(m_root->path()).filePath("sb-root");
        qputenv("CONSIGLIO_SANDBOX", root.toUtf8());
        QCOMPARE(HermesSetup::processEnvironment().value(QStringLiteral("HOME")), root);
        if (saved.isEmpty()) qunsetenv("CONSIGLIO_SANDBOX");
        else qputenv("CONSIGLIO_SANDBOX", saved);
    }

    void separateCopyTerminalLaunchKeepsItsHermesHome() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        QSKIP("Uses $TERMINAL (Linux terminal discovery)");
#else
        const QString root = QDir(m_root->path()).filePath("separate");
        HermesSetup::saveChoice(HermesSetup::Choice::Separate, QString(), root);
        // The separate copy's hermes has to exist: a missing hermes is refused
        // instead of opening a terminal on "hermes: not found".
        writeFakeHermes(QFileInfo(HermesSetup::separateExecutableCandidates(root, false).first()).absolutePath());
        const QString out = QDir(m_root->path()).filePath("terminal-env.txt");
        const QString stub = QDir(m_root->path()).filePath("stub-terminal");
        // A terminal that records the HERMES_HOME it was started with.
        writeFile(stub, QStringLiteral("#!/bin/sh\necho \"$HERMES_HOME\" > '%1'\n").arg(out).toUtf8(), true);
        const QByteArray savedTerminal = qgetenv("TERMINAL");
        qputenv("TERMINAL", stub.toUtf8());
        QString error;
        const bool ok = HermesCli::openInTerminal({"setup"}, &error);
        qputenv("TERMINAL", savedTerminal);
        QVERIFY2(ok, qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(out) && QFileInfo(out).size() > 0, 5000);
        QFile f(out);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(f.readAll()).trimmed(), root + "/.hermes");
#endif
    }
};

QTEST_MAIN(HermesSetupTest)
#include "test_hermessetup.moc"
