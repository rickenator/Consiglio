#include <QTcpSocket>
#include <QProcessEnvironment>
#include "appsandbox.h"
#include "localmodel.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTextStream>

namespace {

const char *kTag = "b12833";
const char *kModelRepo = "Qwen/Qwen2.5-0.5B-Instruct-GGUF";
const char *kModelFile = "qwen2.5-0.5b-instruct-q4_k_m.gguf";
// Verified on 2026-11-28 from the artefacts themselves (the tarball's own
// executable reports "build 12833, commit 31b1752ed").
const char *kModelSha = "74a4da8c9fdbcd15bd1f6d01d621410d31c6fc00986f5eb687824e7b93d7a9db";
const char *kServerSha = "92627825b3d5bf50f47d140019bf71b3ba2bcfe67b6ff1b541fb9c49c31588cd";
const int kPort = 8791;
// Hermes refuses a window below 64,000 tokens (agent/model_metadata.py:
// MINIMUM_CONTEXT_LENGTH). The server therefore serves 64K even though this
// tiny model was trained on 32K; that is a deliberate trade for a chain check,
// not a claim of quality. KV cache for 0.5B at 64K is a few hundred MB.
const int kContext = 65536;

bool runCmd(const QString &program, const QStringList &args, QString *output, QString *error,
            int timeoutMs = 300000) {
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.start(program, args);
    if (!p.waitForStarted(10000)) {
        if (error) *error = QObject::tr("couldn't start %1: %2").arg(program, p.errorString());
        return false;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(2000);
        if (error) *error = QObject::tr("%1 timed out").arg(program);
        return false;
    }
    if (output) *output = QString::fromUtf8(p.readAllStandardOutput());
    if (p.exitCode() != 0) {
        if (error) {
            const QString stderrText = QString::fromUtf8(p.readAllStandardError()).trimmed();
            *error = stderrText.isEmpty()
                         ? QObject::tr("%1 exited with code %2").arg(program).arg(p.exitCode())
                         : stderrText;
        }
        return false;
    }
    return true;
}

QString userConfigHome() {
    if (AppSandbox::isActive()) return QDir(AppSandbox::root()).filePath(QStringLiteral("config"));
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
}

}  // namespace

// ─── Identity ─────────────────────────────────────────────────────────────

QString LocalModel::modelName() { return QStringLiteral("qwen2.5-0.5b-instruct"); }
QString LocalModel::serverTag() { return QString::fromLatin1(kTag); }
QString LocalModel::modelSha256() { return QString::fromLatin1(kModelSha); }
QString LocalModel::serverSha256() { return QString::fromLatin1(kServerSha); }

QString LocalModel::modelUrl() {
    return QStringLiteral("https://huggingface.co/%1/resolve/main/%2")
        .arg(QString::fromLatin1(kModelRepo), QString::fromLatin1(kModelFile));
}

QString LocalModel::serverUrl() {
    return QStringLiteral("https://github.com/ggml-org/llama.cpp/releases/download/%1/"
                          "llama-%1-bin-ubuntu-x64.tar.gz")
        .arg(QString::fromLatin1(kTag));
}

QString LocalModel::host() { return QStringLiteral("127.0.0.1"); }
int LocalModel::port() { return kPort; }
int LocalModel::contextLength() { return kContext; }
QString LocalModel::baseUrl() { return QStringLiteral("http://%1:%2/v1").arg(host()).arg(kPort); }

QString LocalModel::dir() {
    // A sandbox keeps everything it downloads inside itself.
    if (AppSandbox::isActive()) return QDir(AppSandbox::root()).filePath(QStringLiteral("localmodel"));
    const QString data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return QDir(data.isEmpty() ? QDir::homePath() : data).filePath(QStringLiteral("localmodel"));
}

QString LocalModel::modelFile() { return QDir(dir()).filePath(QString::fromLatin1(kModelFile)); }

QString LocalModel::serverBinary() {
    // Ours first, always: the flags and the ABI have to match the build this
    // version was tested against. An arbitrary llama-server on PATH is a
    // different vintage (one real crash: an older build aborted on --jinja),
    // so a system binary is used only when the user names it explicitly.
    const QString override = qEnvironmentVariable("CONSIGLIO_LLAMA_SERVER").trimmed();
    if (!override.isEmpty() && QFileInfo::exists(override)) return override;
    const QString ours = QDir(dir()).filePath(
        QStringLiteral("server/llama-%1/llama-server").arg(QString::fromLatin1(kTag)));
    if (QFileInfo::exists(ours)) return ours;
    return QString();
}

