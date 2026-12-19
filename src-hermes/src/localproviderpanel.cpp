#include "localproviderpanel.h"

#include "hermessetup.h"
#include "hostmanager.h"
#include "theme.h"
#include "uiutil.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace {

Theme &th() { return Theme::instance(); }

QLabel *mkLabel(const QString &text, const QString &role, QWidget *parent) {
    auto *l = new QLabel(text, parent);
    if (!role.isEmpty()) l->setProperty("role", role);
    l->setWordWrap(true);
    return l;
}

QPushButton *mkButton(const QString &text, const QString &icon, const QString &tip, QWidget *parent,
                      const QString &role = QString()) {
    auto *b = new QPushButton(text, parent);
    if (!icon.isEmpty()) {
        b->setIcon(th().icon(icon, role == QLatin1String("primary") ? th().tokens().accentText : QColor()));
        b->setIconSize(QSize(th().px(15), th().px(15)));
    }
    if (!role.isEmpty()) b->setProperty("role", role);
    b->setCursor(Qt::PointingHandCursor);
    b->setAutoDefault(false);
    ui::describe(b, text, tip);
    return b;
}

void repolish(QWidget *w) {
    w->style()->unpolish(w);
    w->style()->polish(w);
}

} // namespace

// ─── Backups / rollback ───────────────────────────────────────────────────

ConfigBackupsDialog::ConfigBackupsDialog(QWidget *parent) : QDialog(parent) {
    setObjectName(QStringLiteral("configBackups"));
    setWindowTitle(tr("Hermes config backups"));
    auto *l = new QVBoxLayout(this);
    l->addWidget(mkLabel(tr("Consiglio saves a copy of Hermes's config.yaml before every change it makes. "
                            "Restore one to undo a change; the current file is saved first."), "muted", this));
    auto *where = mkLabel(HermesConfig::configPath(), "faint", this);
    where->setTextInteractionFlags(Qt::TextSelectableByMouse);
    l->addWidget(where);
    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("backupList"));
    m_list->setMinimumHeight(th().px(160));
    ui::describe(m_list, tr("Backups"));
    l->addWidget(m_list, 1);
    m_status = mkLabel(QString(), "faint", this);
    m_status->setObjectName(QStringLiteral("backupStatus"));
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    l->addWidget(m_status);
    auto *row = new QHBoxLayout();
    auto *folder = mkButton(tr("Open Folder"), "folder-open", tr("Show the backups in your file manager"), this);
    m_restore = mkButton(tr("Restore…"), "archive-restore", tr("Put this backup back as config.yaml"), this, "primary");
    m_restore->setObjectName(QStringLiteral("backupRestore"));
    auto *close = new QPushButton(tr("Close"), this);
    close->setDefault(true);
    row->addWidget(folder);
    row->addStretch(1);
    row->addWidget(m_restore);
    row->addWidget(close);
    l->addLayout(row);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(folder, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(HermesConfig::configPath()).absolutePath()));
    });
    connect(m_restore, &QPushButton::clicked, this, &ConfigBackupsDialog::restoreSelected);
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) { m_restore->setEnabled(row >= 0); });
    resize(th().px(560), th().px(380));
    reload();
}

void ConfigBackupsDialog::reload() {
    m_backups = HermesConfig::backups();
    m_list->clear();
    const QDateTime now = QDateTime::currentDateTime();
    for (const auto &b : m_backups) {
        auto *item = new QListWidgetItem(tr("%1  ·  %2  ·  %3 bytes")
                                             .arg(QLocale().toString(b.when, QLocale::ShortFormat),
                                                  ui::relativeTime(b.when, now))
                                             .arg(b.size),
                                         m_list);
        item->setToolTip(b.path);
    }
    if (m_backups.isEmpty()) {
        m_status->setText(tr("No backups yet. One is made the first time Consiglio changes a Hermes setting."));
    }
    m_list->setCurrentRow(m_backups.isEmpty() ? -1 : 0);
    m_restore->setEnabled(!m_backups.isEmpty());
}

int ConfigBackupsDialog::count() const { return m_backups.size(); }
void ConfigBackupsDialog::select(int row) { m_list->setCurrentRow(row); }
QString ConfigBackupsDialog::statusText() const { return m_status->text(); }

bool ConfigBackupsDialog::restoreSelected() {
    const int row = m_list->currentRow();
    if (row < 0 || row >= m_backups.size()) return false;
    const auto backup = m_backups.at(row);
    if (!HermesConfig::confirmRestore(this, backup, HermesConfig::configPath())) {
        m_status->setText(tr("Nothing was restored."));
        return false;
    }
    QString safety, error;
    if (!HermesConfig::restore(backup.path, &safety, &error)) {
        m_status->setProperty("role", "error");
        repolish(m_status);
        m_status->setText(error);
        return false;
    }
    m_status->setProperty("role", "faint");
    repolish(m_status);
    reload();
    m_status->setText(safety.isEmpty()
        ? tr("✓ Restored %1. New sessions use it.").arg(QFileInfo(backup.path).fileName())
        : tr("✓ Restored %1. The file it replaced is saved as %2. New sessions use it.")
              .arg(QFileInfo(backup.path).fileName(), QFileInfo(safety).fileName()));
    emit restored(backup.path);
    return true;
}

// ─── Connect a local model ────────────────────────────────────────────────

