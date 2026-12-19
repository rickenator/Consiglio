#include "providerstate.h"

#include "acpclient.h"
#include "hostmanager.h"
#include "localprovider.h"

#include <QDateTime>
#include <QPointer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include <algorithm>

namespace {

const char kScopeSession[] = "session";
const char kScopeGlobal[] = "hermes-default";

QString normUrl(const QString &input) {
    if (input.trimmed().isEmpty()) return QString();
    return LocalProvider::normalizeBaseUrl(input);
}

QString stripQuotes(QString s) {
    s = s.trimmed();
    if (s.size() >= 2 && ((s.startsWith('"') && s.endsWith('"')) || (s.startsWith('\'') && s.endsWith('\''))))
        return s.mid(1, s.size() - 2);
    return s;
}

// First ':' outside single/double quotes (custom_providers names may contain
// colons, e.g. "lefty:8000":).
int keyColon(const QString &line) {
    QChar quote;
    for (int i = 0; i < line.size(); ++i) {
        const QChar c = line.at(i);
        if (!quote.isNull()) {
            if (c == quote) quote = QChar();
            continue;
        }
        if (c == '"' || c == '\'') { quote = c; continue; }
        if (c == QLatin1Char(':')) return i;
    }
    return -1;
}

// Small, dependency-free reader for the two maps Consiglio needs from
// config.yaml: custom_providers (name -> base_url) and model_aliases
// (alias -> provider:model).  Handles nested block maps, flat dotted keys and
// provider names containing dots or colons.
void parseConfigMaps(const QString &path, QMap<QString, QString> *custom, QMap<QString, QString> *aliases,
                     QMap<QString, QStringList> *providerModels = nullptr) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    enum class Block { None, Custom, Aliases } block = Block::None;
    int entryIndent = -1;   // indent of provider entries in the custom_providers block
    QString currentProvider;
    bool inModels = false;
    int modelsIndent = -1;
    int modelKeyIndent = -1;
    bool inNested = false;  // skipping an unknown nested block (reasoning_efforts, extra_body, ...)
    int nestedIndent = -1;

    auto addModel = [providerModels](const QString &provider, const QString &model) {
        if (!providerModels || provider.isEmpty() || model.isEmpty()) return;
        QStringList &list = (*providerModels)[provider];
        if (!list.contains(model)) list << model;
    };

    auto flatCustom = [custom](const QString &line) {
        const QString t = line.trimmed();
        const QString prefix = QStringLiteral("custom_providers.");
        if (!t.startsWith(prefix)) return false;
        const QString rest = t.mid(prefix.size());
        int cut = rest.indexOf(QStringLiteral(".base_url"));
        if (cut < 0) cut = rest.indexOf(QStringLiteral(".base-url"));
        if (cut < 0) cut = rest.indexOf(QLatin1String(":"));
        if (cut < 0) return false;
        const QString name = stripQuotes(rest.left(cut));
        int colon = line.indexOf(QLatin1Char(':'));
        while (colon >= 0 && line.mid(colon - 1, 1) == QLatin1String(".")) colon = line.indexOf(QLatin1Char(':'), colon + 1);
        QString value = line.mid(colon + 1).trimmed();
        if (name.isEmpty() || value.isEmpty()) return false;
        (*custom)[name] = stripQuotes(value);
        return true;
    };

    for (const QString &raw : lines) {
        QString line = raw;
        if (line.contains(QLatin1Char('\t'))) line.replace(QLatin1Char('\t'), QLatin1Char(' '));
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) continue;
        const int indent = line.size() - line.mid(line.indexOf(trimmed)).size();
        const int lead = line.indexOf(trimmed);

        if (lead == 0) {
            if (trimmed == QLatin1String("custom_providers:")) {
                block = Block::Custom;
                entryIndent = -1;
                currentProvider.clear();
                inModels = false;
                inNested = false;
                continue;
            }
            if (trimmed == QLatin1String("model_aliases:")) {
                block = Block::Aliases;
                entryIndent = -1;
                currentProvider.clear();
                inModels = false;
                inNested = false;
                continue;
            }
            if (flatCustom(trimmed)) {
                block = Block::None;
                continue;
            }
            if (trimmed.startsWith(QLatin1String("model_aliases."))) {
                const QString rest = trimmed.mid(QStringLiteral("model_aliases.").size());
                const int colon = rest.indexOf(QLatin1Char(':'));
                if (colon > 0) {
                    const QString key = stripQuotes(rest.left(colon));
                    const QString val = stripQuotes(rest.mid(colon + 1));
                    if (!key.isEmpty() && !val.isEmpty()) (*aliases)[key] = val;
                }
                block = Block::None;
                continue;
            }
            block = Block::None;
            continue;
        }

        if (block == Block::Aliases) {
            if (entryIndent < 0) entryIndent = indent;
            if (indent < entryIndent) {
                block = Block::None;
                continue;
            }
            const int colon = keyColon(trimmed);
            if (colon <= 0) continue;
            const QString key = stripQuotes(trimmed.left(colon));
            const QString val = stripQuotes(trimmed.mid(colon + 1));
            if (!key.isEmpty() && !val.isEmpty()) (*aliases)[key] = val;
            continue;
        }

