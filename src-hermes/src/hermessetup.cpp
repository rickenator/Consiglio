#include "hermessetup.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>

namespace {
const char *kChoiceKey = "hermes/setupChoice";
const char *kSeparateKey = "hermes/separateRoot";
const char *kExecutableKey = "hermes/executable";   // shared with HermesCli's override
const char *kIncludeKeysKey = "hermes/includeExistingKeys";   // absent = true
const char *kExcludedKeysKey = "hermes/excludedKeyNames";     // only when false
QString g_runExecutable;   // --hermes PATH for this run (not persisted)

// An API-key-like variable name. Names only — values are never collected.
bool looksLikeApiKeyName(const QString &name) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    if (!re.match(name).hasMatch()) return false;
    return name.endsWith(QLatin1String("_KEY")) || name.endsWith(QLatin1String("_TOKEN"))
        || name.endsWith(QLatin1String("_SECRET")) || name.contains(QLatin1String("API_KEY"));
}

// Variable names in a .env file that look like API keys. The values are
// skipped on the line itself and never copied out of this function.
QStringList keyNamesFromDotEnv(const QString &path) {
    QStringList names;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return names;
    while (!f.atEnd()) {
        QByteArray line = f.readLine();
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        if (line.startsWith("export ")) line = line.mid(7).trimmed();
        const int eq = line.indexOf('=');
        if (eq <= 0) continue;
        const QString name = QString::fromUtf8(line.left(eq)).trimmed();
        if (looksLikeApiKeyName(name) && !names.contains(name)) names << name;
    }
    return names;
}

QString unquote(const QString &v) {
    QString s = v.trimmed();
    if (s.size() >= 2 && ((s.startsWith('"') && s.endsWith('"')) || (s.startsWith('\'') && s.endsWith('\''))))
        s = s.mid(1, s.size() - 2);
    return s;
}

// model.provider / model.default / model.base_url from config.yaml, read-only.
// Handles both the flat dotted keys ("model.provider: x") and a nested
// "model:" block. A full YAML parser would be overkill for three scalars.
void readModelSettings(const QString &path, QString *provider, QString *model, QString *baseUrl) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    bool inModel = false;
    while (!f.atEnd()) {
        QString line = QString::fromUtf8(f.readLine());
        if (line.endsWith(QLatin1Char('\n'))) line.chop(1);
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith('#')) continue;
        const int indent = line.size() - line.trimmed().size();
        const int colon = trimmed.indexOf(':');
        if (colon <= 0) continue;
        const QString key = trimmed.left(colon).trimmed();
        QString value = trimmed.mid(colon + 1).trimmed();
        const int hash = value.indexOf(QLatin1String(" #"));
        if (hash >= 0) value = value.left(hash).trimmed();
        value = unquote(value);
        if (indent == 0) {
            if (key == QLatin1String("model") && value.isEmpty()) { inModel = true; continue; }
            inModel = false;
            if (key == QLatin1String("model.provider") && !value.isEmpty()) *provider = value;
            else if (key == QLatin1String("model.default") && !value.isEmpty()) *model = value;
            else if (key == QLatin1String("model.base_url") && !value.isEmpty()) *baseUrl = value;
            continue;
        }
        if (!inModel) continue;
        if (key == QLatin1String("provider") && !value.isEmpty()) *provider = value;
        else if (key == QLatin1String("default") && !value.isEmpty()) *model = value;
        else if (key == QLatin1String("base_url") && !value.isEmpty()) *baseUrl = value;
    }
}

bool isExecutableFile(const QString &path) {
    const QFileInfo fi(path);
    return fi.exists() && fi.isFile() && fi.isExecutable();
}

QString findIn(const QStringList &dirs, bool windows) {
    if (dirs.isEmpty()) return {};
    // QStandardPaths honours PATHEXT on Windows.
    const QString found = QStandardPaths::findExecutable(QStringLiteral("hermes"), dirs);
    if (!found.isEmpty()) return found;
    if (windows) {
        for (const QString &d : dirs) {
            for (const char *ext : {".exe", ".cmd", ".bat"}) {
                const QString p = QDir(d).filePath(QStringLiteral("hermes") + QLatin1String(ext));
                if (QFileInfo::exists(p)) return QDir::toNativeSeparators(p);
            }
        }
    }
    return {};
}

