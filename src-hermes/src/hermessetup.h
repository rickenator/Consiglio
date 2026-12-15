#pragma once

#include <QMap>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

// First-run detection of an existing Hermes Agent, and the user's choice of
// how Consiglio should use it.
//
// Rules this module enforces:
//  - Detection is read-only. It looks for files and runs `<hermes> --version`;
//    it never creates, modifies or migrates anything in a Hermes data folder.
//  - "Use existing" stores no path and no version: the executable is still
//    resolved on every launch ($HERMES_BIN, PATH, standard folders), so
//    `hermes update` keeps working.
//  - A separate copy lives entirely under a folder the user picks: the
//    installer runs with HOME and HERMES_HOME pointed there, so it can't touch
//    the existing ~/.hermes, ~/.local/bin/hermes or shell profiles.
class HermesSetup {
public:
    // Inputs, so detection is testable without touching the process.
    struct Environment {
        QString home;
        QString path;          // PATH
        QString hermesBin;     // $HERMES_BIN
        QString hermesHome;    // $HERMES_HOME
        QString localAppData;  // %LOCALAPPDATA% (Windows)
        QString sandboxRoot;   // --sandbox root ($CONSIGLIO_SANDBOX once activated); "" = not sandboxed
        bool windows = false;
        static Environment current();
    };

    struct Detection {
        // Executable
        QString executable;    // empty = none found
        QString source;        // "HERMES_BIN", "PATH" or "standard location"
        QString version;       // first line of `--version`, may be empty
        QString hermesBinProblem;  // $HERMES_BIN set but not usable
        // The executable was run with --version and it failed (non-zero exit):
        // e.g. a half-installed Hermes ("no dependency environment is
        // committed"). Only meaningful when versionChecked is true.
        bool versionChecked = false;
        bool versionFailed = false;
        // Data folder (config, keys, sessions, skills)
        QString dataDir;       // the folder found, or the default if none
        bool dataExists = false;
        bool hasConfig = false;     // config.yaml
        bool hasKeys = false;       // .env (contents are never read)
        bool hasSessions = false;   // state.db
        qint64 sessionsBytes = 0;
        int skillCount = 0;         // entries in skills/
        bool hasCheckout = false;   // hermes-agent/ (the install itself)
        // What an existing environment is set up with, read-only. API-key
        // NAMES only: the values in .env (or the process environment) are
        // never read into Detection, shown or logged.
        QStringList envKeyNames;      // API-key-like variables in <dataDir>/.env
        QStringList processKeyNames;  // API-key-like variables in this process's environment
        QString provider;             // model.provider in config.yaml ("" = not set)
        QString modelDefault;         // model.default in config.yaml
        QString modelBaseUrl;         // model.base_url in config.yaml
        QStringList allKeyNames() const {
            QStringList out;
            for (const QString &n : envKeyNames + processKeyNames)
                if (!out.contains(n)) out << n;
            return out;
        }
        bool hasProviderSettings() const { return !provider.isEmpty() || !modelDefault.isEmpty() || !modelBaseUrl.isEmpty(); }
        // A Hermes folder with none of the user's data in it (no config,
        // keys, sessions, skills or login): what a failed or interrupted
        // install leaves behind. Not an existing Hermes; a fresh install may
        // reuse it.
        QString leftoverDir;
        // A hermes executable that doesn't run, with none of the user's data
        // next to it: what an install that failed part-way leaves behind.
        // Not a working Hermes; installing again may finish it.
        QString brokenExecutable;
        // An explicit executable pinned in Settings (or by the first-run
        // "use a different hermes" choice), and why it can't be used.
        QString pinnedExecutable;
        QString executableProblem;

        // A Hermes that is really there (runs, or has the user's data).
        bool workingHermesFound() const { return executableFound() && brokenExecutable.isEmpty(); }

        bool executableFound() const { return !executable.isEmpty(); }
        bool anythingFound() const { return workingHermesFound() || dataExists; }
    };

    // versionTimeoutMs = 0 skips the version probe.
    static Detection detect(const Environment &env, int versionTimeoutMs = 5000);
    // The provider an API-key variable belongs to ("OPENROUTER_API_KEY" →
    // "openrouter"); "" when the name isn't recognised. Used only to tell the
    // user which provider a key in their environment is for.
    static QString providerForKeyName(const QString &name);
    // API-key-like variable names in `env` (names only; values never kept).
    static QStringList apiKeyNamesIn(const QProcessEnvironment &env);

