#include "localprovider.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QNetworkInterface>
#include <QPointer>
#include <QSettings>
#include <QSharedPointer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

#include <algorithm>

#ifdef Q_OS_UNIX
#include <sys/resource.h>
#endif

namespace LocalProvider {

QList<Preset> presets() {
    return {
        {QStringLiteral("ollama"), QStringLiteral("Ollama"), QStringLiteral("http://127.0.0.1:11434/v1"),
         QObject::tr("Install from ollama.com, then run “ollama pull qwen2.5” (any model works).")},
        {QStringLiteral("lmstudio"), QStringLiteral("LM Studio"), QStringLiteral("http://127.0.0.1:1234/v1"),
         QObject::tr("In LM Studio, load a model and turn on the local server (Developer tab).")},
        {QStringLiteral("llamacpp"), QObject::tr("llama.cpp server"), QStringLiteral("http://127.0.0.1:8080/v1"),
         QObject::tr("Run “llama-server -m model.gguf --port 8080”.")},
        {QStringLiteral("custom"), QObject::tr("Other (OpenAI-compatible URL)"), QString(),
         QObject::tr("Any server with an OpenAI-style /v1/models endpoint: vLLM, LocalAI, a LAN box…")},
    };
}

QString normalizeBaseUrl(const QString &input, QString *error) {
    QString s = input.trimmed();
    if (s.isEmpty()) {
        if (error) *error = QObject::tr("Enter the server's address, e.g. http://127.0.0.1:11434/v1");
        return QString();
    }
    if (!s.contains(QLatin1String("://"))) s.prepend(QStringLiteral("http://"));
    QUrl url(s, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()
        || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        if (error) *error = QObject::tr("“%1” isn't an http:// or https:// address.").arg(input.trimmed());
        return QString();
    }
    QString path = url.path();
    for (const char *tail : {"/chat/completions", "/completions", "/models"}) {
        if (path.endsWith(QLatin1String(tail))) path.chop(int(qstrlen(tail)));
    }
    while (path.endsWith(QLatin1Char('/'))) path.chop(1);
    if (path.isEmpty()) path = QStringLiteral("/v1");
    url.setPath(path);
    url.setQuery(QString());
    url.setFragment(QString());
    return url.toString();
}

namespace {

bool isLoopbackOrLan(const QUrl &url) {
    const QString host = url.host();
    if (host == QLatin1String("localhost")) return true;
    QHostAddress a(host);
    if (a.isNull()) return false;
    return a.isLoopback() || a.isInSubnet(QHostAddress(QStringLiteral("10.0.0.0")), 8)
        || a.isInSubnet(QHostAddress(QStringLiteral("172.16.0.0")), 12)
        || a.isInSubnet(QHostAddress(QStringLiteral("192.168.0.0")), 16);
}

ProbeResult interpret(const QString &base, QNetworkReply *reply, bool timedOut) {
    ProbeResult r;
    r.baseUrl = base;
    const QUrl url(base);
    const QString where = url.host() + (url.port() > 0 ? QStringLiteral(":%1").arg(url.port()) : QString());
    r.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (timedOut) {
        r.error = ProbeError::Timeout;
        r.message = QObject::tr("No answer from %1 (timed out). Is the server running and reachable?").arg(where);
        return r;
    }
    if (r.httpStatus == 0) {
        switch (reply->error()) {
        case QNetworkReply::ConnectionRefusedError:
            r.error = ProbeError::Refused;
            r.message = QObject::tr("Nothing is listening on %1. Start the server, or check the port.").arg(where);
            break;
        case QNetworkReply::HostNotFoundError:
            r.error = ProbeError::Network;
            r.message = QObject::tr("Couldn't find the host “%1”.").arg(url.host());
            break;
        default:
            r.error = ProbeError::Network;
            r.message = QObject::tr("Couldn't reach %1: %2").arg(where, reply->errorString());
        }
        return r;
    }
    if (r.httpStatus == 404) {
        r.error = ProbeError::NotFound;
        r.message = url.path().endsWith(QLatin1String("/v1"))
            ? QObject::tr("%1 answered, but has no /models endpoint (HTTP 404). Is it an OpenAI-compatible server?").arg(where)
            : QObject::tr("%1 answered, but %2/models doesn't exist (HTTP 404). Most servers need /v1 at the end "
                          "of the address.").arg(where, url.path());
        return r;
    }
    if (r.httpStatus == 401 || r.httpStatus == 403) {
        r.error = ProbeError::Unauthorized;
        r.message = QObject::tr("%1 wants an API key (HTTP %2). Consiglio only connects keyless local servers; "
                                "use Configure Provider… for one that needs a key.").arg(where).arg(r.httpStatus);
        return r;
    }
    if (r.httpStatus < 200 || r.httpStatus >= 300) {
        r.error = ProbeError::Http;
        r.message = QObject::tr("%1 answered with HTTP %2.").arg(where).arg(r.httpStatus);
        return r;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll(), &pe);
    const QJsonValue data = doc.isObject() ? doc.object().value(QStringLiteral("data")) : QJsonValue();
    if (pe.error != QJsonParseError::NoError || !data.isArray()) {
        r.error = ProbeError::NotOpenAi;
        r.message = QObject::tr("%1 answered, but not like an OpenAI-compatible server (no model list at "
                                "%2/models).").arg(where, url.path());
        return r;
    }
    for (const QJsonValue &m : data.toArray()) {
        const QJsonObject o = m.toObject();
        const QString id = o.value(QStringLiteral("id")).toString();
        if (!id.isEmpty() && !r.models.contains(id)) r.models << id;
        if (!id.isEmpty()) {
            qint64 ctx = qint64(o.value(QStringLiteral("max_model_len")).toDouble(0));
            if (ctx <= 0) ctx = qint64(o.value(QStringLiteral("context_length")).toDouble(0));
            if (ctx <= 0) ctx = qint64(o.value(QStringLiteral("meta")).toObject().value(QStringLiteral("n_ctx")).toDouble(0));
            if (ctx > 0) r.contextLengths.insert(id, ctx);
        }
    }
    if (r.models.isEmpty()) {
        r.error = ProbeError::NoModels;
        r.message = QObject::tr("%1 is running but has no models loaded. Load or pull one, then check again.").arg(where);
    }
    return r;
}

} // namespace

void probe(const QString &baseUrl, QObject *context, std::function<void(const ProbeResult &)> done, int timeoutMs) {
    QString error;
    const QString base = normalizeBaseUrl(baseUrl, &error);
    if (base.isEmpty()) {
        ProbeResult r;
        r.baseUrl = baseUrl;
        r.error = ProbeError::BadUrl;
        r.message = error;
        QTimer::singleShot(0, context, [done, r]() { done(r); });
        return;
    }
    auto *nam = new QNetworkAccessManager(context);
    QUrl url(base + QStringLiteral("/models"));
    if (isLoopbackOrLan(url)) nam->setProxy(QNetworkProxy::NoProxy);   // never send local traffic through a proxy
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply *reply = nam->get(req);
    auto timedOut = QSharedPointer<bool>::create(false);
    auto *timer = new QTimer(reply);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, reply, [reply, timedOut]() {
        *timedOut = true;
        reply->abort();
    });
    timer->start(timeoutMs);
    QObject::connect(reply, &QNetworkReply::finished, context, [reply, nam, base, timedOut, done, context]() {
        ProbeResult r = interpret(base, reply, *timedOut);
        reply->deleteLater();
        if (!r.ok()) {
            nam->deleteLater();
            done(r);
            return;
        }
        // Ollama-only: /api/ps names the models that are loaded (and the
        // context each runs with). Other servers answer 404 and that is fine.
        // This runs after /v1/models so a non-server never gets a second probe.
        QUrl psUrl(base);
        psUrl.setPath(QStringLiteral("/api/ps"));
        psUrl.setQuery(QString());
        QNetworkRequest psReq(psUrl);
        psReq.setRawHeader("Accept", "application/json");
        QNetworkReply *ps = nam->get(psReq);
        auto psTimedOut = QSharedPointer<bool>::create(false);
        auto *psTimer = new QTimer(ps);
        psTimer->setSingleShot(true);
        QObject::connect(psTimer, &QTimer::timeout, ps, [ps, psTimedOut]() {
            *psTimedOut = true;
            ps->abort();
        });
        psTimer->start(1500);
        QObject::connect(ps, &QNetworkReply::finished, context, [ps, nam, r, psTimedOut, done]() mutable {
            if (!*psTimedOut && ps->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
                QJsonParseError pe;
                const QJsonDocument doc = QJsonDocument::fromJson(ps->readAll(), &pe);
                if (pe.error == QJsonParseError::NoError && doc.isObject()) {
                    auto norm = [](const QString &n) {
                        QString s = n;
                        if (s.endsWith(QLatin1String(":latest"))) s.chop(7);
                        return s;
                    };
                    for (const QJsonValue &v : doc.object().value(QStringLiteral("models")).toArray()) {
                        const QJsonObject o = v.toObject();
                        QString name = o.value(QStringLiteral("name")).toString();
                        if (name.isEmpty()) name = o.value(QStringLiteral("model")).toString();
                        if (name.isEmpty()) continue;
                        for (const QString &m : r.models) {
                            if (m != name && norm(m) != norm(name)) continue;
                            if (!r.runningModels.contains(m)) r.runningModels << m;
                            const qint64 ctx = qint64(o.value(QStringLiteral("context_length")).toDouble(0));
                            if (ctx > 0 && !r.contextLengths.contains(m)) r.contextLengths.insert(m, ctx);
                        }
                    }
                }
            }
            ps->deleteLater();
            nam->deleteLater();
            done(r);
        });
    });
}