        if (block != Block::Custom) continue;
        if (entryIndent < 0) entryIndent = indent;
        if (indent < entryIndent) {
            block = Block::None;
            inModels = false;
            inNested = false;
            continue;
        }
        if (inNested) {
            if (indent > nestedIndent) continue;
            inNested = false;
            nestedIndent = -1;
        }
        // Optional per-provider model catalogue: inline list, list items, or a
        // nested mapping (`models:\n  <model-id>:\n    context_length: ...`).
        if (inModels) {
            if (indent > modelsIndent) {
                if (trimmed.startsWith(QLatin1String("- "))) {
                    const QString item = stripQuotes(trimmed.mid(2).trimmed());
                    addModel(currentProvider, item);
                    modelKeyIndent = indent;
                    continue;
                }
                const int colon = keyColon(trimmed);
                if (colon <= 0) continue;
                const QString key = stripQuotes(trimmed.left(colon));
                // First-level keys under models: are model ids; deeper keys
                // (context_length, max_token, ...) belong to that model entry.
                if (modelKeyIndent < 0 || indent <= modelKeyIndent) {
                    addModel(currentProvider, key);
                    modelKeyIndent = indent;
                }
                continue;
            }
            inModels = false;
            modelKeyIndent = -1;
        }

        // List-form entry: "- name: lefty" at the entry indent. Nested list
        // items (reasoning_efforts etc.) are deeper and handled/skipped below.
        QString item = trimmed;
        bool listEntry = false;
        if (trimmed.startsWith(QLatin1String("- "))) {
            if (indent != entryIndent) continue;   // nested list item of an unknown section
            item = trimmed.mid(2).trimmed();
            listEntry = true;
            currentProvider.clear();
            inModels = false;
            inNested = false;
        }
        const int colon = keyColon(item);
        if (colon <= 0) continue;
        const QString key = stripQuotes(item.left(colon));
        const QString val = stripQuotes(item.mid(colon + 1));
        if (key == QLatin1String("models")) {
            if (val.isEmpty()) {
                inModels = true;
                modelsIndent = indent;
                modelKeyIndent = -1;
            } else {
                QString inner = val.trimmed();
                if (inner.startsWith('[') && inner.endsWith(']'))
                    inner = inner.mid(1, inner.size() - 2);
                for (const QString &part : inner.split(QLatin1Char(',')))
                    addModel(currentProvider, stripQuotes(part.trimmed()));
            }
            continue;
        }
        if (key == QLatin1String("model") && !val.isEmpty() && providerModels && !currentProvider.isEmpty()) {
            addModel(currentProvider, val);
            continue;
        }
        if (key == QLatin1String("base_url") || key == QLatin1String("base-url") || key == QLatin1String("url")) {
            if (!currentProvider.isEmpty() && !val.isEmpty()) (*custom)[currentProvider] = val;
            continue;
        }
        if (key == QLatin1String("name")) {
            if (!val.isEmpty()) currentProvider = val;
            continue;
        }
        if (val.isEmpty()) {
            // In list form, fields deeper than the entry are nested sections
            // (reasoning_efforts:, extra_body:, ...), not new provider names.
            // In block form a provider key sits exactly at entryIndent.
            if (indent == entryIndent || listEntry) {
                currentProvider = key;
                inModels = false;
                modelKeyIndent = -1;
            } else {
                inModels = false;
                inNested = true;
                nestedIndent = indent;
            }
            continue;
        }
        // One-line block form: "name: http://host:port/v1".
        if (val.startsWith(QLatin1String("http://")) || val.startsWith(QLatin1String("https://"))) {
            if (indent == entryIndent) {
                currentProvider = key;
                (*custom)[key] = val;
            }
            continue;
        }
        // A non-URL scalar at the entry indent is a block-form provider name;
        // deeper scalars (key_env, models_discovered, ...) are ignored.
        if (indent == entryIndent && !listEntry) currentProvider = key;
    }
}

QString providerNameForUrl(const QMap<QString, QString> &custom, const QString &baseUrl) {
    if (baseUrl.isEmpty()) return QString();
    const QString wanted = normUrl(baseUrl).toLower();
    for (auto it = custom.cbegin(); it != custom.cend(); ++it) {
        if (normUrl(it.value()).toLower() == wanted) return it.key();
    }
    return QString();
}

} // namespace

// ─── ModelRef formatting ──────────────────────────────────────────────────

QString ModelRef::label() const {
    QString base;
    if (!friendlyLabel.isEmpty()) {
        base = friendlyLabel;
    } else {
        QString prov = !providerName.isEmpty() ? providerName : providerId;
        QString mod = !friendlyModel.isEmpty() ? friendlyModel : modelId;
        if (mod.isEmpty()) mod = baseUrl;
        if (prov.isEmpty()) base = mod;
        else if (mod.isEmpty()) base = prov;
        else base = prov + QStringLiteral(" · ") + mod;
    }
    if (!baseUrl.isEmpty() && !base.contains(baseUrl))
        base += QStringLiteral(" @ ") + baseUrl;
    if (!alias.isEmpty())
        return alias + QStringLiteral(" → ") + base;
    return base;
}

QString ModelRef::tooltip() const {
    QStringList lines;
    const QString friendly = label();
    if (!friendly.isEmpty()) lines << friendly;
    if (!providerId.isEmpty() || !providerName.isEmpty()) {
        QString p = !providerName.isEmpty() ? providerName : providerId;
        if (!providerId.isEmpty() && !providerName.isEmpty() && providerName != providerId)
            p += QStringLiteral(" (%1)").arg(providerId);
        lines << QObject::tr("Provider: %1").arg(p);
    }
    if (!modelId.isEmpty()) lines << QObject::tr("Model: %1").arg(modelId);
    if (!baseUrl.isEmpty()) lines << QObject::tr("Endpoint: %1").arg(baseUrl);
    if (!rawId.isEmpty()) lines << QObject::tr("Raw id: %1").arg(rawId);
    if (!alias.isEmpty()) {
        lines << QObject::tr("Alias: %1 → %2").arg(alias, resolvedRaw.isEmpty() ? rawId : resolvedRaw);
    }
    if (!scope.isEmpty()) {
        lines << (scope == QLatin1String(kScopeSession)
                      ? QObject::tr("Scope: Model for this session (this tab) — next turn only; "
                                    "Hermes default for new sessions is unchanged")
                      : QObject::tr("Scope: Hermes default for new sessions — config.yaml "
                                    "(model.provider/base_url/default)"));
    }
    if (contextLength > 0) lines << QObject::tr("Context: %1 tokens").arg(contextLength);
    return lines.join(QLatin1Char('\n'));
}