LocalProviderPanel::LocalProviderPanel(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("localProviderPanel"));
    auto *l = new QVBoxLayout(this);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(th().px(10));

    m_unavailable = mkLabel(QString(), "warning", this);
    m_unavailable->setObjectName(QStringLiteral("providerUnavailable"));
    m_unavailable->setVisible(false);
    l->addWidget(m_unavailable);
    m_setup = mkButton(tr("Set up Hermes…"), "download", tr("Find or install Hermes first"), this, "primary");
    m_setup->setObjectName(QStringLiteral("providerSetupHermes"));
    m_setup->setVisible(false);
    l->addWidget(m_setup, 0, Qt::AlignLeft);
    connect(m_setup, &QPushButton::clicked, this, &LocalProviderPanel::setupRequested);

    auto *currentRow = new QHBoxLayout();
    currentRow->setSpacing(th().px(8));
    m_current = mkLabel(tr("Hermes default for new sessions: reading Hermes's current model…"), "muted", this);
    m_current->setObjectName(QStringLiteral("providerCurrent"));
    m_current->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_checkCurrent = mkButton(tr("Check Current"), "search-check",
                              tr("Check the endpoint Hermes is configured to use right now"), this);
    m_checkCurrent->setObjectName(QStringLiteral("providerCheckCurrent"));
    m_checkCurrent->setVisible(false);
    currentRow->addWidget(m_current, 1);
    currentRow->addWidget(m_checkCurrent, 0, Qt::AlignVCenter);
    l->addLayout(currentRow);
    auto *scopeNote = mkLabel(tr("Scope: Hermes default for new sessions (config.yaml — model.provider, "
                                 "model.base_url, model.default, model.context_length). Changes new sessions, not "
                                 "the Model for this session (this tab) or its next turn."),
                              "faint", this);
    scopeNote->setObjectName(QStringLiteral("providerScopeNote"));
    l->addWidget(scopeNote);
    m_mismatchWarning = mkLabel(QString(), "warning", this);
    m_mismatchWarning->setObjectName(QStringLiteral("providerMismatchWarning"));
    m_mismatchWarning->setWordWrap(true);
    m_mismatchWarning->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_mismatchWarning->hide();
    l->addWidget(m_mismatchWarning);

    l->addWidget(mkLabel(tr("SERVER"), "section", this));
    m_presets = new QButtonGroup(this);
    auto *presetBox = new QWidget(this);
    auto *pl = new QVBoxLayout(presetBox);
    pl->setContentsMargins(0, 0, 0, 0);
    pl->setSpacing(th().px(4));
    for (const auto &p : LocalProvider::presets()) {
        auto *rb = new QRadioButton(p.baseUrl.isEmpty() ? p.name : QStringLiteral("%1   %2").arg(p.name, p.baseUrl),
                                    presetBox);
        rb->setObjectName(QStringLiteral("preset_") + p.id);
        rb->setProperty("presetId", p.id);
        rb->setProperty("baseUrl", p.baseUrl);
        rb->setProperty("hint", p.hint);
        m_presets->addButton(rb);
        pl->addWidget(rb);
    }
    l->addWidget(presetBox);

    auto *urlRow = new QHBoxLayout();
    urlRow->setSpacing(th().px(8));
    m_url = new QLineEdit(this);
    m_url->setObjectName(QStringLiteral("providerUrl"));
    m_url->setPlaceholderText(tr("http://127.0.0.1:11434/v1"));
    ui::describe(m_url, tr("Server address (OpenAI-compatible base URL)"));
    m_check = mkButton(tr("Check"), "search-check", tr("Ask the server for its models"), this);
    m_check->setObjectName(QStringLiteral("providerCheck"));
    m_detect = mkButton(tr("Detect"), "search", tr("Look for model servers on this computer and your network"), this);
    m_detect->setObjectName(QStringLiteral("providerDetect"));
    urlRow->addWidget(m_url, 1);
    urlRow->addWidget(m_check);
    urlRow->addWidget(m_detect);
    l->addLayout(urlRow);
    m_hint = mkLabel(QString(), "faint", this);
    l->addWidget(m_hint);

    m_rememberedRow = new QWidget(this);
    m_rememberedRow->setObjectName(QStringLiteral("providerRememberedRow"));
    auto *rememberedLayout = new QHBoxLayout(m_rememberedRow);
    rememberedLayout->setContentsMargins(0, 0, 0, 0);
    rememberedLayout->setSpacing(th().px(8));
    rememberedLayout->addWidget(mkLabel(tr("Recent servers"), "faint", m_rememberedRow));
    m_remembered = new QComboBox(m_rememberedRow);
    m_remembered->setObjectName(QStringLiteral("providerRemembered"));
    m_remembered->setMinimumWidth(th().px(220));
    ui::describe(m_remembered, tr("Recent servers"),
                 tr("Pick a server you checked, used, or Hermes is configured for"));
    rememberedLayout->addWidget(m_remembered, 1);
    m_rememberedRow->setVisible(false);
    l->addWidget(m_rememberedRow);
    connect(m_remembered, QOverload<int>::of(&QComboBox::activated), this,
            [this](int index) { chooseRemembered(index); });

    m_foundRow = new QWidget(this);
    m_foundRow->setObjectName(QStringLiteral("providerFoundRow"));
    auto *foundLayout = new QHBoxLayout(m_foundRow);
    foundLayout->setContentsMargins(0, 0, 0, 0);
    foundLayout->setSpacing(th().px(8));
    foundLayout->addWidget(mkLabel(tr("Found servers (scan results — this computer + local network)"), "faint",
                                   m_foundRow));
    m_found = new QComboBox(m_foundRow);
    m_found->setObjectName(QStringLiteral("providerFoundServers"));
    m_found->setMinimumWidth(th().px(220));
    m_found->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    ui::describe(m_found, tr("Found servers (scan results)"),
                 tr("Servers found by the scan on this computer and the local network; picking one fills the "
                    "server address, model list and context lengths below. Your manual URL/model choice is kept "
                    "if you made one."));
    foundLayout->addWidget(m_found, 1);
    m_foundRow->setVisible(false);
    l->addWidget(m_foundRow);
    connect(m_found, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        m_foundUserChosen = true;
        m_manualServerChoice = false;
        m_manualModelChoice = false;
        chooseFoundServer(index);
    });

    l->addWidget(mkLabel(tr("MODEL"), "section", this));
    auto *modelRow = new QHBoxLayout();
    modelRow->setSpacing(th().px(8));
    m_model = new QComboBox(this);
    m_model->setObjectName(QStringLiteral("providerModel"));
    m_model->setMinimumWidth(th().px(220));
    ui::describe(m_model, tr("Model"));
    m_apply = mkButton(tr("Use This Model…"), "plug",
                       tr("Set the Hermes default for new sessions: point Hermes's config.yaml at this server and "
                          "model (confirm + config backup first; updates config.yaml and new sessions, not this "
                          "tab's session model)"), this, "primary");
    m_apply->setObjectName(QStringLiteral("providerApply"));
    modelRow->addWidget(m_model, 1);
    modelRow->addWidget(m_apply);
    l->addLayout(modelRow);

    auto *statusRow = new QHBoxLayout();
    statusRow->setSpacing(th().px(8));
    m_busyIndicator = new QLabel(this);
    m_busyIndicator->setObjectName(QStringLiteral("providerBusyIndicator"));
    m_busyIndicator->setProperty("role", "faint");
    m_busyIndicator->setVisible(false);
    m_status = mkLabel(tr("Pick a server and click Check."), "faint", this);
    m_status->setObjectName(QStringLiteral("providerStatus"));
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    statusRow->addWidget(m_busyIndicator, 0, Qt::AlignTop);
    statusRow->addWidget(m_status, 1);
    l->addLayout(statusRow);
    m_busyTimer = new QTimer(this);
    m_busyTimer->setInterval(250);
    connect(m_busyTimer, &QTimer::timeout, this, [this]() {
        m_busyStep = (m_busyStep + 1) % 4;
        m_busyIndicator->setText(QStringLiteral("⏳ %1%2").arg(m_busyActivity, QString(m_busyStep, QLatin1Char('.'))));
    });
    m_contextWarning = mkLabel(QString(), "warning", this);
    m_contextWarning->setObjectName(QStringLiteral("providerContextWarning"));
    m_contextWarning->setWordWrap(true);
    m_contextWarning->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_contextWarning->hide();
    l->addWidget(m_contextWarning);
    connect(m_model, &QComboBox::currentTextChanged, this, [this]() { updateContextWarning(); });
    connect(m_model, QOverload<int>::of(&QComboBox::activated), this, [this](int) {
        m_manualModelChoice = true;
    });

    auto *foot = new QHBoxLayout();
    foot->addWidget(mkLabel(tr("Sets the Hermes default for new sessions (writes model.provider, model.base_url, "
                               "model.default and model.context_length with “hermes config set”), after you confirm. "
                               "No API key is stored. config.yaml is backed up first and the change is recorded in "
                               "Config Versions."),
                            "faint", this), 1);
    m_backups = mkButton(tr("Backups…"), "history", tr("List config backups and roll one back"), this);
    m_backups->setObjectName(QStringLiteral("providerBackups"));
    foot->addWidget(m_backups, 0, Qt::AlignTop);
    l->addLayout(foot);

    connect(m_presets, QOverload<QAbstractButton *>::of(&QButtonGroup::buttonClicked), this, [this](QAbstractButton *b) {
        if (!m_applyingFoundResult) {
            m_manualServerChoice = true;
            m_manualModelChoice = false;
        }
        const QString base = b->property("baseUrl").toString();
        m_hint->setText(b->property("hint").toString());
        if (!base.isEmpty()) m_url->setText(base);
        else {
            m_url->clear();
            m_url->setFocus();
        }
        m_model->clear(); m_contexts.clear(); updateContextWarning();
        m_checkedUrl.clear();
        if (!m_applyingFoundResult && m_found) {
            m_found->blockSignals(true);
            m_found->setCurrentIndex(-1);
            m_found->blockSignals(false);
            m_foundUserChosen = false;
        }
        updateButtons();
    });
    connect(m_url, &QLineEdit::textEdited, this, [this]() {
        m_manualServerChoice = true;
        m_manualModelChoice = false;
        if (auto *custom = findChild<QRadioButton *>(QStringLiteral("preset_custom"))) custom->setChecked(true);
        m_model->clear(); m_contexts.clear(); updateContextWarning();
        m_checkedUrl.clear();
        if (m_found) {
            m_found->blockSignals(true);
            m_found->setCurrentIndex(-1);
            m_found->blockSignals(false);
            m_foundUserChosen = false;
        }
        updateButtons();
    });
    connect(m_url, &QLineEdit::returnPressed, this, &LocalProviderPanel::check);
    connect(m_check, &QPushButton::clicked, this, &LocalProviderPanel::check);
    connect(m_detect, &QPushButton::clicked, this, &LocalProviderPanel::detect);
    connect(m_checkCurrent, &QPushButton::clicked, this, &LocalProviderPanel::checkCurrent);
    connect(m_apply, &QPushButton::clicked, this, &LocalProviderPanel::apply);
    connect(m_backups, &QPushButton::clicked, this, &LocalProviderPanel::openBackups);
    rebuildRemembered();
    selectPreset(QStringLiteral("ollama"));
    m_manualServerChoice = false;
    m_manualModelChoice = false;
    updateMismatchWarning();

    // Where Hermes runs decides whether this applies at all. Finding a local
    // model server needs no Hermes install, so probing stays available; only
    // writing the setting does.
    applyHostState();
    connect(&ProviderState::instance(), &ProviderState::globalDefaultChanged, this, [this]() {
        updateMismatchWarning();
        // Refresh even while this page is hidden: a global change from another
        // panel (Configuration Set, Local Model, config restore, front picker)
        // must not leave "Hermes default for new sessions:" stale when the page
        // is shown again (simulated-user coherence finding).
        refreshCurrent();
    });
    connect(&ProviderState::instance(), &ProviderState::hostChanged, this, &LocalProviderPanel::refreshHostState);
}