void detect(QObject *context, std::function<void(const QList<ProbeResult> &)> done, int timeoutMs) {
    QStringList urls;
    for (const Preset &p : presets()) if (!p.baseUrl.isEmpty()) urls << p.baseUrl;
    auto results = QSharedPointer<QList<ProbeResult>>::create();
    auto pending = QSharedPointer<int>::create(urls.size());
    results->reserve(urls.size());
    for (int i = 0; i < urls.size(); ++i) results->append(ProbeResult());
    if (urls.isEmpty()) {
        QTimer::singleShot(0, context, [done, results]() { done(*results); });
        return;
    }
    for (int i = 0; i < urls.size(); ++i) {
        probe(urls[i], context, [results, pending, i, done](const ProbeResult &r) {
            (*results)[i] = r;
            if (--*pending == 0) done(*results);
        }, timeoutMs);
    }
}

QList<quint16> candidatePorts() {
    return {11434, 1234, 8080, 8000, 8081, 8084, 8888, 11435};
}

QStringList lanHosts() {
    QStringList own, out;
    QList<QPair<quint32, int>> nets;
    for (const QNetworkInterface &iface : QNetworkInterface::allInterfaces()) {
        const auto f = iface.flags();
        if (!(f & QNetworkInterface::IsUp) || !(f & QNetworkInterface::IsRunning)) continue;
        if (f & QNetworkInterface::IsLoopBack) continue;
        if (f & QNetworkInterface::IsPointToPoint) continue;
        for (const QNetworkAddressEntry &e : iface.addressEntries()) {
            if (e.ip().protocol() != QAbstractSocket::IPv4Protocol) continue;
            if (e.ip().isLoopback() || e.ip().isLinkLocal()) continue;
            own << e.ip().toString();
            int prefix = e.prefixLength();
            if (prefix <= 0 || prefix > 32) prefix = 24;
            const quint32 ip = e.ip().toIPv4Address();
            if (prefix < 24) {
                // a big subnet (a /16 docker bridge, say): sweep only the /24
                // this computer sits in, never 65,000 addresses.
                nets.append({ip & 0xFFFFFF00u, 24});
            } else {
                const quint32 mask = prefix == 32 ? 0xFFFFFFFFu : ~((1u << (32 - prefix)) - 1);
                nets.append({ip & mask, prefix});
            }
        }
    }
    for (const auto &net : nets) {
        const int prefix = net.second;
        const quint32 mask = prefix == 32 ? 0xFFFFFFFFu : ~((1u << (32 - prefix)) - 1);
        const quint32 first = net.first;
        const quint32 last = first | ~mask;
        for (quint32 h = first + 1; h < last; ++h) {
            const QString s = QHostAddress(h).toString();
            if (own.contains(s) || out.contains(s)) continue;
            out << s;
        }
    }
    return out;
}