QString ModelRef::key() const {
    const QString prov = providerId == QLatin1String("custom")
        ? QStringLiteral("custom:") + providerName : providerId;
    return prov.toLower() + QLatin1Char('|') + modelId + QLatin1Char('|') + baseUrl.toLower();
}

// ─── Pure parsing helpers ─────────────────────────────────────────────────

QString ProviderState::canonicalKey(const ModelRef &ref) { return ref.key(); }

QString ProviderState::labelFor(const ModelRef &ref) { return ref.label(); }
QString ProviderState::tooltipFor(const ModelRef &ref) { return ref.tooltip(); }

ModelRef ProviderState::parseValue(const QString &valueIn, const QString &nameIn, const QString &groupIn,
                                   const QMap<QString, QString> &customProviders,
                                   const QMap<QString, QString> &aliases) {
    std::function<ModelRef(const QString &, const QString &, const QString &, int, bool)> parseInner;
    parseInner = [&](const QString &rawValue, const QString &rawName, const QString &rawGroup,
                     int depth, bool allowAlias) -> ModelRef {
        ModelRef r;
        const QString value = rawValue.trimmed();
        const QString name = rawName.trimmed();
        const QString group = rawGroup.trimmed();
        if (value.isEmpty()) return r;
        r.rawId = value;

        if (allowAlias && depth < 4) {
            auto ait = aliases.constFind(value);
            if (ait == aliases.constEnd() && !name.isEmpty()) ait = aliases.constFind(name);
            if (ait != aliases.constEnd() && !ait.value().trimmed().isEmpty()) {
                const QString target = ait.value().trimmed();
                ModelRef resolved = parseInner(target, QString(), group, depth + 1, false);
                if (resolved.valid) {
                    resolved.alias = ait.key();
                    resolved.resolvedRaw = target;
                    resolved.rawId = value;
                    resolved.scope = r.scope;
                    return resolved;
                }
            }
        }

        // Known custom_providers names may contain dots and colons.  Match the
        // longest prefix first both with the "custom:" wrapper and bare
        // "lefty:model" / "box.lan:8000:model" forms.
        QStringList keys = customProviders.keys();
        std::sort(keys.begin(), keys.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });

        auto applyNameAndGroup = [&](const QString &modelId, const QString &providerId) {
            r.providerId = providerId;
            r.modelId = modelId;
            if (!name.isEmpty() && name != value && name != modelId && name != providerId) {
                if (name.contains(QStringLiteral(" · ")))
                    r.friendlyLabel = name;
                else
                    r.friendlyModel = name;
            }
            if (group.isEmpty()) return;
            // A group like "OpenRouter" is the friendly provider name.
            if (r.providerName.isEmpty()) r.providerName = group;
        };

        bool matched = false;
        if (value.startsWith(QLatin1String("custom:"))) {
            const QString rest = value.mid(7);
            for (const QString &key : keys) {
                if (rest.startsWith(key + QLatin1Char(':'))) {
                    r.providerId = QStringLiteral("custom");
                    r.providerName = key;
                    r.modelId = rest.mid(key.size() + 1);
                    r.baseUrl = normUrl(customProviders.value(key));
                    r.friendlyModel = (!name.isEmpty() && name != value && name != r.modelId) ? name : QString();
                    if (name.contains(QStringLiteral(" · "))) { r.friendlyLabel = name; r.friendlyModel.clear(); }
                    if (!group.isEmpty() && r.providerName.isEmpty()) r.providerName = group;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                const int c = rest.indexOf(QLatin1Char(':'));
                QString pname = c >= 0 ? rest.left(c) : rest;
                QString model = c >= 0 ? rest.mid(c + 1) : QString();
                if (!pname.isEmpty()) {
                    r.providerId = QStringLiteral("custom");
                    r.providerName = pname;
                    r.modelId = model;
                    if (customProviders.contains(pname)) r.baseUrl = normUrl(customProviders.value(pname));
                    r.friendlyModel = (!name.isEmpty() && name != value && name != r.modelId) ? name : QString();
                    if (name.contains(QStringLiteral(" · "))) { r.friendlyLabel = name; r.friendlyModel.clear(); }
                    matched = true;
                }
            }
        } else {
            for (const QString &key : keys) {
                if (value.startsWith(key + QLatin1Char(':'))) {
                    r.providerId = QStringLiteral("custom");
                    r.providerName = key;
                    r.modelId = value.mid(key.size() + 1);
                    r.baseUrl = normUrl(customProviders.value(key));
                    r.friendlyModel = (!name.isEmpty() && name != value && name != r.modelId) ? name : QString();
                    if (name.contains(QStringLiteral(" · "))) { r.friendlyLabel = name; r.friendlyModel.clear(); }
                    matched = true;
                    break;
                }
            }
        }

        if (!matched) {
            const bool looksUrl = value.startsWith(QLatin1String("http://"))
                || value.startsWith(QLatin1String("https://"))
                || QRegularExpression(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9.-]*:\\d+(/|$)")).match(value).hasMatch();
            if (looksUrl) {
                const QString u = normUrl(value);
                if (!u.isEmpty()) {
                    r.providerId = QStringLiteral("custom");
                    const QString known = providerNameForUrl(customProviders, u);
                    r.providerName = !known.isEmpty() ? known : QStringLiteral("Custom endpoint");
                    r.baseUrl = u;
                    r.modelId = (!name.isEmpty() && name != value) ? name : QString();
                    if (name.contains(QStringLiteral(" · "))) { r.friendlyLabel = name; r.modelId = name; r.friendlyModel.clear(); }
                    else if (!r.modelId.isEmpty()) r.friendlyModel = r.modelId;
                    matched = true;
                }
            }
        }

        if (!matched) {
            const int colon = value.indexOf(QLatin1Char(':'));
            if (colon > 0) {
                const QString prov = value.left(colon);
                const QString model = value.mid(colon + 1);
                if (customProviders.contains(prov)) {
                    r.providerId = QStringLiteral("custom");
                    r.providerName = prov;
                    r.baseUrl = normUrl(customProviders.value(prov));
                } else {
                    r.providerId = prov;
                    r.providerName = group.isEmpty() ? prov : group;
                }
                r.modelId = model;
                if (!name.isEmpty() && name != value && name != model) {
                    if (name.contains(QStringLiteral(" · "))) r.friendlyLabel = name;
                    else r.friendlyModel = name;
                }
                if (!group.isEmpty() && r.providerName.isEmpty()) r.providerName = group;
                applyNameAndGroup(r.modelId, r.providerId);
            } else {
                r.modelId = value;
                r.providerId.clear();
                // ACP fake/test agents sometimes encode provider/model with a
                // slash ("fake/large").  Treat a lowercase leading segment as
                // the provider, but leave real model ids with uppercase
                // namespaces ("Qwen/Qwen2.5") intact.
                const int slash = value.indexOf(QLatin1Char('/'));
                if (slash > 0 && !name.contains(QStringLiteral(" · "))) {
                    const QString prov = value.left(slash);
                    static const QRegularExpression provRe(QStringLiteral("^[a-z0-9._-]+$"));
                    if (provRe.match(prov).hasMatch() && slash + 1 < value.size()) {
                        r.providerId = prov;
                        r.providerName = group.isEmpty() ? prov : group;
                        r.modelId = value.mid(slash + 1);
                    }
                }
                if (!group.isEmpty() && r.providerName.isEmpty()) r.providerName = group;
                if (!name.isEmpty() && name != value) {
                    if (name.contains(QStringLiteral(" · "))) r.friendlyLabel = name;
                    else r.friendlyModel = name;
                } else if (r.providerName.isEmpty() && r.providerId.isEmpty()) {
                    r.providerName = QString();
                }
            }
        }

        r.valid = !r.modelId.isEmpty() || !r.baseUrl.isEmpty() || !r.providerId.isEmpty();
        if (r.valid && r.providerId.isEmpty() && !r.providerName.isEmpty()) {
            // A group name alone does not invent a provider id.
        }
        return r;
    };

    return parseInner(valueIn, nameIn, groupIn, 0, true);
}