void LocalProviderPanel::applyHostState() {
    // Where Hermes runs decides whether this applies at all. The provider and
    // its config live on the Hermes host; Consiglio never writes local config
    // for a remote host.
    const HostProfile host = HostManager::active();
    m_setup->setVisible(false);
    if (!host.isLocal()) {
        m_available = false;
        m_hermesReady = false;
        m_unavailable->setText(tr("Hermes runs on %1 — its provider and configuration live on that host. "
                                  "Consiglio will not write this machine's config. Change the model there "
                                  "(hermes model on %1) or switch the connection back to This Machine. The "
                                  "session model picker still uses %1's own model inventory.")
                                   .arg(host.displayName()));
    } else {
        m_available = true;
        if (!HermesSetup::executableResolves(HermesSetup::Environment::current())) {
            m_hermesReady = false;
            m_unavailable->setText(tr("Hermes isn't installed on this machine yet. You can still find a model server on this "
                                      "computer or your network below; set up Hermes to use it."));
            m_setup->setVisible(true);
        } else {
            m_hermesReady = true;
            m_unavailable->clear();
        }
    }
    m_unavailable->setVisible(!m_available || !m_hermesReady);
    m_current->setVisible(m_available && m_hermesReady);
    if (m_unavailable->isVisible()) m_current->setText(QString());
    if (m_available && m_hermesReady && (isVisible() || m_currentLoaded)) refreshCurrent();
    updateButtons();
}

