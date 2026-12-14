#include "localprovider.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSharedPointer>
#include <QTimer>
#include <QUrl>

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
    QObject::connect(reply, &QNetworkReply::finished, context, [reply, nam, base, timedOut, done]() {
        const ProbeResult r = interpret(base, reply, *timedOut);
        reply->deleteLater();
        nam->deleteLater();
        done(r);
    });
}

void detect(QObject *context, std::function<void(const QList<ProbeResult> &)> done, int timeoutMs) {
    QStringList urls;
    for (const Preset &p : presets()) if (!p.baseUrl.isEmpty()) urls << p.baseUrl;
    auto results = QSharedPointer<QList<ProbeResult>>::create();
    auto pending = QSharedPointer<int>::create(urls.size());
    results->reserve(urls.size());
    for (int i = 0; i < urls.size(); ++i) results->append(ProbeResult());
    for (int i = 0; i < urls.size(); ++i) {
        probe(urls[i], context, [results, pending, i, done](const ProbeResult &r) {
            (*results)[i] = r;
            if (--*pending == 0) done(*results);
        }, timeoutMs);
    }
}

QList<QPair<QString, QString>> hermesSettings(const QString &baseUrl, const QString &model) {
    return {
        {QStringLiteral("model.provider"), QStringLiteral("custom")},
        {QStringLiteral("model.base_url"), baseUrl},
        {QStringLiteral("model.default"), model},
    };
}

} // namespace LocalProvider