QString join(const QString &a, const QString &b) { return QDir(a).filePath(b); }
} // namespace

HermesSetup::Environment HermesSetup::Environment::current() {
    Environment e;
    e.home = QDir::homePath();
    e.path = qEnvironmentVariable("PATH");
    e.hermesBin = qEnvironmentVariable("HERMES_BIN").trimmed();
    e.hermesHome = qEnvironmentVariable("HERMES_HOME").trimmed();
    e.localAppData = qEnvironmentVariable("LOCALAPPDATA").trimmed();
    // AppSandbox::activate() exports the resolved root here.
    const QString sb = qEnvironmentVariable("CONSIGLIO_SANDBOX").trimmed();
    if (!sb.isEmpty() && QDir::isAbsolutePath(sb)) e.sandboxRoot = sb;
#ifdef Q_OS_WIN
    e.windows = true;
#endif
    return e;
}

QStringList HermesSetup::standardExecutableDirs(const Environment &env) {
    QStringList dirs;
    if (env.windows) {
        if (!env.hermesHome.isEmpty()) dirs << join(env.hermesHome, "bin");
        if (!env.localAppData.isEmpty()) {
            dirs << join(env.localAppData, "hermes/bin")
                 << join(env.localAppData, "hermes/hermes-agent/venv/Scripts");
        }
        dirs << join(env.home, ".local/bin");
    } else {
        dirs << join(env.home, ".local/bin");
        // The installer's own launcher lives inside the checkout; find it even
        // when ~/.local/bin isn't there (or isn't on PATH).
        if (!env.hermesHome.isEmpty())
            dirs << join(env.hermesHome, "hermes-agent/.hermes/bin") << join(env.hermesHome, "bin")
                 << join(env.hermesHome, "hermes-agent/venv/bin");
        dirs << join(env.home, ".hermes/hermes-agent/.hermes/bin") << join(env.home, ".hermes/bin")
             << join(env.home, ".hermes/hermes-agent/venv/bin")
             << QStringLiteral("/usr/local/bin") << QStringLiteral("/opt/homebrew/bin")
             << join(env.home, "bin");
    }
    dirs.removeDuplicates();
    return dirs;
}

QStringList HermesSetup::dataDirCandidates(const Environment &env) {
    QStringList dirs;
    if (!env.hermesHome.isEmpty()) dirs << env.hermesHome;
    if (env.windows && !env.localAppData.isEmpty()) dirs << join(env.localAppData, "hermes");
    dirs << join(env.home, ".hermes");
    dirs.removeDuplicates();
    return dirs;
}