namespace {

// A /24 x 8 candidate ports is 2032 TCP connects. At 128 concurrent sockets
// with a 500 ms connect timeout the worst case was 16 waves (~8 s), which
// raced and lost against the old hard cap and silently discarded reachable
// servers. 512 concurrent sockets keeps the worst case to 4 waves (~2 s,
// well inside the adaptive cap) while staying under the common 1024-fd limit.
constexpr int kScanConcurrency = 512;

// Stay safely under the process's open-file limit (macOS often has a soft
// limit of 256, Linux 1024): leave headroom for HTTP probes and the app.
int scanConcurrency()
{
#ifdef Q_OS_UNIX
    struct rlimit rl;
    if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
        const int usable = int(qMin<rlim_t>(rl.rlim_cur, rlim_t(4096))) - 128;
        return qBound(64, usable, kScanConcurrency);
    }
#endif
    return kScanConcurrency;
}

// TCP connect sweep: only hosts that accept a connection on one of the ports
// are worth an HTTP request, so a silent host costs one failed SYN, not a
// full HTTP timeout. `opened` fires as soon as a port connects so HTTP probes
// can start immediately instead of waiting for the whole sweep.
class PortScan : public QObject {
public:
    PortScan(const QStringList &hosts, const QList<quint16> &ports, int timeoutMs, QObject *parent)
        : QObject(parent), m_timeout(timeoutMs), m_concurrency(scanConcurrency()) {
        for (const QString &h : hosts)
            for (quint16 p : ports) m_todo.append({h, p});
    }
    void start() { pump(); }
    std::function<void(const QString &host, quint16 port)> opened;
    std::function<void(const QList<QPair<QString, quint16>> &)> finished;

private:
    void pump() {
        while (m_active < m_concurrency && !m_todo.isEmpty()) {
            const auto target = m_todo.takeFirst();
            auto *sock = new QTcpSocket(this);
            auto settled = QSharedPointer<bool>::create(false);
            ++m_active;
            auto settle = [this, sock, settled](bool connected, const QString &host, quint16 port) {
                if (*settled) return;
                *settled = true;
                if (connected) {
                    m_open.append({host, port});
                    if (opened) opened(host, port);
                }
                sock->abort();
                sock->deleteLater();
                --m_active;
                pump();
            };
            connect(sock, &QTcpSocket::connected, this, [settle, target]() { settle(true, target.first, target.second); });
            connect(sock, &QAbstractSocket::errorOccurred, this, [settle, target](QAbstractSocket::SocketError) { settle(false, target.first, target.second); });
            auto *timer = new QTimer(sock);
            timer->setSingleShot(true);
            connect(timer, &QTimer::timeout, this, [settle, target]() { settle(false, target.first, target.second); });
            timer->start(m_timeout);
            sock->connectToHost(QHostAddress(target.first), target.second);
        }
        if (m_todo.isEmpty() && m_active == 0 && !m_done) {
            m_done = true;
            if (finished) finished(m_open);
        }
    }

