#pragma once

#include <QList>
#include <QMap>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <functional>

// A model server on this machine (or the LAN) that speaks the OpenAI API:
// Ollama, LM Studio, a llama.cpp server, vLLM, LocalAI… Hermes talks to all
// of them through its own "custom" provider; Consiglio only finds one, proves
// it answers GET <base>/models, and hands Hermes three settings.
namespace LocalProvider {

struct Preset {
    QString id;        // "ollama", "lmstudio", "llamacpp", "custom"
    QString name;
    QString baseUrl;   // "" for custom
    QString hint;      // how to start it
};
QList<Preset> presets();

// "localhost:11434" → "http://localhost:11434/v1"; strips a pasted
// "/models" or "/chat/completions" and trailing slashes. "" + error when it
// isn't an http(s) URL.
QString normalizeBaseUrl(const QString &input, QString *error = nullptr);

enum class ProbeError { None, BadUrl, Refused, Timeout, NotFound, Unauthorized, NotOpenAi, NoModels, Http, Network };

struct ProbeResult {
    QString baseUrl;
    QStringList models;
    // Context window each model is served with, when the server says
    // (vLLM: max_model_len; llama.cpp: meta.n_ctx). 0 = unknown.
    QMap<QString, qint64> contextLengths;
    qint64 contextLength(const QString &model) const { return contextLengths.value(model, 0); }
    ProbeError error = ProbeError::None;
    int httpStatus = 0;
    QString message;    // human, specific; "" on success
    bool ok() const { return error == ProbeError::None; }
};

// GET <baseUrl>/models (async). `done` runs once on the context's thread.
void probe(const QString &baseUrl, QObject *context, std::function<void(const ProbeResult &)> done,
           int timeoutMs = 4000);
// Probe every preset at once; results in preset order (custom omitted).
void detect(QObject *context, std::function<void(const QList<ProbeResult> &)> done, int timeoutMs = 2500);

// The settings that point Hermes at it (key, value), in write order.
QList<QPair<QString, QString>> hermesSettings(const QString &baseUrl, const QString &model);

// Hermes refuses models served with a smaller window than this.
constexpr qint64 kHermesMinContext = 64000;

} // namespace LocalProvider