HermesSetup::Detection HermesSetup::detect(const Environment &env, int versionTimeoutMs) {
    Detection d;

    // 1. $HERMES_BIN
    if (!env.hermesBin.isEmpty()) {
        if (isExecutableFile(env.hermesBin)) {
            d.executable = env.hermesBin;
            d.source = QStringLiteral("HERMES_BIN");
        } else {
            d.hermesBinProblem = QObject::tr("HERMES_BIN is set to “%1”, which isn't an executable file.")
                                     .arg(env.hermesBin);
        }
    }
    // 2. PATH
    if (d.executable.isEmpty()) {
        const QStringList pathDirs = env.path.split(env.windows ? QLatin1Char(';') : QLatin1Char(':'),
                                                    Qt::SkipEmptyParts);
        const QString p = findIn(pathDirs, env.windows);
        if (!p.isEmpty()) { d.executable = p; d.source = QStringLiteral("PATH"); }
    }
    // 3. Standard install folders
    if (d.executable.isEmpty()) {
        const QString p = findIn(standardExecutableDirs(env), env.windows);
        if (!p.isEmpty()) { d.executable = p; d.source = QStringLiteral("standard location"); }
    }

    // Data folder: config, keys, sessions, skills. Presence only.
    // Prefer the first candidate that holds Hermes data; a folder that only
    // has the launcher (e.g. %LOCALAPPDATA%/hermes/bin on Windows) comes after.
    const QStringList candidates = dataDirCandidates(env);
    auto looksLikeData = [](const QDir &qd) {
        for (const QString &marker : dataMarkers())
            if (QFileInfo::exists(qd.filePath(marker))) return true;
        return false;
    };
    for (const QString &dir : candidates) {
        const QDir qd(dir);
        if (!qd.exists()) continue;
        if (!looksLikeData(qd)) {
            // Leftovers of an unfinished install (telemetry, cache, a partial
            // checkout) aren't the user's Hermes.
            if (d.leftoverDir.isEmpty()) d.leftoverDir = QDir::toNativeSeparators(qd.absolutePath());
            continue;
        }
        d.dataDir = QDir::toNativeSeparators(qd.absolutePath());
        d.dataExists = true;
        d.hasConfig = QFileInfo::exists(qd.filePath("config.yaml"));
        d.hasKeys = QFileInfo::exists(qd.filePath(".env"));
        const QFileInfo db(qd.filePath("state.db"));
        d.hasSessions = db.exists();
        d.sessionsBytes = db.exists() ? db.size() : 0;
        const QDir skills(qd.filePath("skills"));
        d.skillCount = skills.exists()
            ? skills.entryList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot).size() : 0;
        d.hasCheckout = QDir(qd.filePath("hermes-agent")).exists();
        if (d.hasKeys) d.envKeyNames = keyNamesFromDotEnv(qd.filePath(".env"));
        if (d.hasConfig) readModelSettings(qd.filePath("config.yaml"), &d.provider, &d.modelDefault, &d.modelBaseUrl);
        d.leftoverDir.clear();
        break;
    }
    if (!d.dataExists && !candidates.isEmpty())
        d.dataDir = QDir::toNativeSeparators(candidates.first());
    d.processKeyNames = apiKeyNamesIn(QProcessEnvironment::systemEnvironment());
    d.processKeyNames.removeAll(QString());

    // Version: ask the executable itself (read-only for Consiglio).
    if (!d.executable.isEmpty() && versionTimeoutMs > 0) {
        QProcess p;
        p.setProcessChannelMode(QProcess::MergedChannels);
        QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
        pe.insert("NO_COLOR", "1");
        p.setProcessEnvironment(pe);
        p.start(d.executable, {QStringLiteral("--version")});
        if (p.waitForFinished(versionTimeoutMs) && p.exitStatus() == QProcess::NormalExit) {
            d.versionChecked = true;
            d.versionFailed = p.exitCode() != 0;
            static const QRegularExpression ansi(QStringLiteral("\\x1B\\[[0-?]*[ -/]*[@-~]"));
            QString out = QString::fromUtf8(p.readAll());
            out.remove(ansi);
            const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            if (!lines.isEmpty()) d.version = lines.first().trimmed();
        } else {
            p.kill();
            p.waitForFinished(1000);
        }
    }
    if (d.executableFound() && !d.dataExists && d.versionChecked && d.versionFailed)
        d.brokenExecutable = QDir::toNativeSeparators(d.executable);

    // A path pinned in Settings (or "use a different hermes") is what
    // Consiglio will actually launch, so an invalid one is reported explicitly
    // instead of looking like a healthy automatic discovery.
    const QString pinned = launchExecutable();
    if (!pinned.isEmpty()) {
        d.pinnedExecutable = pinned;
        const QString problem = executableProblem(pinned);
        if (!problem.isEmpty())
            d.executableProblem = QObject::tr("The Hermes executable set in Settings, “%1”, can't be used: %2")
                                      .arg(pinned, problem);
    }
    return d;
}

QString HermesSetup::choiceName(Choice c) {
    switch (c) {
    case Choice::UseExisting: return QStringLiteral("existing");
    case Choice::Custom: return QStringLiteral("custom");
    case Choice::Separate: return QStringLiteral("separate");
    case Choice::Installed: return QStringLiteral("installed");
    case Choice::Skipped: return QStringLiteral("skipped");
    case Choice::None: break;
    }
    return {};
}