void LocalProviderPanel::refreshHostState() {
    m_currentLoaded = false;
    applyHostState();
    updateButtons();
}

void LocalProviderPanel::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    if (!m_currentLoaded && m_available && m_hermesReady) refreshCurrent();
    // The environment probe runs by itself: a model list that is already
    // filled in when the page opens, instead of one waiting for a click.
    if (!m_autoDetected && m_available) {
        m_autoDetected = true;
        QTimer::singleShot(0, this, &LocalProviderPanel::detect);
    }
}

QString LocalProviderPanel::url() const { return m_url->text().trimmed(); }
void LocalProviderPanel::setUrl(const QString &url) {
    m_manualServerChoice = true;
    m_manualModelChoice = false;
    m_url->setText(url);
    if (auto *custom = findChild<QRadioButton *>(QStringLiteral("preset_custom"))) custom->setChecked(true);
    m_model->clear(); m_contexts.clear(); updateContextWarning();
    m_checkedUrl.clear();
    if (m_found) {
        m_found->blockSignals(true);
        m_found->setCurrentIndex(-1);
        m_found->blockSignals(false);
        m_foundUserChosen = false;
    }
    updateButtons();
}
void LocalProviderPanel::selectPreset(const QString &id) {
    for (auto *b : m_presets->buttons()) {
        if (b->property("presetId").toString() == id) {
            b->setChecked(true);
            emit m_presets->buttonClicked(b);
            return;
        }
    }
}
QString LocalProviderPanel::selectedModel() const { return m_model->currentText(); }
ModelRef LocalProviderPanel::selectedModelRef() const {
    const QString base = m_checkedUrl.isEmpty() ? url() : m_checkedUrl;
    const QString model = m_model ? m_model->currentText() : QString();
    const qint64 ctx = m_model ? m_contexts.value(model, 0) : 0;
    ModelRef ref = ProviderState::instance().fromEndpoint(base, model, ctx);
    ref.scope = QStringLiteral("hermes-default");
    return ref;
}
QStringList LocalProviderPanel::models() const {
    QStringList out;
    for (int i = 0; i < m_model->count(); ++i) out << m_model->itemText(i);
    return out;
}
QString LocalProviderPanel::statusText() const { return m_status->text(); }
QString LocalProviderPanel::currentText() const { return m_current->text(); }

QStringList LocalProviderPanel::rememberedUrls() const {
    return LocalProvider::rememberedEndpoints();
}
int LocalProviderPanel::rememberedCount() const {
    return m_remembered ? m_remembered->count() : 0;
}
QString LocalProviderPanel::rememberedUrl(int index) const {
    if (!m_remembered || index < 0 || index >= m_remembered->count()) return QString();
    return m_remembered->itemData(index).toString();
}
void LocalProviderPanel::chooseRemembered(int index) {
    const QString target = rememberedUrl(index);
    if (target.isEmpty() || !m_available || (m_busy && !m_scanning)) return;
    if (m_remembered) m_remembered->setCurrentIndex(index);
    setUrl(target);
    check();   // supersedes a scan still in flight
}

int LocalProviderPanel::foundServerCount() const {
    return m_found ? m_found->count() : 0;
}
QStringList LocalProviderPanel::foundServerUrls() const {
    QStringList out;
    if (!m_found) return out;
    for (int i = 0; i < m_found->count(); ++i) out << m_found->itemData(i).toString();
    return out;
}
QString LocalProviderPanel::foundServerLabel(int index) const {
    if (!m_found || index < 0 || index >= m_found->count()) return QString();
    return m_found->itemText(index);
}
int LocalProviderPanel::currentFoundServer() const {
    if (!m_found) return -1;
    return m_found->currentIndex();
}
void LocalProviderPanel::chooseFoundServer(int index) {
    // Allowed while Detect is still sweeping: the found list fills in as
    // servers answer, and picking one must work the moment it is listed.
    if (!m_found || !m_available || (m_busy && !m_scanning)) return;
    if (index < 0 || index >= m_foundResults.size() || index >= m_found->count()) return;
    m_foundUserChosen = true;
    m_manualServerChoice = false;
    m_manualModelChoice = false;
    m_found->setCurrentIndex(index);
    const LocalProvider::ProbeResult &r = m_foundResults.at(index);
    applyFoundResult(r);
    if (r.ok()) {
        QString note;
        if (!r.runningModels.isEmpty())
            note = tr(" Loaded now: %1.").arg(r.runningModels.join(QStringLiteral(", ")));
        setStatus(tr("✓ %1 answered with %2 model(s).%3 Pick one and click Use This Model.")
                      .arg(r.baseUrl).arg(r.models.size()).arg(note),
                  QStringLiteral("faint"));
    } else {
        setStatus(tr("%1 answered but has no model loaded. Load or pull one, then check again.")
                      .arg(r.baseUrl),
                  QStringLiteral("error"));
    }
    updateButtons();
}
void LocalProviderPanel::checkCurrent() {
    if (m_currentBaseUrl.isEmpty()) return;
    setUrl(m_currentBaseUrl);
    check();
}

void LocalProviderPanel::setStatus(const QString &text, const QString &role) {
    m_status->setText(text);
    m_status->setProperty("role", role);
    repolish(m_status);
}

void LocalProviderPanel::setBusy(bool busy, const QString &activity) {
    m_busy = busy;
    if (busy) {
        m_busyActivity = activity.isEmpty() ? tr("Working") : activity;
        m_busyStep = 0;
        m_busyIndicator->setText(QStringLiteral("⏳ %1").arg(m_busyActivity));
        m_busyIndicator->setVisible(true);
        m_busyTimer->start();
    } else {
        m_busyTimer->stop();
        m_busyIndicator->setVisible(false);
        m_busyIndicator->clear();
    }
    updateButtons();
}