QString LocalModel::unitName() { return QStringLiteral("consiglio-llamacpp"); }

QString LocalModel::unitPath() {
    return QDir(userConfigHome()).filePath(QStringLiteral("systemd/user/%1.service").arg(unitName()));
}

QString LocalModel::unitFileContents() {
    const QString server = serverBinary();
    const QString serverDir = QFileInfo(server).absolutePath();
    // Loopback only; one context; CPU. `--jinja` so the model's own chat
    // template is used, which is what the OpenAI endpoint needs.
    return QStringLiteral(
               "[Unit]\n"
               "Description=Consiglio local model (%1)\n"
               "After=default.target\n\n"
               "[Service]\n"
               "Type=simple\n"
               "Environment=LD_LIBRARY_PATH=%2\n"
               "ExecStart=%3 -m %4 -c %7 --host %5 --port %6 --jinja\n"
               "Restart=on-failure\n"
               "RestartSec=2\n\n"
               "[Install]\n"
               "WantedBy=default.target\n")
        .arg(modelName(), serverDir, server, modelFile(), host())
        .arg(port())
        .arg(kContext);
}

QList<QStringList> LocalModel::hermesConfigCommands() {
    // The endpoint is just an OpenAI-compatible local server: Hermes' own
    // "custom" provider. No key is written anywhere.
    return {
        {QStringLiteral("config"), QStringLiteral("set"), QStringLiteral("model.provider"),
         QStringLiteral("custom")},
        {QStringLiteral("config"), QStringLiteral("set"), QStringLiteral("model.base_url"), baseUrl()},
        {QStringLiteral("config"), QStringLiteral("set"), QStringLiteral("model.default"), modelName()},
        {QStringLiteral("config"), QStringLiteral("set"), QStringLiteral("model.context_length"),
         QString::number(kContext)},
    };
}

QString pidFile() { return QDir(LocalModel::dir()).filePath(QStringLiteral("server.pid")); }