HermesSetup::Choice HermesSetup::savedChoice() {
    const QString v = QSettings().value(kChoiceKey).toString();
    for (Choice c : {Choice::UseExisting, Choice::Custom, Choice::Separate, Choice::Installed, Choice::Skipped})
        if (v == choiceName(c)) return c;
    return Choice::None;
}

QStringList HermesSetup::dataMarkers() {
    return {QStringLiteral("config.yaml"), QStringLiteral(".env"), QStringLiteral("state.db"),
            QStringLiteral("skills"), QStringLiteral("sessions"), QStringLiteral("auth.json")};
}

bool HermesSetup::needsSetup() { return savedChoice() == Choice::None; }

void HermesSetup::setRunExecutable(const QString &path) { g_runExecutable = path.trimmed(); }
QString HermesSetup::runExecutable() { return g_runExecutable; }

bool HermesSetup::executableResolves(const Environment &env) {
    auto resolves = [](const QString &exe) {
        return !exe.isEmpty() && executableProblem(exe).isEmpty();
    };
    // --hermes PATH wins for this run: every Hermes process Consiglio starts
    // (agent, CLI, config writes) uses it, so readiness checks must see it too.
    const QString runExe = runExecutable();
    if (!runExe.isEmpty()) return resolves(runExe);
    const QString explicitExe = launchExecutable();
    if (!explicitExe.isEmpty()) return resolves(explicitExe);
    return detect(env, 0).executableFound();
}

QString HermesSetup::executableProblem(const QString &exe) {
    const QString t = exe.trimmed();
    if (t.isEmpty()) return QObject::tr("no executable path was given.");
    if (t.contains(QLatin1Char('/')) || t.contains(QLatin1Char('\\'))) {
        const QFileInfo fi(t);
        if (!fi.exists()) return QObject::tr("“%1” does not exist.").arg(t);
        if (!fi.isFile()) return QObject::tr("“%1” is not a file.").arg(t);
        if (!fi.isExecutable()) return QObject::tr("“%1” isn't executable.").arg(t);
        return {};
    }
    // A bare name ("hermes") is looked up on PATH.
    if (QStandardPaths::findExecutable(t).isEmpty())
        return QObject::tr("No executable named “%1” was found on PATH.").arg(t);
    return {};
}

bool HermesSetup::shouldPrompt(const Environment &env) {
    if (!env.sandboxRoot.isEmpty()) return !executableResolves(env);
    if (needsSetup()) return true;
    return !executableResolves(env);
}

void HermesSetup::saveChoice(Choice choice, const QString &customExecutable, const QString &separateRoot) {
    QSettings s;
    s.setValue(kChoiceKey, choiceName(choice));
    if (choice == Choice::Custom) s.setValue(kExecutableKey, customExecutable.trimmed());
    else if (choice == Choice::UseExisting || choice == Choice::Installed || choice == Choice::Separate)
        s.remove(kExecutableKey);   // automatic resolution: nothing pinned
    if (choice == Choice::Separate) s.setValue(kSeparateKey, separateRoot);
    else s.remove(kSeparateKey);
}

void HermesSetup::reset() {
    QSettings s;
    s.remove(kChoiceKey);
    s.remove(kSeparateKey);
}

QString HermesSetup::separateRoot() {
    if (savedChoice() != Choice::Separate) return {};
    return QSettings().value(kSeparateKey).toString();
}

QString HermesSetup::separateHermesHome(const QString &root) { return QDir(root).filePath(".hermes"); }

QStringList HermesSetup::separateExecutableCandidates(const QString &root, bool windows) {
    const QString home = separateHermesHome(root);
    if (windows) return {join(home, "bin/hermes.exe"), join(home, "bin/hermes.cmd")};
    return {join(root, ".local/bin/hermes"), join(home, "hermes-agent/.hermes/bin/hermes"),
            join(home, "hermes-agent/venv/bin/hermes")};
}

QString HermesSetup::defaultSeparateRoot() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
        .filePath(QStringLiteral("hermes-separate"));
}

bool HermesSetup::separateInstallSupported(const Environment &env) {
    // The Windows installer always prepends its bin folder to the user PATH,
    // which would change which `hermes` existing terminals run.
    return !env.windows;
}