void LocalProviderPanel::rebuildRemembered() {
    if (!m_remembered || !m_rememberedRow) return;
    QStringList urls = LocalProvider::rememberedEndpoints();
    // Recent/Check Current must always include Hermes's default endpoint even
    // when it is unreachable or was never discovered by a scan.
    if (!m_currentBaseUrl.isEmpty() && !urls.contains(m_currentBaseUrl)) urls.prepend(m_currentBaseUrl);
    m_remembered->clear();
    for (const QString &url : urls) {
        const QString label = url == m_currentBaseUrl
            ? tr("%1  — Hermes default for new sessions").arg(url)
            : url;
        m_remembered->addItem(label, url);
    }
    m_rememberedRow->setVisible(!urls.isEmpty());
    m_remembered->setEnabled(m_available && !m_busy && !urls.isEmpty());
}

void LocalProviderPanel::updateMismatchWarning() {
    if (!m_mismatchWarning) return;
    const QString warning = ProviderState::instance().globalMismatchWarning();
    m_mismatchWarning->setText(warning);
    m_mismatchWarning->setVisible(!warning.isEmpty());
}

void LocalProviderPanel::updateButtons() {
    const bool on = m_available && !m_busy;
    // A Detect sweep in flight keeps m_busy set, but it must not freeze the
    // controls needed to pick a found host: the found/recent selectors, the
    // model list and Use This Model stay live while results stream in. Check
    // or Apply supersedes the still-running scan.
    const bool pickable = m_available && (!m_busy || m_scanning);
    for (QWidget *w : {static_cast<QWidget *>(m_url), static_cast<QWidget *>(m_check),
                       static_cast<QWidget *>(m_detect)})
        w->setEnabled(on);
    for (auto *b : m_presets->buttons()) b->setEnabled(on);
    if (m_model) m_model->setEnabled(pickable);
    if (m_remembered) m_remembered->setEnabled(pickable && m_remembered->count() > 0);
    if (m_found) m_found->setEnabled(pickable && m_found->count() > 0);
    if (m_checkCurrent)
        m_checkCurrent->setEnabled(pickable && m_hermesReady && !m_currentBaseUrl.isEmpty());
    m_apply->setEnabled(pickable && m_hermesReady && !m_checkedUrl.isEmpty() && m_model->count() > 0);
    m_backups->setEnabled(m_available && m_hermesReady);
}

void LocalProviderPanel::check() {
    if (!m_available || (m_busy && !m_scanning)) return;
    QString error;
    const QString base = LocalProvider::normalizeBaseUrl(url(), &error);
    if (base.isEmpty()) {
        setStatus(error, QStringLiteral("error"));
        return;
    }
    ++m_detectGeneration;   // a new user action supersedes any in-flight Detect
    m_scanning = false;     // ... and takes over the busy state from the scan
    m_url->setText(base);
    setBusy(true, tr("Checking"));
    setStatus(tr("Asking %1 for its models…").arg(base), QStringLiteral("faint"));
    QPointer<LocalProviderPanel> self(this);
    LocalProvider::probe(base, this, [self](const LocalProvider::ProbeResult &r) {
        if (!self) return;
        self->m_model->clear();
        self->m_contexts.clear();
        self->setBusy(false);
        if (!r.ok()) {
            self->m_checkedUrl.clear();
            self->setStatus(r.message, QStringLiteral("error"));
            self->updateButtons();
            return;
        }
        self->m_checkedUrl = r.baseUrl;
        LocalProvider::rememberEndpoint(r.baseUrl);
        self->rebuildRemembered();
        self->m_contexts = r.contextLengths;
        self->m_model->addItems(r.orderedModels());
        if (self->m_found) {
            const int fi = self->foundIndexForUrl(r.baseUrl);
            self->m_found->blockSignals(true);
            self->m_found->setCurrentIndex(fi);
            self->m_found->blockSignals(false);
            self->m_foundUserChosen = fi >= 0;
        }
        self->updateContextWarning();
        QString note;
        if (!r.runningModels.isEmpty())
            note = tr(" Loaded now: %1.").arg(r.runningModels.join(QStringLiteral(", ")));
        self->setStatus(tr("✓ %1 answered with %n model(s).%2 Pick one and click Use This Model.", nullptr,
                           r.models.size()).arg(r.baseUrl, note),
                        QStringLiteral("faint"));
        self->updateButtons();
    });
}

QString LocalProviderPanel::foundLabel(const LocalProvider::ProbeResult &r) {
    if (r.ok())
        return tr("Found by scan: %1  ·  %2 model(s)").arg(r.baseUrl).arg(r.models.size());
    return tr("Found by scan: %1  ·  no models loaded").arg(r.baseUrl);
}

int LocalProviderPanel::foundIndexForUrl(const QString &url) const {
    if (url.isEmpty()) return -1;
    for (int i = 0; i < m_foundResults.size(); ++i)
        if (m_foundResults.at(i).baseUrl == url) return i;
    return -1;
}

