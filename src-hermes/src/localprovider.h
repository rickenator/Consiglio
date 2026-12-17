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
    // Models the server reports as loaded right now (Ollama /api/ps). Empty
    // when the server has no such concept. Picking one of these as the
    // default avoids waiting for a cold model load.
    QStringList runningModels;
    // Context window each model is served with, when the server says
    // (vLLM: max_model_len; llama.cpp: meta.n_ctx; Ollama /api/ps:
    // context_length). 0 = unknown.
    QMap<QString, qint64> contextLengths;
    qint64 contextLength(const QString &model) const { return contextLengths.value(model, 0); }
    // Running models first, then the rest, order otherwise preserved.
    QStringList orderedModels() const {
        QStringList out = runningModels;
        for (const QString &m : models) if (!out.contains(m)) out << m;
        return out;
    }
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

// Ports local OpenAI-compatible servers commonly listen on (Ollama, LM
// Studio, llama.cpp, vLLM, TensorFold's 8888, and the usual 8081/8084 ports
// on a LAN box). Kept short so a /24 sweep stays bounded.
QList<quint16> candidatePorts();

// One snapshot of a network interface's IPv4 address, so host-list building is
// testable without depending on the machine's real interfaces.
struct ScanInterface {
    QString name;
    QString address;
    int prefixLength = 24;
    bool up = true;
    bool running = true;
    bool loopback = false;
    bool pointToPoint = false;
};
// Virtual / bridge / tunnel interface names that must not add their subnets to
// the LAN sweep (Docker, podman, libvirt, CNI, Kubernetes, VPNs, VM NAT, …).
bool isVirtualInterfaceName(const QString &name);
// IPv4 hosts to scan for a set of interfaces: loopback first, then this
// machine's own non-loopback IPv4s, then one /24 per real attached interface
// (own addresses and loopback omitted from the subnet sweep). Virtual/bridge
// interfaces are skipped; the result is bounded.
QStringList lanHostsFor(const QList<ScanInterface> &interfaces, QStringList *ownAddresses = nullptr);
// This machine's own non-loopback, non-link-local IPv4 addresses on real
// (non-virtual) interfaces, plus loopback handled separately by callers.
QStringList ownAddresses();

// IPv4 hosts to scan: loopback (127.0.0.1), this machine's own interface
// addresses, and the subnets this computer is directly attached to (one /24
// per real interface, virtual/bridge interfaces excluded, bounded).
QStringList lanHosts();
// TCP-connect each host on each port, then GET /v1/models from whatever
// answered. `done` gets the servers that answered as OpenAI-compatible (ok)
// or with no models loaded; nothing for a closed port or a plain web server.
void probeHosts(const QStringList &hosts, const QList<quint16> &ports, QObject *context,
                std::function<void(const QList<ProbeResult> &)> done, int timeoutMs = 500);
// Same sweep, but onResult fires for each server as its /v1/models answer
// arrives, before the final done list.
void probeHostsStream(const QStringList &hosts, const QList<quint16> &ports, QObject *context,
                      std::function<void(const ProbeResult &)> onResult,
                      std::function<void(const QList<ProbeResult> &)> done, int timeoutMs = 500);
// Result of an all-sources scan. `lanComplete` is false when the safety cap
// fired before the /24 sweep finished; the partial results are still valid,
// and late results still arrive via detectAllWithState's lateDone.
struct DetectOutcome {
    QList<ProbeResult> results;
    bool lanComplete = true;   // LAN sweep (TCP + /v1/models) truly finished
    bool lanTimedOut = false;  // the safety cap fired before it finished
};

struct DetectOptions {
    int localTimeoutMs = 2500;
    int lanTimeoutMs = 500;
    // 0 = adaptive default: bounded worst-case for the full sweep, with a
    // generous margin so a normal sweep finishes well before the cap.
    int lanCapMs = 0;
    // Empty = discover this computer's attached /24s / candidatePorts().
    // Tests (and embedders) can inject explicit targets.
    QStringList lanHosts;
    QList<quint16> lanPorts;
    bool includeLocal = true;   // also probe this computer's preset URLs
    std::function<void(const QList<ProbeResult> &)> progress;
};

// detect() on this computer plus probeHosts() on the LAN, joined (servers
// with models first, then ones with no models; never duplicates). When
// progress is set it receives the combined results found so far as each
// loopback/LAN answer lands (local results first, promptly).
void detectAll(QObject *context, std::function<void(const QList<ProbeResult> &)> done,
               int localTimeoutMs = 2500, int lanTimeoutMs = 500,
               std::function<void(const QList<ProbeResult> &)> progress = {});
// Full-state variant: `done` reports whether the LAN sweep completed, and
// partial results are never discarded when the cap fires. If the sweep
// completes after a timed-out `done`, `lateDone` fires with the complete
// set (and lanComplete=true).
void detectAllWithState(QObject *context, std::function<void(const DetectOutcome &)> done,
                        const DetectOptions &options = DetectOptions{},
                        std::function<void(const DetectOutcome &)> lateDone = {});

// Servers the user has checked/used or that Hermes currently points at,
// persisted in QSettings (sandbox-safe), newest first, deduplicated. Returns
// normalized base URLs (with /v1).
QStringList rememberedEndpoints();
void rememberEndpoint(const QString &baseUrl);

// The settings that point Hermes at it (key, value), in write order.
QList<QPair<QString, QString>> hermesSettings(const QString &baseUrl, const QString &model);

// Hermes refuses models served with a smaller window than this.
constexpr qint64 kHermesMinContext = 64000;

} // namespace LocalProvider