bool userSystemdAvailable() {
    QProcess p;
    p.start(QStringLiteral("systemctl"), {QStringLiteral("--user"), QStringLiteral("show-environment")});
    return p.waitForFinished(5000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

qint64 childPid() {
    QFile f(pidFile());
    if (!f.open(QIODevice::ReadOnly)) return 0;
    return QString::fromUtf8(f.readAll()).trimmed().toLongLong();
}

bool childRunning() {
    const qint64 pid = childPid();
    if (pid <= 0) return false;
    QFile cmd(QStringLiteral("/proc/%1/cmdline").arg(pid));
    if (!cmd.open(QIODevice::ReadOnly)) return false;
    return cmd.readAll().contains("llama-server");
}

// Something already listening on our port?
bool portBusy() {
    QTcpSocket sock;
    sock.connectToHost(LocalModel::host(), quint16(kPort));
    const bool busy = sock.waitForConnected(700);
    sock.abort();
    return busy;
}

bool healthy() {
    QProcess curl;
    curl.start(QStringLiteral("curl"),
               {QStringLiteral("-fsS"), QStringLiteral("-m"), QStringLiteral("2"),
                QStringLiteral("http://%1:%2/health").arg(LocalModel::host()).arg(LocalModel::port())});
    return curl.waitForFinished(4000) && curl.exitCode() == 0;
}

// ─── Status ───────────────────────────────────────────────────────────────

LocalModelStatus LocalModel::status() {
    LocalModelStatus s;
    s.serverPath = serverBinary();
    s.serverKnown = !s.serverPath.isEmpty();
    s.serverInstalled = s.serverKnown && s.serverPath.startsWith(dir());
    s.modelInstalled = QFileInfo::exists(modelFile());
    // Running: systemctl --user is-active, quietly. A missing unit is "no".
    QProcess p;
    p.start(QStringLiteral("systemctl"),
            {QStringLiteral("--user"), QStringLiteral("is-active"), unitName()});
    if (p.waitForFinished(5000)) {
        s.running = QString::fromUtf8(p.readAllStandardOutput()).trimmed()
                    == QLatin1String("active");
    }
    if (!s.running && childRunning() && healthy()) s.running = true;
    if (!s.serverKnown) {
        s.detail = QObject::tr("No llama.cpp server yet.");
    } else if (!s.modelInstalled) {
        s.detail = QObject::tr("Server found, model not downloaded yet.");
    } else if (s.running) {
        s.detail = QObject::tr("Running on %1.").arg(baseUrl());
    } else {
        s.detail = QObject::tr("Installed, stopped.");
    }
    return s;
}

// ─── Downloads ────────────────────────────────────────────────────────────

bool LocalModel::sha256Matches(const QString &path, const QString &expectedHex) {
    if (expectedHex.trimmed().isEmpty()) return QFileInfo::exists(path);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) return false;
    return QString::fromLatin1(hash.result().toHex()) == expectedHex.trimmed().toLower();
}

bool LocalModel::downloadTo(const QString &url, const QString &dest, const QString &sha256Hex,
                            QString *error, const std::function<void(const QString &)> &progress) {
    const QString partial = dest + QStringLiteral(".part");
    QDir().mkpath(QFileInfo(dest).absolutePath());
    if (QFileInfo::exists(dest) && sha256Matches(dest, sha256Hex)) {
        if (progress) progress(QObject::tr("Already downloaded: %1").arg(QFileInfo(dest).fileName()));
        return true;
    }
    if (progress) progress(QObject::tr("Downloading %1…").arg(QFileInfo(dest).fileName()));
    // curl is the downloader on every platform Consiglio builds for; argv only.
    QString out;
    if (!runCmd(QStringLiteral("curl"),
                {QStringLiteral("-fL"), QStringLiteral("--retry"), QStringLiteral("3"),
                 QStringLiteral("--connect-timeout"), QStringLiteral("15"),
                 QStringLiteral("-o"), partial, url},
                &out, error, 30 * 60 * 1000)) {
        QFile::remove(partial);
        return false;
    }
    if (progress) progress(QObject::tr("Verifying %1…").arg(QFileInfo(dest).fileName()));
    if (!sha256Matches(partial, sha256Hex)) {
        QFile::remove(partial);
        if (error) {
            *error = QObject::tr("Checksum mismatch for %1; the download was discarded.")
                         .arg(QFileInfo(dest).fileName());
        }
        return false;
    }
    QFile::remove(dest);
    if (!QFile::rename(partial, dest)) {
        if (error) *error = QObject::tr("Couldn't move %1 into place.").arg(dest);
        return false;
    }
    return true;
}

bool LocalModel::installServer(QString *error, const std::function<void(const QString &)> &progress) {
    if (!serverBinary().isEmpty()) {
        if (progress) progress(QObject::tr("Using %1").arg(serverBinary()));
        return true;
    }
    const QString tarball = QDir(dir()).filePath(QStringLiteral("llama-cpp.tar.gz"));
    if (!downloadTo(serverUrl(), tarball, serverSha256(), error, progress)) return false;
    QDir().mkpath(QDir(dir()).filePath(QStringLiteral("server")));
    if (progress) progress(QObject::tr("Unpacking the server…"));
    if (!runCmd(QStringLiteral("tar"),
                {QStringLiteral("xzf"), tarball, QStringLiteral("-C"),
                 QDir(dir()).filePath(QStringLiteral("server"))},
                nullptr, error)) {
        return false;
    }
    QFile::remove(tarball);
    if (serverBinary().isEmpty()) {
        if (error) *error = QObject::tr("The archive didn't contain a llama-server binary.");
        return false;
    }
    return true;
}

bool LocalModel::installModel(QString *error, const std::function<void(const QString &)> &progress) {
    if (progress) {
        progress(QObject::tr("Downloading %1 (about 470 MB, once)…")
                     .arg(QString::fromLatin1(kModelFile)));
    }
    return downloadTo(modelUrl(), modelFile(), modelSha256(), error, progress);
}

// ─── Service ──────────────────────────────────────────────────────────────

bool LocalModel::start(QString *error) {
    if (serverBinary().isEmpty() || !QFileInfo::exists(modelFile())) {
        if (error) *error = QObject::tr("Install the server and the model first.");
        return false;
    }
    if (healthy()) return true;
    if (portBusy()) {
        if (error) *error = QObject::tr("Port %1 on this computer is already used by another program, so the local "
                                        "model can't start there. Stop that program, or connect the server you "
                                        "already run from Settings › Model Provider.").arg(kPort);
        return false;
    }
    if (!userSystemdAvailable()) {
        // No systemd user session (containers, WSL, minimal installs): run the
        // server as a background process instead.
        const QString server = serverBinary();
        QProcess proc;
        proc.setProgram(server);
        proc.setArguments({QStringLiteral("-m"), modelFile(), QStringLiteral("-c"), QString::number(kContext),
                           QStringLiteral("--host"), host(), QStringLiteral("--port"), QString::number(port()),
                           QStringLiteral("--jinja")});
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("LD_LIBRARY_PATH"), QFileInfo(server).absolutePath());
        proc.setProcessEnvironment(env);
        proc.setStandardOutputFile(QDir(dir()).filePath(QStringLiteral("server.log")));
        proc.setStandardErrorFile(QDir(dir()).filePath(QStringLiteral("server.log")), QIODevice::Append);
        qint64 pid = 0;
        if (!proc.startDetached(&pid)) {
            if (error) *error = QObject::tr("Couldn't start %1: %2").arg(server, proc.errorString());
            return false;
        }
        QFile pf(pidFile());
        if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) pf.write(QByteArray::number(pid));
        pf.close();
        for (int i = 0; i < 120; ++i) {
            if (healthy()) return true;
            if (!childRunning()) break;
            QProcess::execute(QStringLiteral("sleep"), {QStringLiteral("1")});
        }
        if (error) *error = QObject::tr("The server didn't become ready; see %1.")
                                .arg(QDir(dir()).filePath(QStringLiteral("server.log")));
        return false;
    }
    QDir().mkpath(QFileInfo(unitPath()).absolutePath());
    QFile f(unitPath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QObject::tr("Couldn't write %1").arg(unitPath());
        return false;
    }
    QTextStream(&f) << unitFileContents();
    f.close();

    QString out;
    if (!runCmd(QStringLiteral("systemctl"), {QStringLiteral("--user"), QStringLiteral("daemon-reload")},
                &out, error))
        return false;
    if (!runCmd(QStringLiteral("systemctl"),
                {QStringLiteral("--user"), QStringLiteral("enable"), QStringLiteral("--now"), unitName()},
                &out, error))
        return false;
    // Wait for the health endpoint: "the unit started" is not "the model loaded".
    for (int i = 0; i < 120; ++i) {
        QProcess curl;
        curl.start(QStringLiteral("curl"),
                   {QStringLiteral("-fsS"), QStringLiteral("-m"), QStringLiteral("2"),
                    QStringLiteral("http://%1:%2/health").arg(LocalModel::host()).arg(LocalModel::port())});
        if (curl.waitForFinished(4000) && curl.exitCode() == 0) return true;
        QProcess::execute(QStringLiteral("sleep"), {QStringLiteral("1")});
    }
    if (error) {
        *error = QObject::tr("The server started but never became healthy; see "
                             "`journalctl --user -u %1`.").arg(unitName());
    }
    return false;
}