QString HermesSetup::launchExecutable() {
    // An explicit path (Settings, or "use a different hermes") always wins.
    const QString override = QSettings().value(kExecutableKey).toString().trimmed();
    if (!override.isEmpty()) return override;
    if (savedChoice() == Choice::Separate) {
        const QString root = separateRoot();
#ifdef Q_OS_WIN
        const bool win = true;
#else
        const bool win = false;
#endif
        for (const QString &p : separateExecutableCandidates(root, win))
            if (QFileInfo::exists(p)) return p;
        return separateExecutableCandidates(root, win).first();
    }
    return {};   // automatic resolution: $HERMES_BIN, PATH, standard folders
}

QProcessEnvironment HermesSetup::processEnvironment(QProcessEnvironment base) {
    // Only the separate copy gets its own HERMES_HOME; an existing Hermes
    // keeps whatever environment the user already has.
    const QString root = separateRoot();
    if (savedChoice() == Choice::Separate && !root.isEmpty()
        && QSettings().value(kExecutableKey).toString().trimmed().isEmpty())
        base.insert(QStringLiteral("HERMES_HOME"), separateHermesHome(root));
    // If the user chose not to include the API keys found in their
    // environment, keep those names out of every Hermes process we start.
    if (!includeExistingKeys()) {
        for (const QString &name : QSettings().value(kExcludedKeysKey).toStringList())
            if (!name.isEmpty()) base.remove(name);
    }
    // Sandbox: Hermes children get their own HOME inside the sandbox too, so
    // anything Hermes itself writes to ~/.local/bin or ~/.config (its launcher
    // shims) stays inside the throwaway folder instead of the real home.
    const QString sandboxRoot = qEnvironmentVariable("CONSIGLIO_SANDBOX").trimmed();
    if (!sandboxRoot.isEmpty() && QDir::isAbsolutePath(sandboxRoot))
        base.insert(QStringLiteral("HOME"), sandboxRoot);
    return base;
}

QStringList HermesSetup::apiKeyNamesIn(const QProcessEnvironment &env) {
    QStringList names;
    for (const QString &name : env.keys())
        if (looksLikeApiKeyName(name)) names << name;
    names.sort();
    return names;
}

QString HermesSetup::providerForKeyName(const QString &name) {
    static const QHash<QString, QString> known = {
        {QStringLiteral("OPENAI_API_KEY"), QStringLiteral("openai")},
        {QStringLiteral("OPENROUTER_API_KEY"), QStringLiteral("openrouter")},
        {QStringLiteral("ANTHROPIC_API_KEY"), QStringLiteral("anthropic")},
        {QStringLiteral("GEMINI_API_KEY"), QStringLiteral("gemini")},
        {QStringLiteral("GOOGLE_API_KEY"), QStringLiteral("gemini")},
        {QStringLiteral("DEEPSEEK_API_KEY"), QStringLiteral("deepseek")},
        {QStringLiteral("XAI_API_KEY"), QStringLiteral("xai")},
        {QStringLiteral("MISTRAL_API_KEY"), QStringLiteral("mistral")},
        {QStringLiteral("GROQ_API_KEY"), QStringLiteral("groq")},
        {QStringLiteral("TOGETHER_API_KEY"), QStringLiteral("together")},
        {QStringLiteral("FIREWORKS_API_KEY"), QStringLiteral("fireworks")},
        {QStringLiteral("PERPLEXITY_API_KEY"), QStringLiteral("perplexity")},
        {QStringLiteral("COHERE_API_KEY"), QStringLiteral("cohere")},
        {QStringLiteral("AZURE_OPENAI_API_KEY"), QStringLiteral("azure")},
        {QStringLiteral("HF_TOKEN"), QStringLiteral("huggingface")},
        {QStringLiteral("HUGGINGFACE_API_KEY"), QStringLiteral("huggingface")},
        {QStringLiteral("NOUS_API_KEY"), QStringLiteral("nous")},
    };
    const QString key = name.trimmed().toUpper();
    if (known.contains(key)) return known.value(key);
    // A provider we don't know by name: MYPROV_API_KEY → "myprov".
    QString base = key;
    for (const char *suffix : {"_API_KEY", "_KEY", "_TOKEN", "_SECRET"}) {
        const QString s = QLatin1String(suffix);
        if (base.endsWith(s)) { base.chop(s.size()); break; }
    }
    return base.toLower();
}

