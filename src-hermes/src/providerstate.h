#pragma once

#include <QHash>
#include <QList>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <functional>

#include "hermesconfig.h"

class AcpClient;
class QWidget;

// Canonical identity of a provider/model choice, independent of which surface
// produced it (ACP configOptions, Hermes config.yaml, a discovered local
// server, or an alias).  The raw provider:model / custom:<name>:<model> value
// stays in rawId so the UI can always send exactly what Hermes expects; the
// friendly label is derived deterministically (Provider · Model @ endpoint).
struct ModelRef {
    QString providerId;       // canonical provider id: "custom", "openrouter", "fake", …
    QString providerName;     // friendly provider name: "lefty", "OpenRouter", "Custom endpoint"
    QString modelId;          // model id (without provider prefix)
    QString friendlyModel;    // display name when the agent gave a nicer one
    QString friendlyLabel;    // whole friendly label when the agent already gave "Provider · Model"
    QString baseUrl;          // normalized OpenAI-compatible endpoint, may be empty
    qint64 contextLength = 0; // 0 = unknown
    QString scope;            // "session" or "hermes-default"
    QString rawId;            // original ACP/config value ("custom:lefty:model", "fake/large", …)
    QString alias;            // alias key when resolved through model_aliases
    QString resolvedRaw;      // the target the alias resolved to
    bool valid = false;

    bool isCustomProvider() const { return providerId == QLatin1String("custom"); }
    QString label() const;
    QString tooltip() const;
    QString key() const;
    bool sameIdentity(const ModelRef &other) const { return key() == other.key(); }
    bool empty() const { return !valid || (providerId.isEmpty() && modelId.isEmpty() && baseUrl.isEmpty()); }
};
Q_DECLARE_METATYPE(ModelRef)

// Shared provider/model state for every Consiglio surface.
//
// Two scopes are kept distinct and labelled everywhere:
//   Session       — this tab's ACP session model (toolbar picker / /model dialog)
//   Hermes default— model.provider/base_url/default/context_length in config.yaml
//                   (Use This Model, Configure Provider, Local Model, Configuration
//                    Set, Config Versions restore)
//
// Panels observe this object and act through two paths:
//   switchSessionModel(client, ref)   — session only; never rewrites config/history
//   applyHermesDefault(ref, source)   — confirm + backup + config write + one
//                                       propagation signal for every surface
class ProviderState : public QObject {
    Q_OBJECT
public:
    static ProviderState &instance();

    // ── Pure parsing / canonical helpers (also used directly by tests) ────
    static ModelRef parseValue(const QString &value, const QString &name = QString(),
                               const QString &group = QString(),
                               const QMap<QString, QString> &customProviders = {},
                               const QMap<QString, QString> &aliases = {});
    static QString labelFor(const ModelRef &ref);
    static QString tooltipFor(const ModelRef &ref);
    static QString canonicalKey(const ModelRef &ref);
    static QList<ModelRef> dedupeChoices(const QList<ModelRef> &refs);

    // ── Config catalogue (custom_providers names + model_aliases) ─────────
    QMap<QString, QString> customProviders() const;
    QMap<QString, QString> modelAliases() const;
    void reloadConfigCatalog();
    ModelRef parseChoice(const QString &value, const QString &name = QString(),
                         const QString &group = QString());
    ModelRef fromEndpoint(const QString &baseUrl, const QString &model, qint64 contextLength = 0);
    ModelRef fromConfig(const QString &provider, const QString &baseUrl, const QString &model,
                        qint64 contextLength = 0);
    QString customProviderForUrl(const QString &baseUrl) const;

    // ── Hermes default (config.yaml) ───────────────────────────────────────
    ModelRef globalDefault() const { return m_global; }
    bool globalKnown() const { return m_globalKnown; }
    QString globalDisplayLine() const;
    // Non-blocking warning when config.yaml's model.default is not offered by
    // the configured provider/base_url (alias target or another custom
    // provider's model list says it belongs elsewhere). Empty = consistent.
    QString globalMismatchWarning() const;
    // Read model.* from Hermes config and refresh displays only.
    void refreshGlobal(QObject *context = nullptr, std::function<void()> done = {});
    // Detect a config change made elsewhere (restore, Configuration Set,
    // /model --global), refresh the cache and emit the one apply consequence.
    void reloadAndNotifyApplied(const QString &source, QObject *context = nullptr);
    // The single global write path: validate -> HermesConfig::apply (confirm,
    // backup, history) -> update state -> emit globalDefaultApplied(source).
    void applyHermesDefault(const ModelRef &ref, const QString &source, QWidget *parent,
                            std::function<void(const HermesConfig::Result &)> done = {});
    // Record an already-written global default (or a dialog that emitted its
    // legacy applied signal). Returns true when it emitted the consequence.
    bool noteGlobalApplied(const ModelRef &ref, const QString &source);
    QString lastAppliedSource() const { return m_lastAppliedSource; }
    // The exact confirm wording for a global default change: applies-to scope
    // plus what happens to the active session (idle switches/new session; busy
    // keeps current until turn ends).
    QString confirmAppliesTo(const ModelRef &ref) const;

    // ── Host / remote scope ────────────────────────────────────────────────
    bool isRemoteHost() const;
    QString activeHostName() const;
    QString activeHostId() const;
    bool canWriteLocalConfig() const { return !isRemoteHost(); }
    void refreshHost();

    // ── Session model per AcpClient/tab ────────────────────────────────────
    static QString sessionKey(const AcpClient *client);
    ModelRef sessionModel(AcpClient *client) const;
    QList<ModelRef> choicesForClient(AcpClient *client);
    void syncSession(AcpClient *client, const QString &source = QString());
    bool switchSessionModel(AcpClient *client, const ModelRef &ref, QString *error = nullptr);
    void clearSession(AcpClient *client);
    // The active tab's client (for the confirm wording "Current session: stays
    // on X / will switch to Y" matching what will actually happen).
    void setActiveClient(AcpClient *client);
    AcpClient *activeClient() const { return m_activeClient; }

    // Testing helper: forget cached host/global/session state.
    void resetForTest();

signals:
    void globalDefaultChanged();
    void globalDefaultApplied(const QString &source);
    void sessionModelChanged(const QString &clientKey);
    void sessionModelFailed(const QString &clientKey, const QString &message);
    void hostChanged();

private:
    ProviderState();
    void ensureCatalogFresh() const;
    void setCatalogFromFile() const;
    void setGlobalInternal(const ModelRef &ref, const QString &source, bool emitApplied);
    void updateMismatchWarning();
    ModelRef findOptionModel(AcpClient *client) const;
    QString findModelOptionId(AcpClient *client) const;

    mutable QMap<QString, QString> m_customProviders;
    mutable QMap<QString, QStringList> m_providerModels;
    mutable QMap<QString, QString> m_aliases;
    mutable QString m_catalogPath;
    mutable qint64 m_catalogMtime = -1;
    mutable qint64 m_catalogSize = -1;

    ModelRef m_global;
    bool m_globalKnown = false;
    QString m_mismatchWarning;
    QString m_lastAppliedSource;
    QString m_lastAppliedKey;
    qint64 m_lastAppliedMs = 0;
    AcpClient *m_activeClient = nullptr;

    QHash<QString, ModelRef> m_sessions;
    QSet<QString> m_trackedClients;
    QString m_hostId;
    bool m_remote = false;
    bool m_hostInitialized = false;
};