QList<ModelRef> ProviderState::dedupeChoices(const QList<ModelRef> &refs) {
    QList<ModelRef> out;
    QSet<QString> seen;
    for (const ModelRef &r : refs) {
        if (!r.valid) continue;
        const QString k = r.key();
        if (seen.contains(k)) continue;
        seen.insert(k);
        out.append(r);
    }
    return out;
}

// ─── ProviderState singleton ──────────────────────────────────────────────

ProviderState &ProviderState::instance() {
    static ProviderState *s = new ProviderState();
    return *s;
}

ProviderState::ProviderState() : QObject(nullptr) {
    qRegisterMetaType<ModelRef>("ModelRef");
}

void ProviderState::resetForTest() {
    m_customProviders.clear();
    m_providerModels.clear();
    m_aliases.clear();
    m_catalogPath.clear();
    m_catalogMtime = -1;
    m_catalogSize = -1;
    m_global = ModelRef();
    m_globalKnown = false;
    m_mismatchWarning.clear();
    m_lastAppliedSource.clear();
    m_lastAppliedKey.clear();
    m_lastAppliedMs = 0;
    m_activeClient = nullptr;
    m_sessions.clear();
    m_trackedClients.clear();
    m_hostId.clear();
    m_remote = false;
    m_hostInitialized = false;
}

QString ProviderState::sessionKey(const AcpClient *client) {
    return QStringLiteral("client-%1").arg(reinterpret_cast<quintptr>(client), 0, 16);
}

void ProviderState::reloadConfigCatalog() {
    m_catalogPath = HermesConfig::configPath();
    setCatalogFromFile();
}

void ProviderState::ensureCatalogFresh() const {
    const QString path = HermesConfig::configPath();
    const QFileInfo fi(path);
    const qint64 mt = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1;
    const qint64 sz = fi.exists() ? fi.size() : -1;
    if (path != m_catalogPath || mt != m_catalogMtime || sz != m_catalogSize) {
        m_catalogPath = path;
        m_catalogMtime = mt;
        m_catalogSize = sz;
        setCatalogFromFile();
    }
}

void ProviderState::setCatalogFromFile() const {
    m_customProviders.clear();
    m_providerModels.clear();
    m_aliases.clear();
    const QString path = HermesConfig::configPath();
    if (!path.isEmpty()) parseConfigMaps(path, &m_customProviders, &m_aliases, &m_providerModels);
    const QFileInfo fi(path);
    m_catalogMtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1;
    m_catalogSize = fi.exists() ? fi.size() : -1;
}

QMap<QString, QString> ProviderState::customProviders() const {
    ensureCatalogFresh();
    return m_customProviders;
}

QMap<QString, QString> ProviderState::modelAliases() const {
    ensureCatalogFresh();
    return m_aliases;
}

QString ProviderState::customProviderForUrl(const QString &baseUrl) const {
    ensureCatalogFresh();
    return providerNameForUrl(m_customProviders, baseUrl);
}