    int m_timeout = 500;
    int m_concurrency = kScanConcurrency;
    int m_active = 0;
    bool m_done = false;
    QList<QPair<QString, quint16>> m_todo;
    QList<QPair<QString, quint16>> m_open;
};

} // namespace

void probeHostsStream(const QStringList &hosts, const QList<quint16> &ports, QObject *context,
                      std::function<void(const ProbeResult &)> onResult,
                      std::function<void(const QList<ProbeResult> &)> done, int timeoutMs) {
    // HTTP /v1/models probing starts as soon as each TCP port opens, so a
    // slow sweep over unreachable hosts can never hold a found server hostage
    // until the whole /24 has settled.
    struct State {
        int pendingHttp = 0;
        bool sweepDone = false;
        bool delivered = false;
        QList<ProbeResult> results;
        std::function<void(const ProbeResult &)> onResult;
        std::function<void(const QList<ProbeResult> &)> done;
        void maybeDone() {
            if (delivered || !sweepDone || pendingHttp > 0) return;
            delivered = true;
            if (done) done(results);
        }
    };
    auto st = QSharedPointer<State>::create();
    st->onResult = onResult;
    st->done = done;
    auto *scan = new PortScan(hosts, ports, timeoutMs, context);
    scan->opened = [st, context, timeoutMs](const QString &host, quint16 port) {
        const QString base = QStringLiteral("http://%1:%2/v1").arg(host).arg(port);
        ++st->pendingHttp;
        probe(base, context, [st](const ProbeResult &r) {
            if (r.ok() || r.error == ProbeError::NoModels) {
                st->results.append(r);
                if (st->onResult) st->onResult(r);
            }
            --st->pendingHttp;
            st->maybeDone();
        }, timeoutMs * 6);
    };
    scan->finished = [scan, st](const QList<QPair<QString, quint16>> &) {
        scan->deleteLater();
        st->sweepDone = true;
        st->maybeDone();
    };
    scan->start();
}