bool HermesSetup::includeExistingKeys() {
    const QVariant v = QSettings().value(kIncludeKeysKey);
    return v.isValid() ? v.toBool() : true;
}

void HermesSetup::saveIncludeExistingKeys(bool include, const QStringList &excludedKeyNames) {
    QSettings s;
    s.setValue(kIncludeKeysKey, include);
    if (include) s.remove(kExcludedKeysKey);
    else s.setValue(kExcludedKeysKey, excludedKeyNames);
}

bool HermesSetup::includeExistingInSeparate(const Environment &env, const Detection &existing,
                                            const QString &separateRoot, QString *error) {
    const QString dstHome = separateHermesHome(separateRoot);
    if (!QDir().mkpath(dstHome)) {
        if (error) *error = QObject::tr("Couldn't create %1.").arg(dstHome);
        return false;
    }
    const QString srcEnv = QDir(existing.dataDir).filePath(QStringLiteral(".env"));
    if (QFileInfo::exists(srcEnv)) {
        QFile in(srcEnv);
        QFile out(QDir(dstHome).filePath(QStringLiteral(".env")));
        if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (error) *error = QObject::tr("Couldn't copy the API keys file (.env) into the new copy.");
            return false;
        }
        out.write(in.readAll());
        out.close();
        QFile::setPermissions(out.fileName(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    QList<QPair<QString, QString>> settings;
    if (!existing.provider.isEmpty()) settings.append({QStringLiteral("model.provider"), existing.provider});
    if (!existing.modelBaseUrl.isEmpty()) settings.append({QStringLiteral("model.base_url"), existing.modelBaseUrl});
    if (!existing.modelDefault.isEmpty()) settings.append({QStringLiteral("model.default"), existing.modelDefault});
    if (settings.isEmpty()) return true;
    QString exe;
    for (const QString &p : separateExecutableCandidates(separateRoot, env.windows))
        if (QFileInfo::exists(p)) { exe = p; break; }
    if (exe.isEmpty()) {
        if (error) *error = QObject::tr("The new copy's hermes executable wasn't found, so its provider settings "
                                        "were not written.");
        return false;
    }
    QProcessEnvironment pe = processEnvironment();
    pe.insert(QStringLiteral("HERMES_HOME"), dstHome);
    for (const auto &kv : settings) {
        QProcess p;
        p.setProcessEnvironment(pe);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(exe, {QStringLiteral("config"), QStringLiteral("set"), kv.first, kv.second});
        if (!p.waitForFinished(15000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            if (error) *error = QObject::tr("Couldn't set %1 on the new copy: %2")
                                    .arg(kv.first, QString::fromUtf8(p.readAll()).trimmed());
            return false;
        }
    }
    return true;
}

namespace {
// Refuse to run when any Hermes is already there: the official installer
// would update/overwrite it. Checked by the dialog first; this is the
// last line of defence inside the script itself.
QString existingHermesGuard() {
    // Only real Hermes counts: the user's data (config, keys, sessions,
    // skills, login) or a hermes executable. Leftovers of an unfinished
    // install don't, so a retry can finish it.
    return QStringLiteral(
        "found=''\n"
        "data=''\n"
        "exe=''\n"
        "for d in \"${HERMES_HOME:-$HOME/.hermes}\" \"$HOME/.hermes\"; do\n"
        "  for m in config.yaml .env state.db skills sessions auth.json; do\n"
        "    [ -e \"$d/$m\" ] && data=\"$d/$m\"\n"
        "  done\n"
        "  for m in hermes-agent/.hermes/bin/hermes hermes-agent/venv/bin/hermes bin/hermes; do\n"
        "    [ -e \"$d/$m\" ] && exe=\"$d/$m\"\n"
        "  done\n"
        "done\n"
        "[ -e \"$HOME/.local/bin/hermes\" ] && exe=\"$HOME/.local/bin/hermes\"\n"
        "if [ -n \"${HERMES_BIN:-}\" ] && [ -x \"$HERMES_BIN\" ]; then exe=\"$HERMES_BIN\"; fi\n"
        "[ -x /usr/local/bin/hermes ] && exe=/usr/local/bin/hermes\n"
        "[ -x /opt/homebrew/bin/hermes ] && exe=/opt/homebrew/bin/hermes\n"
        "command -v hermes >/dev/null 2>&1 && exe=$(command -v hermes)\n"
        "found=\"$data\"\n"
        "if [ -z \"$found\" ] && [ -n \"$exe\" ]; then\n"
        // A launcher that doesn't run, with none of the user's data, is what an
        // install that failed part-way leaves behind; running the installer
        // again finishes it. Anything that runs is an existing Hermes.
        "  if \"$exe\" --version >/dev/null 2>&1; then found=\"$exe\"; fi\n"
        "fi\n"
        "if [ -n \"$found\" ]; then\n"
        "  hint \"A Hermes is already installed here ($found). Consiglio never installs over an existing Hermes; "
        "use it as it is instead.\"\n"
        "  exit 3\n"
        "fi\n");
}
// The separate copy must land in an empty spot of its own.
QString separateTargetGuard() {
    return QStringLiteral(
        "if [ -e \"$HERMES_HOME/hermes-agent\" ] || [ -e \"$HERMES_HOME/config.yaml\" ] || [ -e \"$HOME/.local/bin/hermes\" ]; then\n"
        "  hint \"$HERMES_HOME already holds a Hermes. Consiglio never installs over one; choose an "
        "empty folder.\"\n"
        "  exit 3\n"
        "fi\n");
}

// Download the official installer, then run it. A temp file rather than a
// pipe, so a failed download is reported as such instead of bash reading an
// empty script. `prefix` runs first (exports for a separate copy).
QString inAppInstallScript(const QString &prefix, const QString &installerArgs) {
    // Prerequisites first, with the command that installs them on this
    // system: a stock desktop often lacks curl and git, and the installer
    // would only say "git is required". A "consiglio-hint:" line becomes the
    // dialog's status message.
    QString s = QStringLiteral(
        "set -u\n"
        "%HINT%"
        "%GUARD%"
        "missing=''\n"
        "command -v curl >/dev/null 2>&1 || missing=\"$missing curl\"\n"
        "command -v bash >/dev/null 2>&1 || missing=\"$missing bash\"\n"
        "[ \"$(uname -s)\" = Darwin ] || command -v git >/dev/null 2>&1 || missing=\"$missing git\"\n"
        "if [ -n \"$missing\" ]; then\n"
        "  list=$(echo $missing | sed 's/ /, /g; s/, \\([^,]*\\)$/ and \\1/')\n"
        "  [ -n \"$list\" ] || list=\"${missing# }\"\n"
        "  if command -v apt-get >/dev/null 2>&1; then cmd=\"sudo apt install$missing\"\n"
        "  elif command -v dnf >/dev/null 2>&1; then cmd=\"sudo dnf install$missing\"\n"
        "  elif command -v pacman >/dev/null 2>&1; then cmd=\"sudo pacman -S$missing\"\n"
        "  elif command -v zypper >/dev/null 2>&1; then cmd=\"sudo zypper install$missing\"\n"
        "  elif command -v brew >/dev/null 2>&1; then cmd=\"brew install$missing\"\n"
        "  else cmd=\"install$missing with your package manager\"; fi\n"
        "  hint \"The Hermes installer needs $list, not installed on this computer yet. Run this in a terminal "
        "(or your software center), then click Try again:  $cmd\"\n"
        "  exit 127\n"
        "fi\n");
    // "consiglio-hint:" on stderr for the in-app log; also into
    // $CONSIGLIO_HINT_FILE when a terminal run set one, so the dialog can
    // show it without reading the terminal.
    const QString hintFn = QStringLiteral(
        "hint() { echo \"consiglio-hint: $*\" >&2; [ -z \"${CONSIGLIO_HINT_FILE:-}\" ] || "
        "printf '%s\\n' \"$*\" > \"$CONSIGLIO_HINT_FILE\"; }\n");
    s.replace(QStringLiteral("%HINT%"), hintFn);
    // Separate copy: exports first, then the guard checks the copy's own home.
    if (!prefix.isEmpty()) {
        s.replace(QStringLiteral("%GUARD%"), prefix + QStringLiteral("\n") + separateTargetGuard());
    } else {
        s.replace(QStringLiteral("%GUARD%"), existingHermesGuard());
    }
    s += QStringLiteral(
        "tmp=$(mktemp \"${TMPDIR:-/tmp}/hermes-install.XXXXXX\") || exit 1\n"
        "trap 'rm -f \"$tmp\"' EXIT\n"
        "echo \"consiglio: downloading %1\"\n"
        "curl -fsSL %2 -o \"$tmp\" || { hint 'Could not download the Hermes installer from "
        "hermes-agent.nousresearch.com. Check the internet connection, then click Try again.'; exit 90; }\n"
        "bash \"$tmp\" %3\n")
        .arg(QString::fromLatin1(HermesSetup::kInstallShUrl), HermesSetup::shellQuote(QLatin1String(HermesSetup::kInstallShUrl)),
             installerArgs);
    return s;
}
} // namespace

QString HermesSetup::shellQuote(const QString &s) {
    QString q = s;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

HermesSetup::InstallCommand HermesSetup::officialInstall(const Environment &env) {
    InstallCommand c;
    c.hermesHome = dataDirCandidates(env).isEmpty() ? QString() : dataDirCandidates(env).first();
    if (env.windows) {
        const QString cmd = QStringLiteral("iex (irm %1)").arg(QLatin1String(kInstallPs1Url));
        c.windowsArgv = QStringList{QStringLiteral("powershell.exe"), QStringLiteral("-NoProfile"), QStringLiteral("-NoExit"),
                                    QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"), QStringLiteral("-Command"), cmd};
        c.display = cmd;
    } else {
        // The terminal run is the same checked script, without
        // --non-interactive so the installer's setup questions are asked.
        c.posixScript = inAppInstallScript(QString(), QString());
        c.inAppScript = inAppInstallScript(QString(), QStringLiteral("--non-interactive"));
        c.inAppDisplay = QStringLiteral("curl -fsSL %1 -o install.sh\nbash install.sh --non-interactive")
                             .arg(QLatin1String(kInstallShUrl));
        c.display = QStringLiteral("curl -fsSL %1 | bash").arg(QLatin1String(kInstallShUrl));
    }
    return c;
}

HermesSetup::InstallCommand HermesSetup::separateInstall(const Environment &env, const QString &root) {
    InstallCommand c;
    const QString home = separateHermesHome(root);
    const QString dir = QDir(home).filePath("hermes-agent");
    c.hermesHome = home;
    if (env.windows) return c;   // not supported: see separateInstallSupported()
    // HOME is pointed at the separate root too, so the installer's launcher
    // (~/.local/bin/hermes), tool store and shell-profile edits land there
    // instead of in the user's real home.
    c.posixScript = inAppInstallScript(
        QStringLiteral("mkdir -p %1 && export HOME=%1 HERMES_HOME=%2 || exit 1").arg(shellQuote(root), shellQuote(home)),
        QStringLiteral("--dir %1 --hermes-home %2").arg(shellQuote(dir), shellQuote(home)));
    c.inAppScript = inAppInstallScript(
        QStringLiteral("mkdir -p %1 && export HOME=%1 HERMES_HOME=%2 || exit 1").arg(shellQuote(root), shellQuote(home)),
        QStringLiteral("--dir %1 --hermes-home %2 --non-interactive").arg(shellQuote(dir), shellQuote(home)));
    c.inAppDisplay = QStringLiteral("HOME=%1 HERMES_HOME=%2 \\\n  bash install.sh --dir %3 --hermes-home %2 --non-interactive")
                         .arg(shellQuote(root), shellQuote(home), shellQuote(dir));
    c.display = QStringLiteral("HOME=%1 HERMES_HOME=%2 \\\n  curl -fsSL %3 | bash -s -- --dir %4 --hermes-home %2")
                    .arg(shellQuote(root), shellQuote(home), QLatin1String(kInstallShUrl), shellQuote(dir));
    return c;
}