ModelRef ProviderState::parseChoice(const QString &value, const QString &name, const QString &group) {
    ensureCatalogFresh();
    ModelRef r = parseValue(value, name, group, m_customProviders, m_aliases);
    r.scope = QString::fromLatin1(kScopeSession);
    return r;
}

ModelRef ProviderState::fromEndpoint(const QString &baseUrl, const QString &model, qint64 contextLength) {
    ensureCatalogFresh();
    ModelRef r;
    r.baseUrl = normUrl(baseUrl);
    r.modelId = model.trimmed();
    r.contextLength = contextLength;
    r.providerId = QStringLiteral("custom");
    const QString known = providerNameForUrl(m_customProviders, r.baseUrl);
    r.providerName = !known.isEmpty() ? known : QStringLiteral("Custom endpoint");
    r.scope = QString::fromLatin1(kScopeGlobal);
    if (!r.baseUrl.isEmpty() || !r.modelId.isEmpty()) {
        r.rawId = known.isEmpty() ? QStringLiteral("custom:%1").arg(r.modelId)
                                  : QStringLiteral("custom:%1:%2").arg(known, r.modelId);
        r.valid = true;
    }
    return r;
}

ModelRef ProviderState::fromConfig(const QString &providerIn, const QString &baseUrlIn,
                                   const QString &modelIn, qint64 contextLength) {
    ensureCatalogFresh();
    ModelRef r;
    const QString provider = providerIn.trimmed();
    r.modelId = modelIn.trimmed();
    r.baseUrl = normUrl(baseUrlIn);
    r.contextLength = contextLength;
    r.scope = QString::fromLatin1(kScopeGlobal);
    if (provider.isEmpty() && !r.baseUrl.isEmpty()) r.providerId = QStringLiteral("custom");
    else r.providerId = provider;
    if (r.providerId == QLatin1String("custom")) {
        const QString known = providerNameForUrl(m_customProviders, r.baseUrl);
        r.providerName = !known.isEmpty() ? known : QStringLiteral("Custom endpoint");
    } else {
        r.providerName = r.providerId;
    }
    if (!r.providerId.isEmpty() && !r.modelId.isEmpty())
        r.rawId = r.providerId + QLatin1Char(':') + r.modelId;
    else if (!r.modelId.isEmpty())
        r.rawId = r.modelId;
    r.valid = !r.providerId.isEmpty() || !r.modelId.isEmpty() || !r.baseUrl.isEmpty();
    if (r.valid && r.modelId.isEmpty() && r.baseUrl.isEmpty()) r.valid = false;
    return r;
}

QString ProviderState::globalMismatchWarning() const {
    if (isRemoteHost() || !m_globalKnown || !m_global.valid) return m_mismatchWarning;
    return m_mismatchWarning;
}

void ProviderState::updateMismatchWarning() {
    m_mismatchWarning.clear();
    if (isRemoteHost() || !m_globalKnown || !m_global.valid) return;
    ensureCatalogFresh();
    const QString model = m_global.modelId.trimmed();
    if (model.isEmpty()) return;
    const QString base = normUrl(m_global.baseUrl).toLower();
    const QString activeProvider = base.isEmpty() ? QString()
        : providerNameForUrl(m_customProviders, base);

    // 1. model.default is an alias whose resolved target belongs to a
    //    different provider/endpoint than the configured base_url.
    auto ait = m_aliases.constFind(model);
    if (ait != m_aliases.constEnd() && !ait.value().trimmed().isEmpty()) {
        const ModelRef target = parseValue(ait.value().trimmed(), QString(), QString(),
                                           m_customProviders, {});
        if (target.valid) {
            const QString targetBase = normUrl(target.baseUrl).toLower();
            const bool providerDiffers = !target.providerId.isEmpty()
                && !m_global.providerId.isEmpty() && target.providerId != m_global.providerId;
            const bool baseDiffers = !targetBase.isEmpty() && !base.isEmpty() && targetBase != base;
            const bool modelDiffers = !target.modelId.isEmpty() && target.modelId != model;
            if (providerDiffers || baseDiffers || modelDiffers) {
                m_mismatchWarning = tr("Hermes config mismatch: model.default “%1” is alias “%2”, which resolves "
                                       "to %3, but Hermes is configured with provider “%4”%5. New sessions may fail "
                                       "until config.yaml agrees; this is a warning only (nothing is blocked).")
                    .arg(model, ait.key(),
                         target.label().isEmpty() ? ait.value() : target.label(),
                         m_global.providerId.isEmpty() ? tr("(not set)") : m_global.providerId,
                         base.isEmpty() ? QString() : tr(" at %1").arg(base));
            }
        }
    }

    // 2. The active endpoint's custom_providers model list does not include
    //    model.default, and another configured provider does list it.
    if (m_mismatchWarning.isEmpty() && !activeProvider.isEmpty()
        && m_providerModels.contains(activeProvider) && !m_providerModels.value(activeProvider).isEmpty()
        && !m_providerModels.value(activeProvider).contains(model)) {
        QString owner;
        QString ownerUrl;
        for (auto it = m_providerModels.cbegin(); it != m_providerModels.cend(); ++it) {
            if (it.key() == activeProvider) continue;
            if (!it.value().contains(model)) continue;
            const QString url = normUrl(m_customProviders.value(it.key()));
            if (url.toLower() == base) continue;
            owner = it.key();
            ownerUrl = url;
            break;
        }
        if (!owner.isEmpty()) {
            m_mismatchWarning = tr("Hermes config mismatch: model.default “%1” is not listed by the configured "
                                   "provider “%2” at %3; provider “%4” at %5 lists it. New sessions may fail "
                                   "until config.yaml agrees; this is a warning only (nothing is blocked).")
                .arg(model, activeProvider, base, owner, ownerUrl);
        }
    }

    // 3. The default model name is listed by another provider whose endpoint
    //    differs from model.base_url (even without a models list on the active
    //    provider entry). Never warn when the active provider's own list
    //    already contains the default: the same model id can legitimately be
    //    listed by several providers (e.g. two entries sharing a model name),
    //    and a config coherent with the active provider must stay warning-free.
    if (m_mismatchWarning.isEmpty() && !base.isEmpty()) {
        const bool activeListsModel = !activeProvider.isEmpty()
            && m_providerModels.value(activeProvider).contains(model);
        if (!activeListsModel) {
            for (auto it = m_providerModels.cbegin(); it != m_providerModels.cend(); ++it) {
                if (it.key() == activeProvider) continue;
                if (!it.value().contains(model)) continue;
                const QString url = normUrl(m_customProviders.value(it.key()));
                if (!url.isEmpty() && url.toLower() != base) {
                    m_mismatchWarning = tr("Hermes config mismatch: model.default “%1” belongs to provider “%2” at %3, "
                                           "but Hermes is configured with base_url %4. New sessions may fail until "
                                           "config.yaml agrees; this is a warning only (nothing is blocked).")
                        .arg(model, it.key(), url, base);
                    break;
                }
            }
        }
    }
}