void probeHosts(const QStringList &hosts, const QList<quint16> &ports, QObject *context,
                std::function<void(const QList<ProbeResult> &)> done, int timeoutMs) {
    probeHostsStream(hosts, ports, context, {}, done, timeoutMs);
}

namespace {

// Worst-case time for `targets` TCP connects in waves of kScanConcurrency,
// plus the HTTP probe budget, plus margin. Floored so the default /24 sweep
// gets a generous 12 s safety net while a normal sweep finishes in a few
// seconds and completes immediately.
int defaultLanCapMs(qint64 targets, int lanTimeoutMs)
{
    const qint64 t = qMax(1, lanTimeoutMs);
    const qint64 concurrency = qMax(1, scanConcurrency());
    const qint64 waves = (targets + concurrency - 1) / concurrency;
    const qint64 sweepMs = waves * t;
    const qint64 httpMs = t * 6;
    return int(qBound<qint64>(12000, sweepMs + httpMs + 3000, 60000));
}

} // namespace

void detectAllWithState(QObject *context, std::function<void(const DetectOutcome &)> done,
                        const DetectOptions &options,
                        std::function<void(const DetectOutcome &)> lateDone) {
    const int localTimeoutMs = options.localTimeoutMs;
    const int lanTimeoutMs = options.lanTimeoutMs;
    QStringList urls;
    if (options.includeLocal)
        for (const Preset &p : presets()) if (!p.baseUrl.isEmpty()) urls << p.baseUrl;
    auto local = QSharedPointer<QList<ProbeResult>>::create();
    auto localReady = QSharedPointer<QList<bool>>::create();
    for (int i = 0; i < urls.size(); ++i) {
        local->append(ProbeResult());
        localReady->append(false);
    }
    auto lan = QSharedPointer<QList<ProbeResult>>::create();
    auto localDone = QSharedPointer<bool>::create(false);
    auto lanSettled = QSharedPointer<bool>::create(false);   // completed or timed out
    auto lanComplete = QSharedPointer<bool>::create(false);  // sweep truly completed
    auto lanTimedOut = QSharedPointer<bool>::create(false);
    auto delivered = QSharedPointer<bool>::create(false);
    auto lateDelivered = QSharedPointer<bool>::create(false);
    auto combine = [local, lan, localReady]() {
        QList<ProbeResult> out;
        for (int i = 0; i < local->size(); ++i) {
            if (!localReady->at(i)) continue;
            const ProbeResult &r = local->at(i);
            if (r.ok() || r.error == ProbeError::NoModels) out.append(r);
        }
        for (const ProbeResult &r : *lan) {
            if (!(r.ok() || r.error == ProbeError::NoModels)) continue;
            bool dup = false;
            for (const ProbeResult &x : out) if (x.baseUrl == r.baseUrl) { dup = true; break; }
            if (!dup) out.append(r);
        }
        // Servers that listed models first, then servers with none loaded.
        std::stable_partition(out.begin(), out.end(), [](const ProbeResult &r) { return r.ok(); });
        return out;
    };
    auto notifyProgress = [combine, options]() {
        if (options.progress) options.progress(combine());
    };
    auto makeOutcome = [combine, lanComplete, lanTimedOut]() {
        DetectOutcome o;
        o.results = combine();
        o.lanComplete = *lanComplete;
        o.lanTimedOut = *lanTimedOut;
        return o;
    };
    auto tryFinish = [delivered, localDone, lanSettled, makeOutcome, done]() {
        if (*delivered || !*localDone || !*lanSettled) return;
        *delivered = true;
        if (done) done(makeOutcome());
    };

    if (urls.isEmpty()) {
        *localDone = true;
        QTimer::singleShot(0, context, tryFinish);
    } else {
        auto localLeft = QSharedPointer<int>::create(urls.size());
        for (int i = 0; i < urls.size(); ++i) {
            probe(urls[i], context, [local, localReady, localLeft, localDone, i, tryFinish, notifyProgress](const ProbeResult &r) {
                (*local)[i] = r;
                (*localReady)[i] = true;
                notifyProgress();
                if (--*localLeft == 0) {
                    *localDone = true;
                    tryFinish();
                }
            }, localTimeoutMs);
        }
    }

    const QStringList hosts = options.lanHosts.isEmpty() ? lanHosts() : options.lanHosts;
    const QList<quint16> ports = options.lanPorts.isEmpty() ? candidatePorts() : options.lanPorts;
    if (hosts.isEmpty() || ports.isEmpty()) {
        *lanComplete = true;
        *lanSettled = true;
        QTimer::singleShot(0, context, tryFinish);
        return;
    }
    // Bound the LAN part: a slow or odd subnet must not hold the whole probe
    // (and the model list) hostage, but the cap must never discard results.
    // With 512 concurrent connects a /24 x 8 sweep settles in ~4 waves; the
    // adaptive cap only fires on a genuinely pathological network.
    const int capMs = options.lanCapMs > 0
        ? options.lanCapMs
        : defaultLanCapMs(qint64(hosts.size()) * qint64(ports.size()), lanTimeoutMs);
    QPointer<QTimer> capTimer = new QTimer(context);
    capTimer->setSingleShot(true);
    QObject::connect(capTimer, &QTimer::timeout, context, [capTimer, delivered, lanComplete, lanSettled,
                                                           lanTimedOut, tryFinish, notifyProgress]() {
        if (capTimer) capTimer->deleteLater();
        if (*lanComplete) return;
        *lanTimedOut = true;
        *lanSettled = true;
        notifyProgress();
        tryFinish();
    });
    capTimer->start(capMs);
    probeHostsStream(hosts, ports, context,
        [lan, notifyProgress](const ProbeResult &r) {
            // Keep collecting even after a timed-out partial outcome: late
            // results must never be silently dropped.
            lan->append(r);
            notifyProgress();
        },
        [capTimer, lanComplete, lanSettled, lanTimedOut, delivered, lateDelivered,
         tryFinish, makeOutcome, notifyProgress, lateDone, context](const QList<ProbeResult> &) {
            if (capTimer) {
                capTimer->stop();
                capTimer->deleteLater();
            }
            *lanComplete = true;
            *lanSettled = true;
            if (!*delivered) {
                tryFinish();
                return;
            }
            // We already reported a timed-out partial outcome; surface the
            // genuinely completed sweep to the caller as late results.
            if (*lanTimedOut && !*lateDelivered) {
                *lateDelivered = true;
                notifyProgress();
                if (lateDone) {
                    QTimer::singleShot(0, context, [makeOutcome, lateDone]() { lateDone(makeOutcome()); });
                }
            }
        }, lanTimeoutMs);
}