void LocalProviderPanel::setFoundResults(const QList<LocalProvider::ProbeResult> &results) {
    if (!m_found || !m_foundRow) return;
    QList<LocalProvider::ProbeResult> unique;
    for (const auto &r : results) {
        if (!(r.ok() || r.error == LocalProvider::ProbeError::NoModels)) continue;
        bool seen = false;
        for (const auto &u : unique) {
            if (u.baseUrl == r.baseUrl) { seen = true; break; }
        }
        if (!seen) unique.append(r);
    }
    // Servers with models first, then servers that answered with none loaded.
    std::stable_partition(unique.begin(), unique.end(),
                          [](const LocalProvider::ProbeResult &r) { return r.ok(); });
    m_foundResults = unique;

    const QString previous = m_found->currentData().toString();
    m_found->blockSignals(true);
    m_found->clear();
    for (const auto &r : m_foundResults)
        m_found->addItem(foundLabel(r), r.baseUrl);

    const bool manual = !m_foundUserChosen && (m_manualServerChoice || m_manualModelChoice);
    if (manual) {
        // Keep the user's manual server/model choice while the scan refreshes;
        // only move the found selector to a matching row (without applying it).
        const int match = m_foundResults.isEmpty() ? -1 : foundIndexForUrl(url().isEmpty() ? m_checkedUrl : url());
        m_found->setCurrentIndex(match);
        m_found->blockSignals(false);
        m_foundRow->setVisible(!m_foundResults.isEmpty());
        updateButtons();
        return;
    }

    int chosen = -1;
    if (m_foundUserChosen && !previous.isEmpty())
        chosen = foundIndexForUrl(previous);
    if (chosen < 0) {
        // Default: the endpoint Hermes already uses when it is among the
        // found servers, otherwise the first server that listed models.
        const int current = foundIndexForUrl(m_currentBaseUrl);
        if (current >= 0 && m_foundResults.at(current).ok()) chosen = current;
        if (chosen < 0) {
            for (int i = 0; i < m_foundResults.size(); ++i) {
                if (m_foundResults.at(i).ok()) { chosen = i; break; }
            }
        }
        if (chosen < 0 && !m_foundResults.isEmpty()) chosen = 0;
        m_foundUserChosen = false;
    }
    m_found->setCurrentIndex(chosen);
    m_found->blockSignals(false);
    m_foundRow->setVisible(!m_foundResults.isEmpty());
    if (chosen >= 0) applyFoundResult(m_foundResults.at(chosen));
    updateButtons();
}

QStringList LocalProviderPanel::resultNames(const QList<LocalProvider::ProbeResult> &results) {
    QStringList names;
    for (const auto &r : results) {
        if (r.ok())
            names << QStringLiteral("%1 (%2)").arg(r.baseUrl).arg(r.models.size());
        else
            names << tr("%1 (no models loaded)").arg(r.baseUrl);
    }
    return names;
}

void LocalProviderPanel::applyFoundResult(const LocalProvider::ProbeResult &best) {
    m_applyingFoundResult = true;
    const auto presets = LocalProvider::presets();
    int presetIdx = -1;
    for (int i = 0; i < presets.size(); ++i) {
        if (!presets[i].baseUrl.isEmpty()
            && LocalProvider::normalizeBaseUrl(presets[i].baseUrl) == best.baseUrl) {
            presetIdx = i;
            break;
        }
    }
    if (presetIdx >= 0) {
        selectPreset(presets[presetIdx].id);
    } else {
        if (auto *custom = findChild<QRadioButton *>(QStringLiteral("preset_custom")))
            custom->setChecked(true);
        m_url->setText(best.baseUrl);
        m_hint->setText(tr("Found automatically — a server running on this computer or your network."));
    }
    m_checkedUrl = best.baseUrl;
    m_contexts = best.contextLengths;
    m_model->clear();
    m_model->addItems(best.orderedModels());
    updateContextWarning();
    m_applyingFoundResult = false;
}

void LocalProviderPanel::detect() {
    if (!m_available || m_busy) return;
    const int generation = ++m_detectGeneration;
    m_foundUserChosen = false;
    m_scanning = true;
    m_foundResults.clear();
    if (m_found) {
        m_found->blockSignals(true);
        m_found->clear();
        m_found->blockSignals(false);
    }
    if (m_foundRow) m_foundRow->setVisible(false);
    setBusy(true, tr("Scanning"));
    setStatus(tr("Scanning this computer and the local network for model servers…"), QStringLiteral("faint"));
    QPointer<LocalProviderPanel> self(this);

    // One place to render a scan outcome, whether it is the first (possibly
    // timed-out partial) delivery or the late complete sweep.
    auto applyOutcome = [self, generation](const LocalProvider::DetectOutcome &out) {
        if (!self || self->m_detectGeneration != generation) return;
        self->m_scanning = false;
        if (self->m_busy) self->setBusy(false);
        const auto &results = out.results;
        if (results.isEmpty()) {
            if (self->m_foundRow) self->m_foundRow->setVisible(false);
            if (!out.lanComplete) {
                // Timed out before the sweep finished: do NOT claim there is no
                // server; report the partial/timeout state and let late
                // results arrive.
                self->setStatus(tr("Network scan is taking longer than expected — still checking your local network. "
                                   "Any server it finds will appear here; you can also enter an address and click Check."),
                                QStringLiteral("faint"));
                self->updateButtons();
                return;
            }
            self->setStatus(tr("No model server found on this computer or the local network (Ollama 11434, LM Studio 1234, "
                               "llama.cpp / vLLM 8080 / 8000, TensorFold 8888…). Start one, enter its address "
                               "(host:port works), or check a recent/current server."),
                            QStringLiteral("error"));
            self->updateButtons();
            return;
        }
        // Every found server goes in the selector; selecting one fills URL,
        // models, context lengths and the Apply state for that server.
        self->setFoundResults(results);
        bool rememberedAny = false;
        for (const auto &r : results) {
            if (r.ok()) {
                LocalProvider::rememberEndpoint(r.baseUrl);
                rememberedAny = true;
            }
        }
        if (rememberedAny) self->rebuildRemembered();
        const QStringList names = resultNames(results);
        const QString partialNote = out.lanComplete ? QString()
                                                    : QLatin1Char(' ') + tr("Still scanning the local network…");
        if (!self->m_foundUserChosen && (self->m_manualServerChoice || self->m_manualModelChoice)) {
            self->setStatus(tr("Scan finished on this computer and the local network — kept your manual server/model "
                               "choice (%1). %2 server(s) listed under Found servers.").arg(self->url()).arg(names.size())
                                + partialNote,
                            QStringLiteral("faint"));
            self->updateButtons();
            return;
        }
        const int selected = self->currentFoundServer();
        const LocalProvider::ProbeResult *picked = nullptr;
        if (selected >= 0 && selected < self->m_foundResults.size())
            picked = &self->m_foundResults.at(selected);
        if (picked && picked->ok()) {
            QString note;
            if (!picked->runningModels.isEmpty())
                note = tr(" Loaded now: %1.").arg(picked->runningModels.join(QStringLiteral(", ")));
            if (self->m_foundUserChosen)
                // Keep the user's pick (and its per-server summary) intact
                // when the scan the user picked during finally completes.
                self->setStatus(tr("✓ %1 answered with %2 model(s).%3 Pick one and click Use This Model.")
                                    .arg(picked->baseUrl).arg(picked->models.size()).arg(note) + partialNote,
                                QStringLiteral("faint"));
            else
                self->setStatus(tr("✓ Found by scan on this computer / local network: %1.%2 Pick a server and a "
                                   "model, then click Use This Model.")
                                    .arg(names.join(QStringLiteral(", ")), note)
                                    + partialNote,
                                QStringLiteral("faint"));
        } else {
            self->setStatus(tr("Found %1, but no model is loaded. Load or pull one, then Detect again.")
                                .arg(names.join(QStringLiteral(", "))) + partialNote,
                            QStringLiteral("error"));
        }
        self->updateButtons();
    };

    auto progress = [self, generation](const QList<LocalProvider::ProbeResult> &found) {
        if (!self || self->m_detectGeneration != generation) return;
        if (!self->m_busy) return;
        if (found.isEmpty()) return;
        self->setFoundResults(found);
        const QStringList names = resultNames(found);
        self->setStatus(tr("Scanning… found so far: %1").arg(names.join(QStringLiteral(", "))),
                        QStringLiteral("faint"));
    };
    LocalProvider::DetectOptions opts = m_detectOptions;
    opts.progress = progress;
    LocalProvider::detectAllWithState(this,
        [applyOutcome](const LocalProvider::DetectOutcome &out) { applyOutcome(out); },
        opts,
        [self, generation, applyOutcome](const LocalProvider::DetectOutcome &out) {
            if (!self || self->m_detectGeneration != generation) return;
            applyOutcome(out);
        });
}

