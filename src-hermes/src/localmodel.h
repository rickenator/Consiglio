#pragma once

#include <QString>
#include <QPair>
#include <QStringList>
#include <functional>

// A small, local model so the chain works before anyone has an LLM.
//
// Consiglio never chooses a hosted provider for the user. What it can do is
// remove the "there is nothing to send a prompt to" dead end: install a pinned
// llama.cpp CPU build and one small GGUF, run it as a user service on
// 127.0.0.1, and point the user's own Hermes at that endpoint with
// `hermes config set`. No keys, no accounts, no cloud.
//
// Everything is pinned: a specific llama.cpp tag and a specific model file,
// both verified by SHA-256 before use. Sizes are stated in the UI because this
// is a deliberate ~500 MB, once.
struct LocalModelStatus {
    bool serverKnown = false;   // an executable was found (installed or on PATH)
    bool serverInstalled = false;   // ours, under dir()
    bool modelInstalled = false;
    bool running = false;
    QString serverPath;
    QString modelPath;
    QString detail;             // one line for the UI
};

class LocalModel {
public:
    // Identity of what this build installs. Tests pin these strings.
    static QString modelName();          // "qwen2.5-0.5b-instruct"
    static QString modelUrl();
    static QString modelSha256();
    static QString serverUrl();
    static QString serverSha256();
    static QString serverTag();          // "b12833"
    // Where the model server listens (loopback only).
    static QString host();
    static int port();
    static QString baseUrl();            // http://127.0.0.1:8791/v1
    // The window the server is started with. Hermes requires >= 64,000.
    static int contextLength();

    static QString dir();
    static QString serverBinary();
    static QString modelFile();
    static QString unitName();           // "consiglio-llamacpp"
    static QString unitPath();

    static LocalModelStatus status();

    // Each step is idempotent and reports human-readable progress lines.
    static bool installServer(QString *error, const std::function<void(const QString &)> &progress = {});
    static bool installModel(QString *error, const std::function<void(const QString &)> &progress = {});
    static bool start(QString *error);
    static bool stop(QString *error);
    static void remove();

    // `hermes config set …` argv list that points Hermes at this endpoint.
    // Pure (no side effects) so the tests can pin it.
    static QList<QStringList> hermesConfigCommands();
    // The same settings as (key, value) pairs, for HermesConfig::apply, which
    // shows them, asks, and backs config.yaml up before writing.
    static QList<QPair<QString, QString>> hermesSettings();

    // The bundled server is a Linux x86_64 llama.cpp build run as a systemd
    // user service; elsewhere the page would only fail.
    static bool supported();

    // Helpers, exposed for tests.
    static bool sha256Matches(const QString &path, const QString &expectedHex);
    static QString unitFileContents();
    static bool downloadTo(const QString &url, const QString &dest, const QString &sha256Hex,
                           QString *error, const std::function<void(const QString &)> &progress = {});
};