void detectAll(QObject *context, std::function<void(const QList<ProbeResult> &)> done,
               int localTimeoutMs, int lanTimeoutMs,
               std::function<void(const QList<ProbeResult> &)> progress) {
    DetectOptions opts;
    opts.localTimeoutMs = localTimeoutMs;
    opts.lanTimeoutMs = lanTimeoutMs;
    opts.progress = progress;
    detectAllWithState(context, [done](const DetectOutcome &o) {
        if (done) done(o.results);
    }, opts);
}

QStringList rememberedEndpoints() {
    QStringList out;
    const QStringList stored = QSettings().value(QStringLiteral("provider/rememberedEndpoints")).toStringList();
    for (const QString &s : stored) {
        QString error;
        const QString n = normalizeBaseUrl(s, &error);
        if (!n.isEmpty() && !out.contains(n)) out << n;
    }
    return out;
}

void rememberEndpoint(const QString &baseUrl) {
    QString error;
    const QString base = normalizeBaseUrl(baseUrl, &error);
    if (base.isEmpty()) return;
    QStringList list = rememberedEndpoints();
    list.removeAll(base);
    list.prepend(base);
    constexpr int kMaxRemembered = 8;
    while (list.size() > kMaxRemembered) list.removeLast();
    QSettings s;
    s.setValue(QStringLiteral("provider/rememberedEndpoints"), list);
    s.sync();
}

QList<QPair<QString, QString>> hermesSettings(const QString &baseUrl, const QString &model) {
    return {
        {QStringLiteral("model.provider"), QStringLiteral("custom")},
        {QStringLiteral("model.base_url"), baseUrl},
        {QStringLiteral("model.default"), model},
    };
}

} // namespace LocalProvider