void LocalProviderPanel::apply() {
    if (!m_available || !m_hermesReady || m_checkedUrl.isEmpty() || m_model->currentText().isEmpty()) return;
    if (m_busy && !m_scanning) return;   // a scan in flight may be superseded
    ++m_detectGeneration;   // applying supersedes any in-flight Detect late results
    m_scanning = false;
    const QString base = m_checkedUrl, model = m_model->currentText();
    const qint64 ctx = m_contexts.value(model, 0);
    if (ctx > 0 && ctx < LocalProvider::kHermesMinContext) {
        updateContextWarning();
        // Same refusal/semantics as ProviderState::applyHermesDefault, without
        // writing anything or asking to confirm.
        setStatus(tr("Nothing was changed — %1 at %2 is served with a %3-token context window; Hermes needs "
                     "at least %4 tokens and will refuse to answer. Restart the server with a bigger window, "
                     "then try again.")
                      .arg(model, base, QLocale(QLocale::English).toString(ctx),
                           QLocale(QLocale::English).toString(LocalProvider::kHermesMinContext)),
                  QStringLiteral("error"));
        return;
    }
    const ModelRef ref = selectedModelRef();
    setBusy(true, tr("Applying"));
    setStatus(tr("Reading Hermes's current settings…"), QStringLiteral("faint"));
    QPointer<LocalProviderPanel> self(this);
    ProviderState::instance().applyHermesDefault(ref, QStringLiteral("local-provider"), this,
        [self, base, model](const HermesConfig::Result &r) {
            if (!self) return;
            self->setBusy(false);
            switch (r.outcome) {
            case HermesConfig::Outcome::Cancelled:
                self->setStatus(tr("Nothing was changed — the Hermes default for new sessions is unchanged."),
                                QStringLiteral("faint"));
                return;
            case HermesConfig::Outcome::Unchanged:
                LocalProvider::rememberEndpoint(base);
                self->rebuildRemembered();
                self->setStatus(tr("Hermes default for new sessions already uses %1 at %2.").arg(model, base),
                                QStringLiteral("faint"));
                emit self->applied(model, base);
                return;
            case HermesConfig::Outcome::Failed:
                self->setStatus(r.backupPath.isEmpty() ? r.error
                                    : tr("%1\nYour previous config is saved as %2 (Backups… to restore it).")
                                          .arg(r.error, QFileInfo(r.backupPath).fileName()),
                                QStringLiteral("error"));
                self->refreshCurrent();
                return;
            case HermesConfig::Outcome::Applied: {
                LocalProvider::rememberEndpoint(base);
                self->rebuildRemembered();
                QString text = r.backupPath.isEmpty()
                    ? tr("✓ Hermes default for new sessions: %1 at %2.").arg(model, base)
                    : tr("✓ Hermes default for new sessions: %1 at %2. Previous config saved as %3.")
                          .arg(model, base, QFileInfo(r.backupPath).fileName());
                if (!r.commitId.isEmpty())
                    text += QLatin1Char(' ') + tr("Config version %1 saved in Config Versions history.").arg(r.commitId);
                if (!r.historyWarning.isEmpty())
                    text += QLatin1Char('\n') + tr("Warning: %1").arg(r.historyWarning);
                self->setStatus(text, QStringLiteral("faint"));
                self->refreshCurrent();
                emit self->applied(model, base);
                return;
            }
            }
        });
}