    // The user's answer to "include the existing API keys and provider
    // settings?": persisted so Consiglio asks once and remembers. Default:
    // include (use the environment as it is).
    static bool includeExistingKeys();
    static void saveIncludeExistingKeys(bool include, const QStringList &excludedKeyNames = QStringList());
    // After a separate copy finished installing: copy the existing .env and
    // apply the existing model.provider/base_url/default to the copy (with
    // the copy's own `hermes config set`). Only call when the user said yes.
    static bool includeExistingInSeparate(const Environment &env, const Detection &existing,
                                          const QString &separateRoot, QString *error);
    static QStringList standardExecutableDirs(const Environment &env);
    static QStringList dataDirCandidates(const Environment &env);

    enum class Choice { None, UseExisting, Custom, Separate, Installed, Skipped };
    static QString choiceName(Choice c);
    static Choice savedChoice();
    // True when no choice has been saved yet.
    static bool needsSetup();
    // Whether the first-run dialog should be shown now. A saved choice only
    // silences it while a hermes still resolves: "Skip for now" is not
    // permanent, and a Hermes that was removed is offered again. In sandbox
    // mode only a missing hermes prompts.
    static bool shouldPrompt(const Environment &env);
    // Whether a hermes executable can be found the way Consiglio launches it:
    // an explicit path (Settings / "use a different hermes" / --hermes), the
    // separate copy's launcher, else $HERMES_BIN, PATH and the standard folders.
    static bool executableResolves(const Environment &env);
    // Why `exe` can't be used as the hermes executable ("" when it can): a
    // path must exist, be a file and be executable; a bare name must resolve
    // on PATH.
    static QString executableProblem(const QString &exe);
    // The hermes this run of Consiglio was launched with (--hermes PATH),
    // shared with HermesCli; not persisted.
    static void setRunExecutable(const QString &path);
    static QString runExecutable();
    // Stores the choice. Only Custom stores an executable path (one the user
    // picked); only Separate stores a folder (the one the user picked).
    static void saveChoice(Choice choice, const QString &customExecutable = QString(),
                           const QString &separateRoot = QString());
    static void reset();

    // Separate copy layout: everything under `root`.
    static QString separateRoot();
    static QString separateHermesHome(const QString &root);
    static QStringList separateExecutableCandidates(const QString &root, bool windows);
    static QString defaultSeparateRoot();
    static bool separateInstallSupported(const Environment &env);

    // What to launch: "" = automatic resolution (no pin). For a separate copy,
    // the copy's stable launcher, found again on every launch.
    static QString launchExecutable();
    // Environment for every Hermes process Consiglio starts.
    static QProcessEnvironment processEnvironment(QProcessEnvironment base = QProcessEnvironment::systemEnvironment());

    // The official installer, as a shell script (POSIX) or an argv
    // (Windows), for display and for running in a terminal.
    struct InstallCommand {
        QString display;          // what the user sees
        QString posixScript;      // run with `sh -c` in a terminal (POSIX)
        // The same install run inside Consiglio (no terminal): downloads the
        // official script to a temp file and runs it with --non-interactive,
        // so no stage waits on a terminal that isn't there. POSIX only.
        QString inAppScript;
        QString inAppDisplay;     // what the user sees for the in-app run
        QStringList windowsArgv;  // program + args (Windows)
        QString hermesHome;       // where the install will write
        // Terminal runs only: the wrapper writes the installer's exit code
        // here when it ends (129 if the terminal is closed), and the
        // preflight writes its "consiglio-hint" text to statusFile + ".hint".
        QString statusFile;
    };
    // Files that make a folder a real Hermes home (user data), as opposed to
    // what an unfinished install leaves behind.
    static QStringList dataMarkers();
    static constexpr const char *kInstallShUrl = "https://hermes-agent.nousresearch.com/install.sh";
    static constexpr const char *kInstallPs1Url = "https://hermes-agent.nousresearch.com/install.ps1";
    // Default location install (only offered when nothing exists, or with an
    // explicit "use my existing data" confirmation).
    static InstallCommand officialInstall(const Environment &env);
    // Isolated install under `root`.
    static InstallCommand separateInstall(const Environment &env, const QString &root);

    static QString shellQuote(const QString &s);
};