bool LocalModel::stop(QString *error) {
    if (childRunning()) {
        QProcess::execute(QStringLiteral("kill"), {QString::number(childPid())});
        for (int i = 0; i < 50 && childRunning(); ++i)
            QProcess::execute(QStringLiteral("sleep"), {QStringLiteral("0.1")});
        if (childRunning()) QProcess::execute(QStringLiteral("kill"), {QStringLiteral("-9"), QString::number(childPid())});
    }
    QFile::remove(pidFile());
    if (!userSystemdAvailable()) return true;
    QString out;
    runCmd(QStringLiteral("systemctl"),
           {QStringLiteral("--user"), QStringLiteral("disable"), QStringLiteral("--now"), unitName()},
           &out, error);
    return true;   // already stopped is not an error
}

void LocalModel::remove() {
    stop(nullptr);
    QFile::remove(unitPath());
    QProcess::execute(QStringLiteral("systemctl"),
                      {QStringLiteral("--user"), QStringLiteral("daemon-reload")});
    QDir(dir()).removeRecursively();
}

// ─── Point Hermes at it ───────────────────────────────────────────────────

QList<QPair<QString, QString>> LocalModel::hermesSettings() {
    QList<QPair<QString, QString>> out;
    for (const QStringList &c : hermesConfigCommands())
        if (c.size() == 4) out.append({c.at(2), c.at(3)});
    return out;
}

bool LocalModel::supported() {
#if defined(Q_OS_LINUX) && (defined(__x86_64__) || defined(_M_X64))
    return true;   // without a systemd user session the server runs as a background process
#else
    return false;
#endif
}