QString ProviderState::globalDisplayLine() const {
    if (isRemoteHost())
        return tr("Hermes default for new sessions: managed on %1 (remote host)").arg(activeHostName());
    if (!m_globalKnown)
        return tr("Hermes default for new sessions: reading…");
    if (!m_global.valid)
        return tr("Hermes default for new sessions: not set");
    const QString model = !m_global.friendlyModel.isEmpty() ? m_global.friendlyModel
                         : !m_global.modelId.isEmpty() ? m_global.modelId
                         : m_global.label();
    if (!m_global.baseUrl.isEmpty())
        return tr("Hermes default for new sessions: %1 at %2").arg(model, m_global.baseUrl);
    const QString prov = !m_global.providerName.isEmpty() ? m_global.providerName : m_global.providerId;
    if (!prov.isEmpty())
        return tr("Hermes default for new sessions: %1 (%2)").arg(model, prov);
    return tr("Hermes default for new sessions: %1").arg(model);
}

void ProviderState::refreshGlobal(QObject *context, std::function<void()> done) {
    reloadConfigCatalog();
    QObject *ctx = context ? context : this;
    QPointer<QObject> guard(ctx);
    HermesConfig::read({QStringLiteral("model.provider"), QStringLiteral("model.base_url"),
                        QStringLiteral("model.default"), QStringLiteral("model.context_length")},
        ctx, [this, guard, done](const QList<HermesConfig::Change> &v, const QString &error) {
            if (!guard) { if (done) done(); return; }
            const HermesConfig::Change provider = v.size() > 0 ? v.at(0) : HermesConfig::Change();
            const HermesConfig::Change base = v.size() > 1 ? v.at(1) : HermesConfig::Change();
            const HermesConfig::Change model = v.size() > 2 ? v.at(2) : HermesConfig::Change();
            const HermesConfig::Change ctxChange = v.size() > 3 ? v.at(3) : HermesConfig::Change();
            const QString prov = provider.wasSet ? provider.oldValue.trimmed() : QString();
            const QString baseUrl = base.wasSet ? base.oldValue.trimmed() : QString();
            const QString modelId = model.wasSet ? model.oldValue.trimmed() : QString();
            qint64 contextLen = 0;
            if (ctxChange.wasSet) contextLen = ctxChange.oldValue.trimmed().toLongLong();
            if (error.isEmpty() && (!prov.isEmpty() || !baseUrl.isEmpty() || !modelId.isEmpty())) {
                m_global = fromConfig(prov, baseUrl, modelId, contextLen);
                m_global.scope = QString::fromLatin1(kScopeGlobal);
            } else {
                m_global = ModelRef();
            }
            m_globalKnown = true;
            updateMismatchWarning();
            emit globalDefaultChanged();
            if (done) done();
        });
}

void ProviderState::setGlobalInternal(const ModelRef &ref, const QString &source, bool emitApplied) {
    ModelRef r = ref;
    r.scope = QString::fromLatin1(kScopeGlobal);
    if (r.providerId.isEmpty() && !r.baseUrl.isEmpty()) r.providerId = QStringLiteral("custom");
    if (r.providerId == QLatin1String("custom")) {
        const QString known = providerNameForUrl(m_customProviders, r.baseUrl);
        r.providerName = !known.isEmpty() ? known
            : (r.providerName.isEmpty() || r.providerName == QLatin1String("Custom endpoint")
                   ? QStringLiteral("Custom endpoint") : r.providerName);
    } else if (r.providerName.isEmpty()) {
        r.providerName = r.providerId;
    }
    r.valid = r.valid || !r.modelId.isEmpty() || !r.baseUrl.isEmpty();
    m_global = r;
    m_globalKnown = true;
    m_lastAppliedSource = source;
    m_lastAppliedKey = r.key();
    m_lastAppliedMs = QDateTime::currentMSecsSinceEpoch();
    updateMismatchWarning();
    if (!r.baseUrl.isEmpty()) LocalProvider::rememberEndpoint(r.baseUrl);
    emit globalDefaultChanged();
    if (emitApplied) emit globalDefaultApplied(source);
}