void LocalProviderPanel::refreshCurrent() {
    if (!m_available || !m_hermesReady) return;
    m_currentLoaded = true;
    QPointer<LocalProviderPanel> self(this);
    HermesConfig::read({QStringLiteral("model.provider"), QStringLiteral("model.base_url"), QStringLiteral("model.default")},
        this, [self](const QList<HermesConfig::Change> &v, const QString &error) {
            if (!self) return;
            if (!error.isEmpty() || v.size() != 3) {
                self->m_current->setText(tr("Hermes default for new sessions: couldn't read Hermes's current model: %1")
                                             .arg(error));
                self->updateMismatchWarning();
                return;
            }
            const auto provider = v[0], base = v[1], model = v[2];
            const QString modelName = model.wasSet ? model.oldValue : tr("(no model)");
            const QString providerName = provider.wasSet ? provider.oldValue : tr("auto");
            if (!provider.wasSet && !model.wasSet && !(base.wasSet && !base.oldValue.trimmed().isEmpty())) {
                self->m_current->setText(tr("Hermes default for new sessions: not set (Hermes has no model provider yet)"));
                self->m_currentBaseUrl.clear();
                self->m_checkCurrent->setVisible(false);
                self->updateMismatchWarning();
                self->rebuildRemembered();
                self->updateButtons();
                return;
            }
            const QString rawBase = base.wasSet ? base.oldValue.trimmed() : QString();
            const QString normBase = LocalProvider::normalizeBaseUrl(rawBase);
            if (!normBase.isEmpty()) {
                self->m_currentBaseUrl = normBase;
                LocalProvider::rememberEndpoint(normBase);
                self->rebuildRemembered();
                self->m_checkCurrent->setVisible(true);
            }
            const bool custom = providerName == QLatin1String("custom") || !normBase.isEmpty();
            if (custom && !normBase.isEmpty())
                self->m_current->setText(tr("Hermes default for new sessions: %1 at %2").arg(modelName, normBase));
            else
                self->m_current->setText(tr("Hermes default for new sessions: %1 (%2)").arg(modelName, providerName));
            // Re-read the config catalogue for custom_providers/aliases and
            // refresh the panel's mismatch warning without re-triggering the
            // globalDefaultChanged refresh loop.
            ProviderState::instance().reloadConfigCatalog();
            self->updateMismatchWarning();
            self->updateButtons();
            // If Detect finished before Hermes's current endpoint was read
            // (the fresh-open race, #187), re-apply the default preference
            // now that we know which found server Hermes is using. Never
            // override an explicit user choice (found selector, typed URL,
            // preset click, or manual model selection).
            if (!self->m_currentBaseUrl.isEmpty() && self->m_found
                && !self->m_foundUserChosen && !self->m_manualServerChoice && !self->m_manualModelChoice
                && self->m_found->currentIndex() >= 0) {
                const int fi = self->foundIndexForUrl(self->m_currentBaseUrl);
                if (fi >= 0 && fi < self->m_foundResults.size()
                    && self->m_foundResults.at(fi).ok()) {
                    self->m_found->blockSignals(true);
                    self->m_found->setCurrentIndex(fi);
                    self->m_found->blockSignals(false);
                    self->applyFoundResult(self->m_foundResults.at(fi));
                }
            }
        });
}

void LocalProviderPanel::openBackups() {
    ConfigBackupsDialog dlg(this);
    connect(&dlg, &ConfigBackupsDialog::restored, this, [this]() {
        refreshCurrent();
        emit restored();
    });
    dlg.exec();
}

// ─── Dialog wrapper ───────────────────────────────────────────────────────

LocalProviderDialog::LocalProviderDialog(QWidget *parent) : QDialog(parent) {
    setObjectName(QStringLiteral("localProviderDialog"));
    setWindowTitle(tr("Connect a local model"));
    auto *l = new QVBoxLayout(this);
    l->setContentsMargins(th().px(20), th().px(18), th().px(20), th().px(14));
    l->setSpacing(th().px(10));
    auto *title = mkLabel(tr("Connect a local model"), "title", this);
    l->addWidget(title);
    l->addWidget(mkLabel(tr("Hermes needs a model to think with. Point it at one running on your own machine or "
                            "your network (Ollama, LM Studio, llama.cpp…): no account and no API key."), "muted", this));
    m_panel = new LocalProviderPanel(this);
    l->addWidget(m_panel, 1);
    auto *row = new QHBoxLayout();
    auto *cloud = mkButton(tr("Use a Cloud Provider Instead…"), "log-in",
                           tr("Open Hermes's own provider setup (API keys, sign-in) in a terminal"), this);
    cloud->setObjectName(QStringLiteral("providerCloud"));
    auto *close = new QPushButton(tr("Close"), this);
    close->setObjectName(QStringLiteral("providerClose"));
    row->addWidget(cloud);
    row->addStretch(1);
    row->addWidget(close);
    l->addLayout(row);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(cloud, &QPushButton::clicked, this, [this]() {
        emit cloudSetupRequested();
        reject();
    });
    connect(m_panel, &LocalProviderPanel::applied, this, [this](const QString &m, const QString &u) {
        emit applied(m, u);
        accept();
    });
    connect(m_panel, &LocalProviderPanel::restored, this, &LocalProviderDialog::restored);
    connect(m_panel, &LocalProviderPanel::setupRequested, this, [this]() {
        emit setupRequested();
        reject();
    });
    resize(th().px(620), sizeHint().height());
    ui::fitOnShow(this);
}

void LocalProviderPanel::updateContextWarning() {
    if (!m_contextWarning) return;
    const qint64 ctx = m_contexts.value(m_model->currentText(), 0);
    if (ctx <= 0 || ctx >= LocalProvider::kHermesMinContext) {
        m_contextWarning->hide();
        m_contextWarning->clear();
        if (m_apply) ui::describe(m_apply, tr("Use This Model…"),
            tr("Set the Hermes default for new sessions: point Hermes's config.yaml at this server and model "
               "(confirm + config backup first; new sessions use it)"));
        return;
    }
    const QLocale en(QLocale::English);
    m_contextWarning->setText(tr("⚠ %1 is served with a %2-token context window. Hermes needs at least %3 and will "
                                 "refuse to answer with this model. Restart the server with a bigger window "
                                 "(vLLM: --max-model-len 65536; llama.cpp: -c 65536 with -np 1; Ollama: "
                                 "OLLAMA_CONTEXT_LENGTH=65536), then check again.")
                                  .arg(m_model->currentText(), en.toString(ctx), en.toString(LocalProvider::kHermesMinContext)));
    m_contextWarning->show();
    if (m_apply) ui::describe(m_apply, tr("Use This Model…"),
        tr("Hermes needs at least %1 tokens of context; this model is served with %2 — applying will be "
           "refused until the server uses a bigger window").arg(
               QLocale(QLocale::English).toString(LocalProvider::kHermesMinContext),
               QLocale(QLocale::English).toString(ctx)));
}