bool ProviderState::noteGlobalApplied(const ModelRef &ref, const QString &source) {
    ModelRef r = ref;
    if (r.providerId.isEmpty() && !r.baseUrl.isEmpty()) r.providerId = QStringLiteral("custom");
    if (!r.valid) return false;
    const QString k = r.key();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_globalKnown && k == m_global.key() && k == m_lastAppliedKey && now - m_lastAppliedMs < 4000)
        return false;   // the same action already propagated through applyHermesDefault
    setGlobalInternal(r, source, true);
    return true;
}

void ProviderState::reloadAndNotifyApplied(const QString &source, QObject *context) {
    QPointer<QObject> guard(context ? context : this);
    refreshGlobal(context ? context : this, [this, guard, source]() {
        if (!guard) return;
        m_lastAppliedSource = source;
        m_lastAppliedKey = m_global.valid ? m_global.key() : QString();
        m_lastAppliedMs = QDateTime::currentMSecsSinceEpoch();
        emit globalDefaultApplied(source);
    });
}

QString ProviderState::confirmAppliesTo(const ModelRef &ref) const {
    const QString target = !ref.friendlyModel.isEmpty() ? ref.friendlyModel
                          : !ref.modelId.isEmpty() ? ref.modelId
                          : ref.label();
    const ModelRef cur = m_activeClient ? sessionModel(m_activeClient) : ModelRef();
    const QString current = cur.valid ? cur.label() : tr("none");
    QString currentLine;
    if (m_activeClient && m_activeClient->isBusy()) {
        currentLine = tr("Current session: stays on %1 until its current turn finishes; it switches to %2 on the "
                         "next session.").arg(current, target);
    } else if (m_activeClient && m_activeClient->isConnected()) {
        currentLine = tr("Current session: will switch to %1 (a new session starts with the new default when you "
                         "apply because Hermes is connected and idle).").arg(target);
    } else if (cur.valid) {
        currentLine = tr("Current session: stays on %1; the next session uses %2.").arg(current, target);
    } else {
        currentLine = tr("Current session: none; the next session uses %1.").arg(target);
    }
    return tr("Applies to: Hermes default for new sessions.\n%1").arg(currentLine);
}

void ProviderState::setActiveClient(AcpClient *client) {
    if (m_activeClient == client) return;
    m_activeClient = client;
    if (client) {
        connect(client, &QObject::destroyed, this, [this, client]() {
            if (m_activeClient == client) m_activeClient = nullptr;
        });
    }
}

void ProviderState::applyHermesDefault(const ModelRef &refIn, const QString &source, QWidget *parent,
                                       std::function<void(const HermesConfig::Result &)> done) {
    auto finishSoon = [this, done](const HermesConfig::Result &r) {
        if (!done) return;
        QTimer::singleShot(0, this, [done, r]() { done(r); });
    };
    HermesConfig::Result bad;
    bad.outcome = HermesConfig::Outcome::Failed;

    if (!canWriteLocalConfig()) {
        bad.error = tr("Hermes runs on %1: its provider and config live there, so Consiglio won't write this "
                       "machine's config. Switch back to This Machine or change the default on %1.")
                        .arg(activeHostName());
        finishSoon(bad);
        return;
    }
    ModelRef ref = refIn;
    reloadConfigCatalog();
    ref.baseUrl = normUrl(ref.baseUrl);
    if (ref.providerId.isEmpty() && !ref.baseUrl.isEmpty()) ref.providerId = QStringLiteral("custom");
    if (ref.baseUrl.isEmpty()) {
        // Even if a caller only supplied a provider/model choice, resolve the
        // endpoint from custom_providers so a global apply never writes
        // model.default without updating model.base_url.
        QString key = ref.providerName;
        if (key.isEmpty() && ref.providerId.startsWith(QLatin1String("custom:")))
            key = ref.providerId.mid(7);
        if (!key.isEmpty() && m_customProviders.contains(key))
            ref.baseUrl = normUrl(m_customProviders.value(key));
    }
    if (ref.modelId.trimmed().isEmpty()) {
        bad.error = tr("Pick a model before applying the Hermes default.");
        finishSoon(bad);
        return;
    }
    if (ref.contextLength > 0 && ref.contextLength < LocalProvider::kHermesMinContext) {
        const QLocale en(QLocale::English);
        bad.error = tr("%1 is served with a %2-token context window; Hermes needs at least %3 tokens and will "
                       "refuse to answer. Nothing was changed — restart the server with a bigger window, then "
                       "try again.")
                        .arg(ref.modelId, en.toString(ref.contextLength),
                             en.toString(LocalProvider::kHermesMinContext));
        finishSoon(bad);
        return;
    }

    QList<QPair<QString, QString>> wanted;
    if (!ref.providerId.isEmpty()) wanted.append({QStringLiteral("model.provider"), ref.providerId});
    if (!ref.baseUrl.isEmpty()) wanted.append({QStringLiteral("model.base_url"), ref.baseUrl});
    wanted.append({QStringLiteral("model.default"), ref.modelId});
    if (ref.contextLength > 0)
        wanted.append({QStringLiteral("model.context_length"), QString::number(ref.contextLength)});

    reloadConfigCatalog();
    QPointer<ProviderState> self(this);
    HermesConfig::ConfirmDetails details;
    details.title = tr("Change Hermes default model?");
    details.intro = tr("Consiglio will change the Hermes default for new sessions in Hermes's config file. "
                       "Nothing is written until you click Apply.");
    details.appliesTo = confirmAppliesTo(ref);
    HermesConfig::apply(wanted, parent, [self, ref, source, done](const HermesConfig::Result &r) {
        if (!self) return;
        if (r.outcome == HermesConfig::Outcome::Applied || r.outcome == HermesConfig::Outcome::Unchanged) {
            self->setGlobalInternal(ref, source, true);
        }
        if (done) done(r);
    }, details);
}

bool ProviderState::isRemoteHost() const { return !HostManager::active().isLocal(); }
QString ProviderState::activeHostName() const { return HostManager::active().displayName(); }
QString ProviderState::activeHostId() const { return HostManager::activeId(); }

void ProviderState::refreshHost() {
    const HostProfile host = HostManager::active();
    const QString id = host.id.isEmpty() ? activeHostId() : host.id;
    const bool remote = !host.isLocal();
    const bool changed = !m_hostInitialized || id != m_hostId || remote != m_remote;
    m_hostInitialized = true;
    m_hostId = id;
    m_remote = remote;
    if (!changed) return;
    emit hostChanged();
    if (remote) {
        m_sessions.clear();
        m_global = ModelRef();
        m_globalKnown = false;
        emit globalDefaultChanged();
    } else {
        refreshGlobal(this);
    }
}

QString ProviderState::findModelOptionId(AcpClient *client) const {
    if (!client) return QString();
    for (const auto &o : client->configOptions()) {
        if (o.category == QLatin1String("model") || o.id == QLatin1String("model")) return o.id;
    }
    return QString();
}

ModelRef ProviderState::findOptionModel(AcpClient *client) const {
    if (!client) return ModelRef();
    const QString id = findModelOptionId(client);
    if (!id.isEmpty()) {
        for (const auto &o : client->configOptions()) {
            if (o.id != id) continue;
            QString value = o.currentValue;
            for (const auto &c : o.choices) {
                if (c.value == value) {
                    ModelRef r = const_cast<ProviderState *>(this)->parseChoice(c.value, c.name, c.group);
                    r.scope = QString::fromLatin1(kScopeSession);
                    return r;
                }
            }
            if (value.isEmpty() && !client->currentModelId().isEmpty()) value = client->currentModelId();
            if (value.isEmpty() && !client->availableModels().isEmpty()) value = client->availableModels().first();
            if (!value.isEmpty()) {
                ModelRef r = const_cast<ProviderState *>(this)->parseChoice(value);
                r.scope = QString::fromLatin1(kScopeSession);
                return r;
            }
        }
    }
    QString value = client->currentModelId();
    if (value.isEmpty() && !client->availableModels().isEmpty()) value = client->availableModels().first();
    if (value.isEmpty()) return ModelRef();
    ModelRef r = const_cast<ProviderState *>(this)->parseChoice(value);
    r.scope = QString::fromLatin1(kScopeSession);
    return r;
}

ModelRef ProviderState::sessionModel(AcpClient *client) const {
    ModelRef r = findOptionModel(client);
    if (client) {
        const QString key = sessionKey(client);
        if (!r.valid) return m_sessions.value(key);
        const ModelRef cached = m_sessions.value(key);
        if (cached.valid && cached.key() == r.key()) return cached;
    }
    return r;
}

void ProviderState::syncSession(AcpClient *client, const QString &source) {
    Q_UNUSED(source);
    if (!client) return;
    const QString key = sessionKey(client);
    if (!m_trackedClients.contains(key)) {
        m_trackedClients.insert(key);
        connect(client, &QObject::destroyed, this, [this, key]() {
            m_sessions.remove(key);
            m_trackedClients.remove(key);
        });
    }
    ModelRef r = findOptionModel(client);
    if (r.valid) r.scope = QString::fromLatin1(kScopeSession);
    const ModelRef old = m_sessions.value(key);
    if (old.key() == r.key() && old.valid == r.valid) return;
    if (r.valid) m_sessions.insert(key, r);
    else m_sessions.remove(key);
    emit sessionModelChanged(key);
}

QList<ModelRef> ProviderState::choicesForClient(AcpClient *client) {
    QList<ModelRef> out;
    if (!client) return out;
    const QString id = findModelOptionId(client);
    for (const auto &o : client->configOptions()) {
        if (o.id != id) continue;
        QList<ModelRef> refs;
        for (const auto &c : o.choices) refs.append(parseChoice(c.value, c.name, c.group));
        return dedupeChoices(refs);
    }
    return out;
}

bool ProviderState::switchSessionModel(AcpClient *client, const ModelRef &ref, QString *error) {
    if (!client || !client->isReady()) {
        if (error) *error = tr("No active session to switch the model for.");
        return false;
    }
    if (!ref.valid) {
        if (error) *error = tr("Pick a valid model first.");
        return false;
    }
    const QString optionId = findModelOptionId(client);
    if (optionId.isEmpty()) {
        if (error) *error = tr("This session doesn't offer a model picker over ACP.");
        return false;
    }
    QString raw = ref.rawId;
    if (raw.isEmpty()) {
        if (ref.providerId == QLatin1String("custom") && !ref.providerName.isEmpty())
            raw = QStringLiteral("custom:%1:%2").arg(ref.providerName, ref.modelId);
        else if (!ref.providerId.isEmpty())
            raw = ref.providerId + QLatin1Char(':') + ref.modelId;
        else
            raw = ref.modelId;
    }
    ModelRef r = ref;
    r.scope = QString::fromLatin1(kScopeSession);
    r.rawId = raw;
    // A session-only change must never rewrite config.yaml or create a config
    // history commit: AcpClient::setConfigOption treats "model" as session-only.
    if (!client->setConfigOption(optionId, raw)) {
        const QString msg = tr("Couldn't change the session model — Hermes didn't accept it. The previous "
                               "session model is still active.");
        if (error) *error = msg;
        emit sessionModelFailed(sessionKey(client), msg);
        return false;
    }
    syncSession(client, QStringLiteral("switch"));
    return true;
}

void ProviderState::clearSession(AcpClient *client) {
    if (!client) return;
    const QString key = sessionKey(client);
    if (!m_sessions.contains(key)) return;
    m_sessions.remove(key);
    emit sessionModelChanged(key);
}
