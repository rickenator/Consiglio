#include "settingsdialog.h"

#include "acpclient.h"
#include "confighistory.h"
#include "fontsettings.h"
#include "hermescli.h"
#include "hermesconfig.h"
#include "localproviderpanel.h"
#include "providerstate.h"
#include "localprovider.h"
#include "hostmanager.h"
#include "hermesremote.h"
#include "remotemount.h"
#include "localmodel.h"
#include "hermessetup.h"
#include "hermessetupdialog.h"
#include "theme.h"
#include "uiutil.h"

#include <QPointer>
#include <QProcess>
#include <thread>
#include <QTimer>
#include <QCloseEvent>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTextCursor>
#include <QButtonGroup>
#include <QCheckBox>
#include <QAbstractButton>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QFontMetrics>
#include <QScreen>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QDir>
#include <QScrollArea>
#include <QStyle>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace {

Theme &th() { return Theme::instance(); }

SettingsDialog::DiscardConfirmHandler &discardConfirmHandlerStorage() {
    static SettingsDialog::DiscardConfirmHandler handler;
    return handler;
}

QFrame *card(QWidget *parent, QVBoxLayout **layout) {
    auto *c = new QFrame(parent);
    c->setProperty("role", "card");
    auto *l = new QVBoxLayout(c);
    l->setContentsMargins(th().px(16), th().px(10), th().px(16), th().px(10));
    l->setSpacing(th().px(6));
    *layout = l;
    return c;
}

QLabel *label(const QString &text, const QString &role, QWidget *parent) {
    auto *l = new QLabel(text, parent);
    if (!role.isEmpty()) l->setProperty("role", role);
    l->setWordWrap(true);
    return l;
}

// "Title / description" on the left, a control on the right.
QWidget *settingRow(const QString &title, const QString &description, QWidget *control, QWidget *parent) {
    auto *row = new QWidget(parent);
    auto *l = new QHBoxLayout(row);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(th().px(16));
    auto *text = new QVBoxLayout();
    text->setSpacing(th().px(2));
    auto *t = new QLabel(title, row);
    t->setStyleSheet("font-weight: 600;");
    text->addWidget(t);
    if (!description.isEmpty()) text->addWidget(label(description, "muted", row));
    l->addLayout(text, 1);
    if (control) {
        control->setParent(row);
        l->addWidget(control, 0, Qt::AlignVCenter);
        if (control->accessibleName().isEmpty()) control->setAccessibleName(title);
        if (control->toolTip().isEmpty() && !description.isEmpty()) control->setToolTip(description);
    }
    return row;
}

QFrame *divider(QWidget *parent) {
    auto *f = new QFrame(parent);
    f->setFixedHeight(1);
    f->setStyleSheet(QStringLiteral("background: %1;").arg(th().tokens().border.name()));
    return f;
}

QPushButton *button(const QString &text, const QString &icon, const QString &tooltip, QWidget *parent,
                    const QString &role = QString()) {
    auto *b = new QPushButton(text, parent);
    if (!icon.isEmpty()) {
        b->setIcon(th().icon(icon, role == "primary" ? th().tokens().accentText : QColor()));
        b->setIconSize(QSize(th().px(15), th().px(15)));
    }
    if (!role.isEmpty()) b->setProperty("role", role);
    b->setCursor(Qt::PointingHandCursor);
    ui::describe(b, text, tooltip);
    return b;
}

// Config-history diff view: reports a compact preferred height so the
// Settings page fits without a page scroll at 720p, while Expanding stretches
// it to fill the window on larger displays.
class HistoryDiffEdit : public QPlainTextEdit {
public:
    using QPlainTextEdit::QPlainTextEdit;
    QSize sizeHint() const override {
        QSize s = QPlainTextEdit::sizeHint();
        s.setHeight(130);
        return s;
    }
    QSize minimumSizeHint() const override {
        QSize s = QPlainTextEdit::minimumSizeHint();
        s.setHeight(110);
        return s;
    }
};

} // namespace

SettingsDialog::SettingsDialog(AcpClient *client, FontSettings *fonts, QWidget *parent)
    : QDialog(parent), m_client(client), m_fonts(fonts) {
    setWindowTitle(tr("Settings"));
    setObjectName("settingsDialog");
    resize(th().px(940), th().px(700));
    setMinimumSize(th().px(360), th().px(280));

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->setSizeConstraint(QLayout::SetNoConstraint);
    auto *body = new QHBoxLayout();
    body->setSpacing(0);
    outer->addLayout(body, 1);

    m_nav = new QListWidget(this);
    m_nav->setObjectName("settingsNav");
    m_nav->setFixedWidth(th().px(208));
    m_nav->setIconSize(QSize(th().px(17), th().px(17)));
    m_nav->setTextElideMode(Qt::ElideRight);
    m_nav->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_nav->setAccessibleName(tr("Settings sections"));
    body->addWidget(m_nav);

    m_pages = new QStackedWidget(this);
    m_pages->setObjectName("settingsPage");
    // Pages are scroll areas; let the stack shrink below its content hint so
    // the dialog can fit 720x480 / 640x480 screens without clipping Save/Cancel.
    m_pages->setMinimumSize(0, 0);
    m_pages->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    body->addWidget(m_pages, 1);

    struct P { const char *id; const char *icon; QString title; QWidget *(SettingsDialog::*build)(); };
    QList<P> pages = {
        {"appearance", "palette", tr("Appearance"), &SettingsDialog::buildAppearance},
        {"session", "sliders-horizontal", tr("Session"), &SettingsDialog::buildSession},
        {"agent", "bot", tr("Hermes Agent"), &SettingsDialog::buildAgent},
        {"provider", "plug", tr("Model Provider"), &SettingsDialog::buildProvider},
        {"connection", "network", tr("Connection"), &SettingsDialog::buildConnection},
        {"config", "file-code", tr("Configuration"), &SettingsDialog::buildConfig},
        {"confighistory", "history", tr("Config Versions"), &SettingsDialog::buildConfigHistory},
        {"shortcuts", "keyboard", tr("Shortcuts"), &SettingsDialog::buildShortcuts},
    };
    if (LocalModel::supported())
        pages.insert(5, {"localmodel", "cpu", tr("Local Model"), &SettingsDialog::buildLocalModel});
    for (const auto &p : pages) {
        auto *item = new QListWidgetItem(th().icon(p.icon), p.title, m_nav);
        item->setData(Qt::UserRole, QString::fromLatin1(p.id));
        item->setToolTip(p.title);
        item->setSizeHint(QSize(0, th().px(36)));
        m_pageIds << QString::fromLatin1(p.id);
        m_pages->addWidget((this->*p.build)());
    }
    connect(m_nav, &QListWidget::currentRowChanged, this, [this](int row) {
        m_pages->setCurrentIndex(row);
        if (m_pageIds.value(row) == "config" && !m_configLoaded && !m_configLoading) loadConfiguration();
        if (m_pageIds.value(row) == "agent") refreshAgent();
        if (m_pageIds.value(row) == "confighistory") refreshConfigHistory();
    });

    outer->addWidget(buildFooter());

    if (m_client) {
        connect(m_client, &AcpClient::configOptionsChanged, this, &SettingsDialog::rebuildSession);
        connect(m_client, &AcpClient::modesChanged, this, &SettingsDialog::rebuildSession);
        connect(m_client, &AcpClient::ready, this, &SettingsDialog::rebuildSession);
        connect(m_client, &AcpClient::sessionStopped, this, &SettingsDialog::rebuildSession);
        connect(m_client, &AcpClient::connected, this, [this]() {
            m_agentError.clear();
            refreshAgent();
        });
        connect(m_client, &AcpClient::errorOccurred, this, [this](const QString &message) {
            m_agentError = message;
            refreshAgent();
        });
        connect(m_client, &AcpClient::processExited, this, &SettingsDialog::refreshAgent);
        connect(m_client, &AcpClient::agentRestartFailed, this, [this](const QString &message) {
            m_agentError = message;
            refreshAgent();
        });
        connect(m_client, &AcpClient::agentRestarting, this, &SettingsDialog::refreshAgent);
    }
    connect(&ConfigHistory::instance(), &ConfigHistory::changed, this, [this]() {
        if (m_chList) refreshConfigHistory();
    });
    connect(&ProviderState::instance(), &ProviderState::globalDefaultChanged, this, [this]() {
        const QString line = ProviderState::instance().globalDisplayLine();
        if (m_hermesDefault) {
            m_hermesDefault->setText(line);
            m_hermesDefault->setToolTip(ProviderState::instance().globalDefault().valid
                                            ? ProviderState::instance().globalDefault().tooltip()
                                            : tr("model.provider, model.base_url and model.default in "
                                                 "Hermes's config.yaml; applies to new sessions"));
        }
        if (m_hermesDefaultWarning) {
            const QString warning = ProviderState::instance().globalMismatchWarning();
            m_hermesDefaultWarning->setText(warning);
            m_hermesDefaultWarning->setVisible(!warning.isEmpty());
        }
        if (m_lmHermesDefault) m_lmHermesDefault->setText(line);
        if (m_lmHermesDefault) m_lmHermesDefault->setToolTip(ProviderState::instance().globalDefault().valid
                                                                ? ProviderState::instance().globalDefault().tooltip()
                                                                : tr("Hermes default for new sessions in config.yaml"));
    });
    m_nav->setCurrentRow(0);
    m_scaleAtLayout = th().scale();
    connect(&Theme::instance(), &Theme::changed, this, &SettingsDialog::restyle);
    restyle();
    updateDirty();
}

QWidget *SettingsDialog::buildFooter() {
    auto *footer = new QWidget(this);
    m_footer = footer;
    footer->setStyleSheet(QStringLiteral("QWidget#settingsFooter { border-top: 1px solid %1; }")
                              .arg(th().tokens().border.name()));
    footer->setObjectName("settingsFooter");
    footer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *fl = new QHBoxLayout(footer);
    fl->setContentsMargins(th().px(16), th().px(10), th().px(16), th().px(12));
    fl->setSpacing(th().px(8));
    m_footerHint = label(tr("Settings changes are staged: Save applies, Cancel discards. "
                            "Page actions run immediately."), "faint", footer);
    m_footerHint->setObjectName(QStringLiteral("settingsFooterHint"));
    m_footerHint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    fl->addWidget(m_footerHint, 1);
    m_dirtyLabel = label(tr("No unsaved changes"), "faint", footer);
    m_dirtyLabel->setObjectName(QStringLiteral("settingsDirtyLabel"));
    m_dirtyLabel->setAccessibleName(tr("Unsaved changes status"));
    m_dirtyLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    fl->addWidget(m_dirtyLabel);

    m_cancelButton = new QPushButton(tr("Cancel"), footer);
    m_cancelButton->setObjectName(QStringLiteral("settingsCancel"));
    m_cancelButton->setAutoDefault(false);
    ui::describe(m_cancelButton, tr("Cancel"),
                 ui::withShortcut(tr("Discard staged settings changes and close"), QKeySequence(Qt::Key_Escape)));
    connect(m_cancelButton, &QPushButton::clicked, this, [this]() { reject(); });
    fl->addWidget(m_cancelButton);

    m_saveButton = button(tr("Save"), "check", tr("Apply and persist all staged settings changes"), footer, "primary");
    m_saveButton->setObjectName(QStringLiteral("settingsSave"));
    m_saveButton->setDefault(true);
    ui::describe(m_saveButton, tr("Save"),
                 tr("Apply and persist all staged settings changes and close"));
    connect(m_saveButton, &QPushButton::clicked, this, [this]() {
        if (saveChanges()) accept();
    });
    fl->addWidget(m_saveButton);
    return footer;
}

void SettingsDialog::setDiscardConfirmHandler(DiscardConfirmHandler handler) {
    discardConfirmHandlerStorage() = std::move(handler);
}

SettingsDialog::DiscardConfirmHandler SettingsDialog::discardConfirmHandler() {
    return discardConfirmHandlerStorage();
}

bool SettingsDialog::isDirty() const {
    if (m_draftMode != m_baseMode) return true;
    if (!qFuzzyCompare(m_draftScale, m_baseScale)) return true;
    if (m_draftChat != m_baseChat || m_draftThinking != m_baseThinking || m_draftTool != m_baseTool) return true;
    if (m_draftAutoRestart != m_baseAutoRestart) return true;
    if (m_draftSpell != m_baseSpell) return true;
    if (m_draftExecutable.trimmed() != m_baseExecutable.trimmed()) return true;
    if (m_draftActiveHost != m_baseActiveHost) return true;
    if (m_draftHosts.size() != m_baseHosts.size()) return true;
    for (int i = 0; i < m_draftHosts.size(); ++i) {
        const HostProfile &a = m_draftHosts.at(i);
        const HostProfile &b = m_baseHosts.at(i);
        if (a.id != b.id || a.label != b.label || a.destination != b.destination
            || a.options != b.options || a.launcher != b.launcher)
            return true;
    }
    return false;
}

void SettingsDialog::updateDirty() {
    if (m_syncing) return;
    const bool dirty = isDirty();
    if (m_saveButton) m_saveButton->setEnabled(dirty);
    if (!m_dirtyLabel) return;
    QString text;
    QString role;
    if (m_saved && !dirty) {
        text = tr("All changes saved");
        role = QStringLiteral("faint");
    } else if (dirty) {
        text = tr("● Unsaved changes");
        role = QStringLiteral("warning");
    } else {
        text = tr("No unsaved changes");
        role = QStringLiteral("faint");
    }
    m_dirtyLabel->setText(text);
    if (m_dirtyLabel->property("role").toString() != role) {
        m_dirtyLabel->setProperty("role", role);
        m_dirtyLabel->style()->unpolish(m_dirtyLabel);
        m_dirtyLabel->style()->polish(m_dirtyLabel);
    }
}

void SettingsDialog::showAppearancePreview() {
    Theme::instance().applyState(m_draftMode, m_draftScale);
}

void SettingsDialog::showFontsPreview() {
    if (m_fonts) m_fonts->applyValues(m_draftChat, m_draftThinking, m_draftTool);
}

void SettingsDialog::revertDraft() {
    const bool wasSyncing = m_syncing;
    m_syncing = true;
    if (m_themeGroup) {
        for (QAbstractButton *b : m_themeGroup->buttons()) {
            const QSignalBlocker block(b);
            b->setChecked(m_themeGroup->id(b) == int(m_baseMode));
        }
    }
    if (m_scale) {
        const QSignalBlocker block(m_scale);
        m_scale->setValue(qRound(m_baseScale * 100.0));
    }
    if (m_scaleLabel) m_scaleLabel->setText(QStringLiteral("%1%").arg(qRound(m_baseScale * 100.0)));
    auto syncSpin = [](QSpinBox *spin, int value) {
        if (!spin) return;
        const QSignalBlocker block(spin);
        spin->setValue(value);
    };
    syncSpin(m_chatPx, m_baseChat);
    syncSpin(m_thinkingPx, m_baseThinking);
    syncSpin(m_toolPx, m_baseTool);
    if (m_spellCheck) {
        const QSignalBlocker block(m_spellCheck);
        m_spellCheck->setChecked(m_baseSpell);
    }
    if (m_autoRestart) {
        const QSignalBlocker block(m_autoRestart);
        m_autoRestart->setChecked(m_baseAutoRestart);
    }
    if (m_override) {
        const QSignalBlocker block(m_override);
        m_override->setText(m_baseExecutable);
    }
    m_draftMode = m_baseMode;
    m_draftScale = m_baseScale;
    m_draftChat = m_baseChat;
    m_draftThinking = m_baseThinking;
    m_draftTool = m_baseTool;
    m_draftAutoRestart = m_baseAutoRestart;
    m_draftSpell = m_baseSpell;
    m_draftExecutable = m_baseExecutable;
    m_draftHosts = m_baseHosts;
    m_draftActiveHost = m_baseActiveHost;
    if (m_remoteHosts) {
        fillHostCombo();
        loadHostFields();
    }
    m_syncing = wasSyncing;
    showAppearancePreview();
    showFontsPreview();
    updateDirty();
}

bool SettingsDialog::confirmDiscard() {
    if (!isDirty()) return true;
    if (const auto handler = discardConfirmHandler()) return handler(this);
    QMessageBox box(QMessageBox::Warning, tr("Discard unsaved changes?"),
                    tr("You have unsaved settings changes. Discard them?\n\n"
                       "Choose Cancel to keep editing, or Discard Changes to close without saving."),
                    QMessageBox::Cancel, this);
    box.setTextFormat(Qt::PlainText);
    QPushButton *discard = box.addButton(tr("Discard Changes"), QMessageBox::AcceptRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.setEscapeButton(QMessageBox::Cancel);
    box.exec();
    return box.clickedButton() == discard;
}

void SettingsDialog::reject() {
    if (!confirmDiscard()) return;
    revertDraft();
    QDialog::reject();
}

void SettingsDialog::closeEvent(QCloseEvent *e) {
    if (!confirmDiscard()) {
        e->ignore();
        return;
    }
    revertDraft();
    QDialog::reject();
    e->accept();
}

bool SettingsDialog::saveChanges() {
    if (!isDirty()) {
        updateDirty();
        return false;
    }
    // Bring the host draft in sync with the live fields, normalise it and drop
    // empty/invalid remote profiles.
    QList<HostProfile> persistHosts;
    persistHosts << HostManager::localProfile();
    for (const HostProfile &raw : qAsConst(m_draftHosts)) {
        if (raw.isLocal()) continue;
        HostProfile p = raw;
        p.destination = p.destination.trimmed();
        p.options = p.options.trimmed();
        p.launcher = p.launcher.trimmed();
        p.label = p.label.trimmed();
        if (p.destination.isEmpty()) continue;
        if (p.label.isEmpty()) p.label = p.destination;
        persistHosts << p;
    }
    QString activeHost = m_draftActiveHost;
    bool activeValid = activeHost == QLatin1String(HostManager::localId());
    for (const HostProfile &p : qAsConst(persistHosts))
        if (p.id == activeHost) activeValid = true;
    if (!activeValid) activeHost = QLatin1String(HostManager::localId());

    auto sameHosts = [](const QList<HostProfile> &a, const QList<HostProfile> &b) {
        if (a.size() != b.size()) return false;
        for (int i = 0; i < a.size(); ++i) {
            const HostProfile &x = a.at(i);
            const HostProfile &y = b.at(i);
            if (x.id != y.id || x.label != y.label || x.destination != y.destination
                || x.options != y.options || x.launcher != y.launcher)
                return false;
        }
        return true;
    };
    const bool hostsDiffer = !sameHosts(persistHosts, m_baseHosts) || activeHost != m_baseActiveHost;
    const double newScale = qBound(0.85, m_draftScale, 1.6);
    const QString newExe = m_draftExecutable.trimmed();
    const bool modeChanged = m_draftMode != m_baseMode;
    const bool scaleChanged = !qFuzzyCompare(newScale, m_baseScale);
    const bool chatChanged = m_draftChat != m_baseChat;
    const bool thinkingChanged = m_draftThinking != m_baseThinking;
    const bool toolChanged = m_draftTool != m_baseTool;
    const bool autoRestartDiffer = m_draftAutoRestart != m_baseAutoRestart;
    const bool spellDiffer = m_draftSpell != m_baseSpell;
    const bool exeDiffer = newExe != m_baseExecutable.trimmed();

    // One backup gate for the whole batch: nothing is written unless the
    // current configuration is safely recorded first.
    QString error;
    if (!ConfigHistory::instance().settingsAboutToChange(&error)) {
        revertDraft();
        if (m_dirtyLabel) {
            m_dirtyLabel->setText(tr("Couldn't save changes: %1").arg(error));
            m_dirtyLabel->setProperty("role", QStringLiteral("error"));
            m_dirtyLabel->style()->unpolish(m_dirtyLabel);
            m_dirtyLabel->style()->polish(m_dirtyLabel);
        }
        return false;
    }

    // Stage every changed key in one QSettings batch before the single commit.
    // Scope the QSettings object so it is destroyed/flushed before ConfigHistory
    // snapshots the settings file (on macOS the native plist is flushed on
    // destruction, and syncWorktree must see the new bytes).
    {
        QSettings settings;
        if (modeChanged) settings.setValue(QStringLiteral("appearance/theme"), Theme::modeName(m_draftMode));
        if (scaleChanged) settings.setValue(QStringLiteral("appearance/scale"), newScale);
        if (chatChanged) settings.setValue(QStringLiteral("fonts/chat"), m_draftChat);
        if (thinkingChanged) settings.setValue(QStringLiteral("fonts/thinking"), m_draftThinking);
        if (toolChanged) settings.setValue(QStringLiteral("fonts/tool"), m_draftTool);
        if (autoRestartDiffer) settings.setValue(QStringLiteral("hermes/autoRestart"), m_draftAutoRestart);
        if (spellDiffer) settings.setValue(QStringLiteral("spellcheck/enabled"), m_draftSpell);
        if (exeDiffer) {
            if (newExe.isEmpty()) settings.remove(QStringLiteral("hermes/executable"));
            else settings.setValue(QStringLiteral("hermes/executable"), newExe);
        }
        settings.sync();
    }
    if (hostsDiffer) HostManager::writeSettings(persistHosts, activeHost);

    QStringList parts;
    if (modeChanged) parts << QStringLiteral("appearance/theme -> %1").arg(Theme::modeName(m_draftMode));
    if (scaleChanged) parts << QStringLiteral("appearance/scale -> %1").arg(QString::number(newScale, 'f', 2));
    if (chatChanged) parts << QStringLiteral("fonts/chat -> %1").arg(m_draftChat);
    if (thinkingChanged) parts << QStringLiteral("fonts/thinking -> %1").arg(m_draftThinking);
    if (toolChanged) parts << QStringLiteral("fonts/tool -> %1").arg(m_draftTool);
    if (autoRestartDiffer)
        parts << QStringLiteral("hermes/autoRestart -> %1")
                     .arg(m_draftAutoRestart ? QStringLiteral("true") : QStringLiteral("false"));
    if (spellDiffer)
        parts << QStringLiteral("spellcheck/enabled -> %1")
                     .arg(m_draftSpell ? QStringLiteral("true") : QStringLiteral("false"));
    if (exeDiffer)
        parts << QStringLiteral("hermes/executable -> %1")
                     .arg(newExe.isEmpty() ? QStringLiteral("(automatic)") : newExe);
    if (hostsDiffer)
        parts << QStringLiteral("hosts profiles/active -> %1").arg(activeHost);
    const QString message = parts.isEmpty() ? tr("Consiglio settings updated")
                                            : tr("Consiglio settings saved: %1").arg(parts.join(QStringLiteral(", ")));
    const ConfigHistory::Result result = ConfigHistory::instance().settingsChanged(message);

    // Update live state and baselines.
    const bool wasAuto = autoRestartDiffer;
    const bool wasExe = exeDiffer;
    const bool wasHost = hostsDiffer;
    const bool wasSpell = spellDiffer;
    m_baseMode = m_draftMode;
    m_baseScale = newScale;
    m_draftScale = newScale;
    m_baseChat = m_draftChat;
    m_baseThinking = m_draftThinking;
    m_baseTool = m_draftTool;
    m_baseAutoRestart = m_draftAutoRestart;
    m_baseSpell = m_draftSpell;
    m_baseExecutable = newExe;
    m_baseHosts = persistHosts;
    m_draftHosts = persistHosts;
    m_baseActiveHost = activeHost;
    m_draftActiveHost = activeHost;

    Theme::instance().applyState(m_draftMode, newScale);
    if (m_fonts) m_fonts->applyValues(m_draftChat, m_draftThinking, m_draftTool);
    m_syncing = true;
    if (m_override) {
        const QSignalBlocker block(m_override);
        m_override->setText(newExe);
    }
    if (m_remoteHosts) {
        fillHostCombo();
        loadHostFields();
    }
    m_syncing = false;
    m_saved = true;
    updateDirty();
    if (!result.ok() && m_dirtyLabel) {
        // The bytes are already in QSettings, but surface a commit warning.
        m_dirtyLabel->setText(tr("Saved, but config history failed: %1")
                                  .arg(result.error.isEmpty() ? result.warning : result.error));
        m_dirtyLabel->setProperty("role", QStringLiteral("warning"));
        m_dirtyLabel->style()->unpolish(m_dirtyLabel);
        m_dirtyLabel->style()->polish(m_dirtyLabel);
    }
    if (wasAuto) emit autoRestartChanged(m_baseAutoRestart);
    if (wasExe) emit executableChanged();
    if (wasHost) emit connectionChanged();
    if (wasSpell) emit spellCheckChanged(m_baseSpell);
    emit settingsSaved();
    return true;
}

void SettingsDialog::fillHostCombo() {
    if (!m_remoteHosts) return;
    const QString wanted = m_draftActiveHost.isEmpty() ? QString::fromLatin1(HostManager::localId())
                                                       : m_draftActiveHost;
    {
        const QSignalBlocker block(m_remoteHosts);
        m_remoteHosts->clear();
        for (const HostProfile &p : qAsConst(m_draftHosts))
            m_remoteHosts->addItem(p.isLocal() ? tr("This machine") : p.displayName(), p.id);
        int idx = m_remoteHosts->findData(wanted);
        if (idx < 0) idx = m_remoteHosts->findData(QString::fromLatin1(HostManager::localId()));
        if (idx >= 0) m_remoteHosts->setCurrentIndex(idx);
    }
    const int idx = m_remoteHosts->currentIndex();
    if (idx >= 0) m_draftActiveHost = m_remoteHosts->itemData(idx).toString();
}

int SettingsDialog::draftHostIndex(const QString &id) const {
    for (int i = 0; i < m_draftHosts.size(); ++i)
        if (m_draftHosts.at(i).id == id) return i;
    return -1;
}

void SettingsDialog::loadHostFields() {
    if (!m_remoteHosts || !m_remoteDestination) return;
    int idx = draftHostIndex(m_draftActiveHost);
    if (idx < 0) idx = draftHostIndex(QString::fromLatin1(HostManager::localId()));
    if (idx < 0) return;
    const HostProfile p = m_draftHosts.at(idx);
    const bool remote = !p.isLocal();
    {
        const QSignalBlocker b1(m_remoteDestination);
        const QSignalBlocker b2(m_remoteOptions);
        const QSignalBlocker b3(m_remoteLauncher);
        m_remoteDestination->setEnabled(remote);
        m_remoteOptions->setEnabled(remote);
        m_remoteLauncher->setEnabled(remote);
        m_remoteDestination->setText(p.destination);
        m_remoteOptions->setText(p.options);
        m_remoteLauncher->setText(p.launcher);
    }
    if (m_remoteRemove) m_remoteRemove->setEnabled(remote);
    if (m_remoteResult) m_remoteResult->setText(QString());
    if (m_remoteSpinner) m_remoteSpinner->setVisible(false);
}

void SettingsDialog::restyle() {
    if (!m_nav) return;
    const double scale = th().scale();
    const QFontMetrics fm(m_nav->font());
    int widest = 0;
    for (int i = 0; i < m_nav->count(); ++i)
        widest = qMax(widest, fm.horizontalAdvance(m_nav->item(i)->text()));
    m_nav->setIconSize(QSize(th().px(17), th().px(17)));
    // Enough for the icon, the longest page name and the list margins; the
    // column grows with the interface scale instead of clipping labels.
    const int navWidth = qMax(th().px(208), widest + th().px(17) + th().px(56));
    m_nav->setFixedWidth(navWidth);
    for (int i = 0; i < m_nav->count(); ++i)
        m_nav->item(i)->setSizeHint(QSize(0, th().px(36)));
    for (auto *s : qAsConst(m_fontSpins)) {
        s->setMinimumWidth(th().px(116));
        s->adjustSize();
    }
    setMinimumSize(th().px(360), th().px(280));
    updateCompactChrome();
    if (isVisible() && !qFuzzyCompare(scale, m_scaleAtLayout)) {
        const double ratio = scale / qMax(0.01, m_scaleAtLayout);
        int w = qRound(width() * ratio);
        int h = qRound(height() * ratio);
        if (const QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen()) {
            const QRect avail = scr->availableGeometry();
            w = qMin(w, qRound(avail.width() * 0.96));
            h = qMin(h, qRound(avail.height() * 0.96));
        }
        w = qMax(w, minimumWidth());
        h = qMax(h, minimumHeight());
        resize(w, h);
    }
    m_scaleAtLayout = scale;
}

void SettingsDialog::showEvent(QShowEvent *event) {
    QDialog::showEvent(event);
    fitToScreen();
    updateCompactChrome();
}

void SettingsDialog::resizeEvent(QResizeEvent *event) {
    QDialog::resizeEvent(event);
    updateCompactChrome();
}

void SettingsDialog::fitToScreen() {
    QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen();
    if (!scr) return;
    const QRect avail = scr->availableGeometry();
    int w = qMin(width(), qRound(avail.width() * 0.96));
    int h = qMin(height(), qRound(avail.height() * 0.96));
    w = qMax(w, minimumWidth());
    h = qMax(h, minimumHeight());
    if (w != width() || h != height()) resize(w, h);
    if (!m_screenFitted) {
        m_screenFitted = true;
        QPoint p = avail.center() - QPoint(w / 2, h / 2);
        p.setX(qBound(avail.left(), p.x(), qMax(avail.left(), avail.right() - w + 1)));
        p.setY(qBound(avail.top(), p.y(), qMax(avail.top(), avail.bottom() - h + 1)));
        move(p);
    }
}

void SettingsDialog::updateCompactChrome() {
    const bool compact = width() < th().px(760);
    if (m_footerHint) m_footerHint->setVisible(!compact);
    if (m_footer) m_footer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

void SettingsDialog::showPage(const QString &id) {
    const int idx = m_pageIds.indexOf(id);
    if (idx >= 0) m_nav->setCurrentRow(idx);
}

QString SettingsDialog::currentPage() const { return m_pageIds.value(m_nav->currentRow()); }

void SettingsDialog::checkForUpdates() {
    showPage(QStringLiteral("agent"));
    if (!m_outputCard) return;
    runToOutput(tr("Checking for updates…"), {"update", "--check"}, 120000);
}

QWidget *SettingsDialog::page(const QString &title, const QString &subtitle, QWidget **content,
                              QVBoxLayout **layout) {
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setMinimumSize(0, 0);
    scroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    auto *w = new QWidget(scroll);
    w->setObjectName("settingsPage");
    w->setMinimumSize(0, 0);
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(th().px(28), th().px(14), th().px(28), th().px(14));
    l->setSpacing(th().px(8));
    auto *t = new QLabel(title, w);
    t->setProperty("role", "title");
    l->addWidget(t);
    if (!subtitle.isEmpty()) l->addWidget(label(subtitle, "muted", w));
    l->addSpacing(th().px(4));
    scroll->setWidget(w);
    *content = w;
    *layout = l;
    return scroll;
}

// ─── Appearance ───────────────────────────────────────────────────────────

QWidget *SettingsDialog::buildAppearance() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Appearance"),
                               tr("How Consiglio looks. Theme, size and text sizes preview live; "
                                  "Save persists them and Cancel reverts the preview."),
                               &w, &l);
    m_baseMode = m_draftMode = th().mode();
    m_baseScale = m_draftScale = th().scale();
    m_baseChat = m_draftChat = m_fonts ? m_fonts->chatPx() : 16;
    m_baseThinking = m_draftThinking = m_fonts ? m_fonts->thinkingPx() : 15;
    m_baseTool = m_draftTool = m_fonts ? m_fonts->toolPx() : 13;
    m_baseSpell = m_draftSpell = QSettings().value(QStringLiteral("spellcheck/enabled"), true).toBool();

    QVBoxLayout *cl;
    auto *themeCard = card(w, &cl);
    auto *themeRow = new QWidget(themeCard);
    auto *tr_ = new QHBoxLayout(themeRow);
    tr_->setContentsMargins(0, 0, 0, 0);
    tr_->setSpacing(th().px(6));
    m_themeGroup = new QButtonGroup(this);
    struct T { Theme::Mode mode; const char *icon; QString text; QString tip; };
    const QList<T> modes = {
        {Theme::Mode::System, "monitor", tr("System"), tr("Follow the desktop's light/dark setting")},
        {Theme::Mode::Light, "sun", tr("Light"), tr("Always use the light theme")},
        {Theme::Mode::Dark, "moon", tr("Dark"), tr("Always use the dark theme")},
    };
    for (const auto &m : modes) {
        auto *b = new QPushButton(th().icon(m.icon), m.text, themeRow);
        b->setCheckable(true);
        b->setProperty("role", "chip");
        b->setCursor(Qt::PointingHandCursor);
        b->setObjectName(QStringLiteral("theme-") + Theme::modeName(m.mode));
        b->setChecked(th().mode() == m.mode);
        ui::describe(b, tr("%1 theme").arg(m.text), m.tip);
        m_themeGroup->addButton(b, int(m.mode));
        tr_->addWidget(b);
    }
    connect(m_themeGroup, QOverload<int>::of(&QButtonGroup::buttonClicked), this,
            [this](int id) {
                if (m_syncing) return;
                m_draftMode = Theme::Mode(id);
                showAppearancePreview();
                updateDirty();
            });
    cl->addWidget(settingRow(tr("Theme"), tr("Light, dark, or match your desktop."), themeRow, themeCard));
    cl->addWidget(divider(themeCard));

    auto *scaleBox = new QWidget(themeCard);
    auto *sl = new QHBoxLayout(scaleBox);
    sl->setContentsMargins(0, 0, 0, 0);
    m_scale = new QSlider(Qt::Horizontal, scaleBox);
    m_scale->setObjectName(QStringLiteral("interfaceScale"));
    m_scale->setRange(85, 160);
    m_scale->setSingleStep(5);
    m_scale->setPageStep(10);
    m_scale->setValue(qRound(th().scale() * 100));
    m_scale->setFixedWidth(th().px(200));
    ui::describe(m_scale, tr("Interface size"), ui::withShortcut(tr("Zoom in"), QKeySequence::ZoomIn));
    m_scaleLabel = new QLabel(QStringLiteral("%1%").arg(m_scale->value()), scaleBox);
    m_scaleLabel->setObjectName(QStringLiteral("interfaceScaleLabel"));
    m_scaleLabel->setMinimumWidth(th().px(44));
    m_scaleLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    sl->addWidget(m_scale);
    sl->addWidget(m_scaleLabel);
    connect(m_scale, &QSlider::valueChanged, this, [this](int v) {
        m_scaleLabel->setText(QStringLiteral("%1%").arg(v));
        if (m_syncing) return;
        m_draftScale = v / 100.0;
        updateDirty();
    });
    connect(m_scale, &QSlider::sliderReleased, this, [this]() {
        m_draftScale = m_scale->value() / 100.0;
        showAppearancePreview();
        updateDirty();
    });
    connect(m_scale, &QSlider::actionTriggered, this, [this](int action) {
        if (action != QAbstractSlider::SliderMove) {
            QTimer::singleShot(0, this, [this]() {
                m_draftScale = m_scale->value() / 100.0;
                showAppearancePreview();
                updateDirty();
            });
        }
    });
    cl->addWidget(settingRow(tr("Interface size"), tr("Scales all text and controls (Ctrl + / Ctrl − / Ctrl 0)."),
                             scaleBox, themeCard));
    l->addWidget(themeCard);

    l->addWidget(label(tr("CONVERSATION TEXT"), "section", w));
    auto *textCard = card(w, &cl);
    auto spin = [this](int value, const QString &name) {
        auto *s = new QSpinBox(this);
        s->setRange(10, 32);
        s->setSuffix(tr(" px"));
        s->setValue(value);
        s->setMinimumWidth(th().px(116));
        s->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        s->setAccessibleName(name);
        m_fontSpins << s;
        return s;
    };
    m_chatPx = spin(m_fonts ? m_fonts->chatPx() : 16, tr("Conversation text size"));
    m_thinkingPx = spin(m_fonts ? m_fonts->thinkingPx() : 15, tr("Reasoning text size"));
    m_toolPx = spin(m_fonts ? m_fonts->toolPx() : 13, tr("Tool output text size"));
    m_chatPx->setObjectName(QStringLiteral("chatPxSpin"));
    m_thinkingPx->setObjectName(QStringLiteral("thinkingPxSpin"));
    m_toolPx->setObjectName(QStringLiteral("toolPxSpin"));
    cl->addWidget(settingRow(tr("Messages"), tr("Your prompts and Hermes's answers."), m_chatPx, textCard));
    cl->addWidget(divider(textCard));
    cl->addWidget(settingRow(tr("Reasoning"), tr("The collapsible “Thinking” stream."), m_thinkingPx, textCard));
    cl->addWidget(divider(textCard));
    cl->addWidget(settingRow(tr("Tool output"), tr("Commands Hermes runs and their output."), m_toolPx, textCard));
    connect(m_chatPx, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        if (m_syncing) return;
        m_draftChat = v;
        showFontsPreview();
        updateDirty();
    });
    connect(m_thinkingPx, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        if (m_syncing) return;
        m_draftThinking = v;
        showFontsPreview();
        updateDirty();
    });
    connect(m_toolPx, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        if (m_syncing) return;
        m_draftTool = v;
        showFontsPreview();
        updateDirty();
    });
    auto *resetRow = new QHBoxLayout();
    resetRow->addStretch();
    auto *reset = button(tr("Restore Defaults"), "rotate-ccw", tr("Reset size and text sizes (staged; Save applies)"),
                         textCard, "ghost");
    connect(reset, &QPushButton::clicked, this, [this]() {
        const bool wasSyncing = m_syncing;
        m_syncing = true;
        m_chatPx->setValue(16);
        m_thinkingPx->setValue(15);
        m_toolPx->setValue(13);
        m_scale->setValue(100);
        m_scaleLabel->setText(QStringLiteral("100%"));
        m_draftChat = 16;
        m_draftThinking = 15;
        m_draftTool = 13;
        m_draftScale = 1.0;
        m_syncing = wasSyncing;
        showAppearancePreview();
        showFontsPreview();
        updateDirty();
    });
    resetRow->addWidget(reset);
    cl->addLayout(resetRow);
    l->addWidget(textCard);

    l->addWidget(label(tr("SPELL CHECK"), "section", w));
    QVBoxLayout *scl;
    auto *spellCard = card(w, &scl);
    m_spellCheck = new QCheckBox(spellCard);
    m_spellCheck->setObjectName(QStringLiteral("spellCheckToggle"));
    m_spellCheck->setChecked(m_baseSpell);
    ui::describe(m_spellCheck, tr("Check spelling"),
                 tr("Underline misspelled words while typing in the composer (staged; Save applies)"));
    connect(m_spellCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (m_syncing) return;
        m_draftSpell = on;
        updateDirty();
    });
    scl->addWidget(settingRow(tr("Check spelling"),
                              tr("Underline misspelled words in the composer. Staged — Save applies."),
                              m_spellCheck, spellCard));
    l->addWidget(spellCard);
    l->addStretch(1);
    return pageWidget;
}

// ─── Session ──────────────────────────────────────────────────────────────

QWidget *SettingsDialog::buildSession() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Session"),
                               tr("Options Hermes offers for the current session. The list comes from Hermes "
                                  "itself, so new options appear here after an update. Session options apply "
                                  "immediately to the running session (they are not staged by Save)."),
                               &w, &l);
    m_sessionContent = new QWidget(w);
    m_sessionLayout = new QVBoxLayout(m_sessionContent);
    m_sessionLayout->setContentsMargins(0, 0, 0, 0);
    m_sessionLayout->setSpacing(th().px(12));
    l->addWidget(m_sessionContent);
    l->addStretch(1);
    rebuildSession();
    return pageWidget;
}

void SettingsDialog::rebuildSession() {
    if (!m_sessionLayout) return;
    while (QLayoutItem *item = m_sessionLayout->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
    QVBoxLayout *cl;
    auto *c = card(m_sessionContent, &cl);
    if (!m_client || !m_client->isReady()) {
        auto *row = new QHBoxLayout();
        auto *icon = new QLabel(c);
        icon->setPixmap(th().pixmap("message-square", th().px(20)));
        row->addWidget(icon, 0, Qt::AlignTop);
        auto *text = new QVBoxLayout();
        auto *t = new QLabel(tr("No active session"), c);
        t->setStyleSheet("font-weight: 600;");
        text->addWidget(t);
        text->addWidget(label(tr("Start a session to choose the model, reasoning effort and approval mode."),
                              "muted", c));
        row->addLayout(text, 1);
        cl->addLayout(row);
        m_sessionLayout->addWidget(c);
        return;
    }
    const auto options = m_client->configOptions();
    bool first = true;
    for (const auto &opt : options) {
        if (opt.type != "select" || opt.choices.isEmpty()) continue;
        if (!first) cl->addWidget(divider(c));
        first = false;
        auto *combo = new ui::ElidedCombo(c);
        combo->setMinimumWidth(th().px(200));
        combo->setMaximumWidth(th().px(280));
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(14);
        QString lastGroup;
        for (const auto &choice : opt.choices) {
            if (!choice.group.isEmpty() && choice.group != lastGroup) {
                combo->insertSeparator(combo->count());
                lastGroup = choice.group;
            }
            const QString text = ui::displayChoice(choice.name.isEmpty() ? choice.value : choice.name);
            combo->addItem(text, choice.value);
            const QString tip = choice.description.isEmpty() ? text : text + QStringLiteral(" — ") + choice.description;
            combo->setItemData(combo->count() - 1, tip, Qt::ToolTipRole);
        }
        combo->setCurrentIndex(qMax(0, combo->findData(opt.currentValue)));
        combo->setAccessibleName(opt.name);
        combo->setToolTip(combo->currentText());
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), combo,
                [combo]() { combo->setToolTip(combo->currentText()); });
        const QString id = opt.id;
        connect(combo, QOverload<int>::of(&QComboBox::activated), this, [this, combo, id](int idx) {
            m_client->setConfigOption(id, combo->itemData(idx).toString());
        });
        cl->addWidget(settingRow(opt.name.isEmpty() ? opt.id : opt.name, opt.description, combo, c));
    }
    // Legacy modes, only when no config option covers the mode.
    bool hasModeOption = false;
    for (const auto &opt : options) hasModeOption |= opt.category == "mode";
    const auto modes = m_client->sessionModes();
    if (!hasModeOption && !modes.isEmpty()) {
        if (!first) cl->addWidget(divider(c));
        first = false;
        auto *combo = new ui::ElidedCombo(c);
        combo->setMaximumWidth(th().px(280));
        combo->setAccessibleName(tr("Mode"));
        for (const auto &m : modes) combo->addItem(ui::displayChoice(m.name.isEmpty() ? m.id : m.name), m.id);
        combo->setCurrentIndex(qMax(0, combo->findData(m_client->currentModeId())));
        connect(combo, QOverload<int>::of(&QComboBox::activated), this,
                [this, combo](int idx) { m_client->setMode(combo->itemData(idx).toString()); });
        cl->addWidget(settingRow(tr("Mode"), tr("How Hermes handles edits and approvals."), combo, c));
    }
    if (first) cl->addWidget(label(tr("This Hermes version doesn't offer session options over ACP."), "muted", c));
    m_sessionLayout->addWidget(c);

    QVBoxLayout *il;
    auto *info = card(m_sessionContent, &il);
    auto *grid = new QFormLayout();
    grid->setHorizontalSpacing(th().px(16));
    grid->setVerticalSpacing(th().px(6));
    auto mono = [info](const QString &text) {
        auto *v = new QLabel(ui::softWrap(text), info);
        v->setToolTip(text);   // soft-wrapped for display; the tooltip has the exact value
        v->setProperty("role", "mono");
        v->setWordWrap(true);
        return v;
    };
    grid->addRow(label(tr("Session ID"), "muted", info), mono(m_client->sessionId()));
    grid->addRow(label(tr("Workspace"), "muted", info), mono(m_client->sessionCwd()));
    il->addLayout(grid);
    m_sessionLayout->addWidget(info);
}

// ─── Hermes Agent ─────────────────────────────────────────────────────────

QWidget *SettingsDialog::buildAgent() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Hermes Agent"),
                               tr("The Hermes install Consiglio talks to. Hermes updates itself; Consiglio "
                                  "finds it again on every launch and reconnects after an update. The executable "
                                  "override and reconnect option are staged; page action buttons run immediately."),
                               &w, &l);
    m_baseAutoRestart = m_draftAutoRestart = QSettings().value(QStringLiteral("hermes/autoRestart"), true).toBool();
    m_baseExecutable = m_draftExecutable = HermesCli::executableOverride();
    QVBoxLayout *cl;
    auto *status = card(w, &cl);
    auto *top = new QHBoxLayout();
    top->setSpacing(th().px(10));
    m_agentDot = new ui::StatusDot(status);
    top->addWidget(m_agentDot);
    m_agentStatus = new QLabel(status);
    m_agentStatus->setObjectName(QStringLiteral("settingsAgentStatus"));
    m_agentStatus->setProperty("role", "heading");
    m_agentStatus->setWordWrap(true);
    top->addWidget(m_agentStatus, 1);
    auto *restart = button(tr("Restart Agent"), "refresh-cw",
                           tr("Relaunch Hermes (picks up a new version) and reopen the session"), status);
    restart->setObjectName(QStringLiteral("settingsRestartAgent"));
    connect(restart, &QPushButton::clicked, this, [this]() { emit restartRequested(); });
    top->addWidget(restart);
    cl->addLayout(top);
    m_agentDetail = label(QString(), "muted", status);
    m_agentDetail->setObjectName(QStringLiteral("settingsAgentDetail"));
    cl->addWidget(m_agentDetail);
    m_capsRow = new QWidget(status);
    new ui::FlowLayout(m_capsRow, th().px(6), th().px(6));
    cl->addWidget(m_capsRow);
    l->addWidget(status);

    l->addWidget(label(tr("UPDATES & HEALTH"), "section", w));
    auto *health = card(w, &cl);
    auto *hrowBox = new QWidget(health);
    auto *hrow = new ui::FlowLayout(hrowBox, th().px(8), th().px(8));
    hrow->setContentsMargins(0, 0, 0, 0);
    auto *check = button(tr("Check for Updates"), "download", tr("hermes update --check"), health);
    auto *update = button(tr("Update Hermes…"), "rocket", tr("Run hermes update, then restart the agent"), health);
    update->setObjectName(QStringLiteral("settingsUpdateHermes"));
    auto *doctor = button(tr("Run Doctor"), "heart-pulse", tr("hermes doctor — diagnose the install"), health);
    auto *statusBtn = button(tr("Status"), "activity", tr("hermes status"), health);
    for (auto *b : {check, update, doctor, statusBtn}) {
        hrow->addWidget(b);
        m_cliButtons << b;
    }
    cl->addWidget(hrowBox);
    cl->addWidget(label(tr("These actions run immediately and are not staged by Save."), "faint", health));
    connect(check, &QPushButton::clicked, this, &SettingsDialog::checkForUpdates);
    connect(doctor, &QPushButton::clicked, this, [this]() { runToOutput(tr("Running hermes doctor…"), {"doctor"}); });
    connect(statusBtn, &QPushButton::clicked, this, [this]() { runToOutput(tr("hermes status"), {"status"}); });
    connect(update, &QPushButton::clicked, this, &SettingsDialog::confirmAndUpdateHermes);

    m_outputCard = new QWidget(health);
    auto *ol = new QVBoxLayout(m_outputCard);
    ol->setContentsMargins(0, th().px(4), 0, 0);
    ol->setSpacing(th().px(6));
    auto *orow = new QHBoxLayout();
    m_outputSpinner = new ui::Spinner(m_outputCard, 14);
    orow->addWidget(m_outputSpinner);
    m_outputTitle = new QLabel(m_outputCard);
    m_outputTitle->setProperty("role", "muted");
    orow->addWidget(m_outputTitle, 1);
    ol->addLayout(orow);
    m_output = new QPlainTextEdit(m_outputCard);
    m_output->setObjectName(QStringLiteral("settingsCliOutput"));
    m_output->setReadOnly(true);
    m_output->setMinimumHeight(th().px(150));
    m_output->setAccessibleName(tr("Command output"));
    QFont mono(QStringLiteral("monospace"));
    mono.setStyleHint(QFont::Monospace);
    mono.setPixelSize(th().px(12));
    m_output->setFont(mono);
    ol->addWidget(m_output);
    m_outputCard->setVisible(false);
    cl->addWidget(m_outputCard);
    l->addWidget(health);

    l->addWidget(label(tr("PROVIDER & MODEL"), "section", w));
    auto *prov = card(w, &cl);
    m_authLabel = label(QString(), "muted", prov);
    cl->addWidget(m_authLabel);
    m_hermesDefault = label(ProviderState::instance().globalDisplayLine(), "faint", prov);
    m_hermesDefault->setObjectName(QStringLiteral("settingsHermesDefault"));
    m_hermesDefault->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_hermesDefault->setToolTip(tr("Hermes default for new sessions from config.yaml (model.provider, "
                                   "model.base_url, model.default); changes new sessions, not the Model for this "
                                   "session (this tab) or its next turn"));
    cl->addWidget(m_hermesDefault);
    m_hermesDefaultWarning = label(ProviderState::instance().globalMismatchWarning(), "warning", prov);
    m_hermesDefaultWarning->setObjectName(QStringLiteral("settingsHermesDefaultWarning"));
    m_hermesDefaultWarning->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_hermesDefaultWarning->setVisible(!ProviderState::instance().globalMismatchWarning().isEmpty());
    cl->addWidget(m_hermesDefaultWarning);
    ProviderState::instance().refreshGlobal(this);
    auto *prowBox = new QWidget(prov);
    auto *prow = new ui::FlowLayout(prowBox, th().px(8), th().px(8));
    prow->setContentsMargins(0, 0, 0, 0);
    auto *setup = button(tr("Configure Provider…"), "log-in",
                         tr("Open Hermes's provider setup in a terminal"), prov, "primary");
    auto *model = button(tr("Choose Default Model…"), "cpu", tr("hermes model, in a terminal"), prov);
    auto *wizard = button(tr("Setup Wizard…"), "wand-sparkles", tr("hermes setup, in a terminal"), prov);
    prow->addWidget(setup);
    prow->addWidget(model);
    prow->addWidget(wizard);
    cl->addWidget(prowBox);
    connect(setup, &QPushButton::clicked, this, [this]() {
        QList<QStringList> advertised;
        if (m_client) {
            for (const auto &m : m_client->authMethods()) {
                if (m.type == "terminal" && !m.args.isEmpty()) advertised << m.args;
            }
        }
        openHermesWizard(HermesCli::providerSetupArgs(advertised));
    });
    connect(model, &QPushButton::clicked, this, [this]() { openHermesWizard({"model"}); });
    connect(wizard, &QPushButton::clicked, this, [this]() { openHermesWizard({"setup"}); });
    l->addWidget(prov);

    l->addWidget(label(tr("EXECUTABLE"), "section", w));
    auto *exe = card(w, &cl);
    m_resolved = new QLabel(exe);
    m_resolved->setProperty("role", "mono");
    m_resolved->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_resolved->setWordWrap(true);
    m_resolved->setMinimumWidth(1);   // long paths have no break points; let the label wrap anywhere
    m_resolved->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    cl->addWidget(settingRow(tr("In use"), QString(), nullptr, exe));
    cl->addWidget(m_resolved);
    cl->addWidget(divider(exe));
    auto *overrideRow = new QWidget(exe);
    auto *orl = new QHBoxLayout(overrideRow);
    orl->setContentsMargins(0, 0, 0, 0);
    orl->setSpacing(th().px(6));
    m_override = new QLineEdit(m_draftExecutable, overrideRow);
    m_override->setPlaceholderText(tr("Automatic — $HERMES_BIN, then PATH (recommended)"));
    m_override->setClearButtonEnabled(true);
    ui::describe(m_override, tr("Hermes executable override"),
                 tr("Leave empty so Consiglio follows `hermes update` automatically"));
    auto *browse = button(tr("Browse…"), "folder-open", tr("Choose the hermes executable"), overrideRow);
    orl->addWidget(m_override, 1);
    orl->addWidget(browse);
    cl->addWidget(label(tr("Override (optional)"), QString(), exe));
    cl->addWidget(overrideRow);
    cl->addWidget(label(tr("Pinning a path stops Consiglio from following updates that move Hermes. "
                           "Staged — Save applies it; takes effect on the next agent restart."), "faint", exe));
    cl->addWidget(divider(exe));
    auto *redetect = button(tr("Detect Hermes again…"), "search", tr("Show the first-run Hermes setup again: "
                            "find an existing Hermes and choose how to use it"), exe);
    cl->addWidget(settingRow(tr("First-run setup"),
                             tr("Finds an existing Hermes and asks before installing or changing anything."),
                             redetect, exe));
    connect(redetect, &QPushButton::clicked, this, [this]() {
        const auto env = HermesSetup::Environment::current();
        HermesSetupDialog dlg(env, HermesSetup::detect(env), this);
        if (dlg.exec() == QDialog::Accepted || dlg.savedChoice() != HermesSetup::Choice::None) {
            const QString savedExe = HermesCli::executableOverride();
            {
                const QSignalBlocker block(m_override);
                m_override->setText(savedExe);
            }
            m_baseExecutable = savedExe;
            m_draftExecutable = savedExe;
            refreshAgent();
            updateDirty();
            emit executableChanged();
        }
    });
    connect(browse, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getOpenFileName(this, tr("Choose the hermes executable"),
                                                       QFileInfo(HermesCli::executable()).absolutePath());
        if (!f.isEmpty()) m_override->setText(f);
    });
    connect(m_override, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (m_syncing) return;
        m_draftExecutable = text.trimmed();
        updateDirty();
    });
    connect(m_override, &QLineEdit::editingFinished, this, [this]() {
        if (m_syncing) return;
        m_draftExecutable = m_override->text().trimmed();
        updateDirty();
    });
    cl->addWidget(divider(exe));
    m_autoRestart = new QCheckBox(tr("Reconnect automatically"), exe);
    m_autoRestart->setObjectName(QStringLiteral("autoRestartCheck"));
    m_autoRestart->setChecked(m_baseAutoRestart);
    ui::describe(m_autoRestart, tr("Reconnect automatically"),
                 tr("Relaunch Hermes with backoff and reopen the session if it exits unexpectedly "
                    "(staged; Save applies)"));
    connect(m_autoRestart, &QCheckBox::toggled, this, [this](bool on) {
        if (m_syncing) return;
        m_draftAutoRestart = on;
        updateDirty();
    });
    cl->addWidget(m_autoRestart);
    cl->addWidget(label(tr("If Hermes exits (for example while it updates itself), Consiglio relaunches it "
                           "and reopens your session. Staged — Save applies."), "faint", exe));
    l->addWidget(exe);
    l->addStretch(1);
    refreshAgent();
    return pageWidget;
}

void SettingsDialog::refreshAgent() {
    if (!m_agentStatus) return;
    const bool connected = m_client && m_client->isConnected();
    m_agentDot->setState(connected ? "ok" : "error");
    if (connected) {
        const QString name = m_client->agentName().isEmpty() ? tr("Hermes") : m_client->agentName();
        m_agentStatus->setText(m_client->agentVersion().isEmpty()
                                   ? tr("Connected to %1").arg(name)
                                   : tr("Connected to %1 %2").arg(name, m_client->agentVersion()));
        m_agentDetail->setText(tr("ACP protocol v%1 · %2")
                                   .arg(m_client->agentProtocolVersion())
                                   .arg(m_client->isReady() ? tr("session active") : tr("no session")));
    } else {
        m_agentStatus->setText(tr("Not connected"));
        m_agentDetail->setText(m_agentError.isEmpty()
                                   ? tr("Consiglio couldn't reach Hermes. Check that it's installed, then restart the agent.")
                                   : m_agentError);
    }
    // Capabilities as badges.
    auto *flow = m_capsRow->layout();
    while (QLayoutItem *item = flow->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
    if (connected) {
        const QJsonObject caps = m_client->agentCapabilities();
        QStringList names;
        if (caps.value("loadSession").toBool()) names << tr("Load sessions");
        const QJsonObject sc = caps.value("sessionCapabilities").toObject();
        if (sc.contains("resume")) names << tr("Resume");
        if (sc.contains("list")) names << tr("Session list");
        if (sc.contains("fork")) names << tr("Fork");
        if (caps.value("promptCapabilities").toObject().value("image").toBool()) names << tr("Images");
        for (const QString &n : names) {
            auto *b = new QLabel(n, m_capsRow);
            b->setProperty("role", "badge");
            flow->addWidget(b);
        }
    }
    const QString resolvedPath = m_client && !m_client->resolvedExecutable().isEmpty() ? m_client->resolvedExecutable()
                                                                                       : HermesCli::executable();
    // Zero-width spaces after separators let a long path wrap instead of
    // widening the page.
    m_resolved->setText(QString(resolvedPath).replace(QLatin1Char('/'), QStringLiteral("/\u200B")));
    m_resolved->setToolTip(resolvedPath);
    QString auth;
    if (m_client) {
        for (const auto &m : m_client->authMethods()) {
            auth = m.description.isEmpty() ? m.name : m.name + QStringLiteral(" — ") + m.description;
            break;
        }
    }
    m_authLabel->setText(auth.isEmpty()
                             ? tr("Hermes needs a model provider (an API key, a provider login, or a local "
                                  "OpenAI-compatible server). Setup runs in a terminal.")
                             : auth);
    if (m_hermesDefault) {
        m_hermesDefault->setText(ProviderState::instance().globalDisplayLine());
        const ModelRef g = ProviderState::instance().globalDefault();
        if (g.valid) m_hermesDefault->setToolTip(g.tooltip());
    }
}

void SettingsDialog::confirmAndUpdateHermes() {
    // Detect what already exists before changing anything: an update runs
    // Hermes's own installer over this environment, so the user must see what
    // is there and choose explicitly. Detection is read-only.
    HermesSetup::Environment env = HermesSetup::Environment::current();
    const QString effectiveHome = HermesConfig::hermesHome();
    if (!effectiveHome.isEmpty()) env.hermesHome = effectiveHome;
    const QString launchExe = HermesSetup::launchExecutable();
    const QString launchProblem = launchExe.isEmpty() ? QString() : HermesSetup::executableProblem(launchExe);
    const bool launchUsable = !launchExe.isEmpty() && launchProblem.isEmpty();
    if (launchUsable) env.hermesBin = launchExe;
    else if (!launchExe.isEmpty()) env.hermesBin.clear();
    const HermesSetup::Detection detected = HermesSetup::detect(env, 4000);

    QString executable = !launchExe.isEmpty() ? launchExe : detected.executable;
    if (executable.isEmpty()) executable = HermesCli::executable();
    const bool executableUsable = !executable.isEmpty() && HermesSetup::executableProblem(executable).isEmpty();
    QString version = (launchExe.isEmpty() || launchUsable) ? detected.version : QString();
    if (version.isEmpty())
        version = executableUsable ? tr("unknown (couldn't read --version)") : tr("unknown (executable not usable)");
    const QString dataDir = !effectiveHome.isEmpty() ? effectiveHome : detected.dataDir;
    const QString dataLine = tr("config.yaml: %1 · .env (API keys): %2 · sessions (state.db): %3")
                                 .arg(detected.hasConfig ? tr("yes") : tr("no"),
                                      detected.hasKeys ? tr("yes") : tr("no"),
                                      detected.hasSessions ? tr("yes") : tr("no"));
    const bool canBackup = detected.hasConfig || detected.hasKeys;

    QStringList lines;
    lines << tr("Consiglio found an existing Hermes environment. Continuing modifies it in place.")
          << QString()
          << tr("Executable: %1").arg(executable.isEmpty() ? tr("not found") : executable);
    if (!launchProblem.isEmpty()) lines << tr("Executable problem: %1").arg(launchProblem);
    if (!detected.hermesBinProblem.isEmpty()) lines << detected.hermesBinProblem;
    lines << tr("Version: %1").arg(version)
          << tr("Data folder: %1").arg(dataDir.isEmpty() ? tr("not found") : dataDir)
          << tr("Existing data: %1").arg(dataLine)
          << QString()
          << tr("“hermes update” upgrades Hermes in place: it may replace its checkout, virtual "
                "environment and installed dependencies. Custom changes, patches or extra packages "
                "in that environment may be overwritten or lost. Custom settings in config.yaml are "
                "preserved by Hermes where possible.")
          << QString()
          << (canBackup
                  ? tr("Before updating, Consiglio will back up your config.yaml and .env to %1.")
                        .arg(HermesConfig::backupsDir())
                  : tr("No config.yaml or .env was found to back up."))
          << QString()
          << tr("Continue and update Hermes?");

    QMessageBox box(QMessageBox::Warning, tr("Update Hermes?"), lines.join(QLatin1Char('\n')),
                    QMessageBox::Cancel, this);
    box.setTextFormat(Qt::PlainText);
    box.setTextInteractionFlags(Qt::TextSelectableByMouse);
    QPushButton *go = box.addButton(canBackup ? tr("Back Up and Update") : tr("Update Hermes"),
                                    QMessageBox::AcceptRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.setEscapeButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != go) return;

    QStringList backedUp;
    QString backupError;
    HermesConfig::backupForUpdate(&backedUp, &backupError);
    if (!backupError.isEmpty()) {
        QMessageBox::warning(this, tr("Hermes update cancelled"),
                             tr("Consiglio couldn't back up the existing Hermes configuration, so the "
                                "update was cancelled.\n\n%1").arg(backupError));
        return;
    }
    const QString note = backedUp.isEmpty()
        ? tr("No config.yaml or .env existed to back up.")
        : tr("Backed up %1 to %2").arg(backedUp.join(QStringLiteral(", ")), HermesConfig::backupsDir());
    runToOutput(tr("Updating Hermes…"), {"update", "--yes"}, 20 * 60 * 1000, [this](int code) {
        if (code == 0) emit restartRequested();
    }, note);
}

void SettingsDialog::runToOutput(const QString &title, const QStringList &args, int timeoutMs,
                                 std::function<void(int)> after, const QString &note) {
    m_outputCard->setVisible(true);
    m_outputTitle->setText(title);
    m_outputSpinner->setVisible(true);
    m_outputSpinner->setRunning(true);
    m_output->setPlainText((note.isEmpty() ? QString() : note + QLatin1Char('\n'))
                           + QStringLiteral("$ hermes %1\n").arg(args.join(' ')));
    for (auto *b : m_cliButtons) b->setEnabled(false);
    QPointer<SettingsDialog> self(this);
    HermesCli::run(args, this,
        [self, title, after](int code, const QString &) {
            if (!self) return;
            self->m_outputSpinner->setRunning(false);
            self->m_outputSpinner->setVisible(false);
            self->m_outputTitle->setText(code == 0 ? tr("%1 — finished").arg(title.chopped(title.endsWith("…") ? 1 : 0))
                                                   : tr("%1 — exited with code %2")
                                                         .arg(title.chopped(title.endsWith("…") ? 1 : 0)).arg(code));
            for (auto *b : self->m_cliButtons) b->setEnabled(true);
            if (after) after(code);
        },
        timeoutMs,
        [self](const QString &chunk) {
            if (!self) return;
            self->m_output->moveCursor(QTextCursor::End);
            self->m_output->insertPlainText(ui::maskSecrets(chunk));
            self->m_output->moveCursor(QTextCursor::End);
        });
}

void SettingsDialog::openTerminal(const QStringList &args) {
    QString error;
    if (!HermesCli::openInTerminal(args, &error)) {
        QMessageBox box(QMessageBox::Information, tr("Open a terminal"), error, QMessageBox::Ok, this);
        box.setTextInteractionFlags(Qt::TextSelectableByMouse);
        box.exec();
    }
}

void SettingsDialog::openHermesWizard(const QStringList &args) {
    if (!HostManager::active().isLocal()) {
        openTerminal(args);   // the remote host's own config; not ours to back up
        return;
    }
    QString backup, error;
    if (!HermesConfig::prepareExternalEdit(this, QStringLiteral("hermes ") + args.join(QLatin1Char(' ')), &backup, &error)) {
        if (!error.isEmpty()) QMessageBox::warning(this, tr("Hermes setup"), error);
        return;
    }
    openTerminal(args);
}

// ─── Model provider: point Hermes at a local server ──────────────────────

QWidget *SettingsDialog::buildProvider() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Model Provider"),
                               tr("Set the Hermes default for new sessions (config.yaml): point Hermes at a model "
                                  "running on this computer or your network — Ollama, LM Studio, a llama.cpp server, "
                                  "or any OpenAI-compatible URL. No account, no key. This changes new sessions, not "
                                  "the open tab's Model for this session or its next turn."),
                               &w, &l);
    QVBoxLayout *cl;
    auto *c = card(w, &cl);
    auto *panel = new LocalProviderPanel(c);
    cl->addWidget(panel);
    l->addWidget(c);
    l->addWidget(label(tr("For a cloud provider (OpenRouter, Anthropic, OpenAI, Nous Portal…), use Configure "
                          "Provider… on the Hermes Agent page: keys stay in Hermes."), "faint", w));
    l->addWidget(label(tr("Scope: Hermes default for new sessions — “Use This Model” sets config.yaml for new "
                          "sessions and runs immediately after its confirmation; it is not queued by the dialog's "
                          "Save. To change only the Model for this session (this tab) or its next turn, use the "
                          "toolbar's session model picker."), "faint", w));
    l->addStretch(1);
    connect(panel, &LocalProviderPanel::applied, this, &SettingsDialog::providerChanged);
    connect(panel, &LocalProviderPanel::restored, this, [this]() {
        m_configLoaded = false;
        emit configRestored();
    });
    connect(panel, &LocalProviderPanel::setupRequested, this, [this]() { showPage(QStringLiteral("agent")); });
    return pageWidget;
}

// ─── Connection: which host runs Hermes ──────────────────────────────────

QWidget *SettingsDialog::buildConnection() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Connection"),
                               tr("Which machine runs Hermes. This machine by default; a saved SSH host "
                                  "connects to the Hermes installed there. Host selection and profile edits "
                                  "are staged — Save applies them; Test runs immediately."),
                               &w, &l);
    m_draftHosts = HostManager::profiles();
    m_draftActiveHost = HostManager::activeId();
    m_baseHosts = m_draftHosts;
    m_baseActiveHost = m_draftActiveHost;

    QVBoxLayout *cl;
    auto *c = card(w, &cl);

    auto *row = new QWidget(c);
    auto *rl = new QHBoxLayout(row);
    rl->setContentsMargins(0, 0, 0, 0);
    rl->setSpacing(th().px(8));
    m_remoteHosts = new ui::ElidedCombo(row);
    m_remoteHosts->setMinimumWidth(th().px(200));
    m_remoteHosts->setMaximumWidth(th().px(300));
    m_remoteHosts->setAccessibleName(tr("Host"));
    rl->addWidget(m_remoteHosts, 1);
    cl->addWidget(settingRow(tr("Run Hermes on"), tr("A different host is a reconnect, not a second window."),
                             row, c));

    // Actions sit on their own row: three buttons beside a combo do not fit a
    // 680 px page, and clipping a control is worse than adding a line.
    auto *actions = new QWidget(c);
    auto *al = new QHBoxLayout(actions);
    al->setContentsMargins(0, 0, 0, 0);
    al->setSpacing(th().px(8));
    m_remoteAdd = button(tr("Add Host…"), "plus", tr("Add a remote host over SSH"), actions);
    m_remoteRemove = button(tr("Remove"), "trash-2", tr("Forget the selected remote host"), actions);
    auto *test = button(tr("Test"), "network", tr("Run the lookup over SSH and report what it found"), actions);
    m_remoteSpinner = new ui::Spinner(actions, 14);
    m_remoteSpinner->setVisible(false);
    m_remoteResult = label(QString(), "faint", actions);
    m_remoteResult->setWordWrap(true);
    m_remoteResult->setTextInteractionFlags(Qt::TextSelectableByMouse);
    al->addWidget(m_remoteAdd);
    al->addWidget(m_remoteRemove);
    al->addWidget(test);
    al->addWidget(m_remoteSpinner);
    al->addWidget(m_remoteResult, 1);
    cl->addWidget(actions);
    cl->addWidget(divider(c));

    m_remoteDestination = new QLineEdit(c);
    m_remoteDestination->setMaximumWidth(th().px(300));
    m_remoteDestination->setPlaceholderText(tr("user@host, or a host from ~/.ssh/config"));
    m_remoteDestination->setClearButtonEnabled(true);
    ui::describe(m_remoteDestination, tr("SSH destination"),
                 tr("Anything ssh accepts as a host: user@host, a Host alias, or an address"));
    cl->addWidget(settingRow(tr("Destination"), tr("The machine that runs Hermes."), m_remoteDestination, c));

    m_remoteOptions = new QLineEdit(c);
    m_remoteOptions->setMaximumWidth(th().px(300));
    m_remoteOptions->setPlaceholderText(tr("-p 2222 -i ~/.ssh/id_ed25519"));
    m_remoteOptions->setClearButtonEnabled(true);
    ui::describe(m_remoteOptions, tr("Extra ssh options"),
                 tr("Optional ssh arguments, exactly as you would type them after `ssh`"));
    cl->addWidget(settingRow(tr("SSH options"), tr("Optional: port, identity file, jump host."),
                             m_remoteOptions, c));

    m_remoteLauncher = new QLineEdit(c);
    m_remoteLauncher->setMaximumWidth(th().px(300));
    m_remoteLauncher->setPlaceholderText(QStringLiteral("hermes"));
    m_remoteLauncher->setClearButtonEnabled(true);
    ui::describe(m_remoteLauncher, tr("Remote launcher"),
                 tr("The command to look up in the remote login shell"));
    cl->addWidget(settingRow(tr("Launcher"), tr("Consiglio looks it up on every connection; nothing is pinned."),
                             m_remoteLauncher, c));

    l->addWidget(c);

    l->addWidget(label(tr("Hermes keeps its configuration, keys and sessions on the machine it runs on. "
                          "SSH must already work non-interactively (key-based, no password prompt)."),
                       "faint", w));
    {
        // Earlier sshfs detection: remote workspaces and the Files pane browse
        // remote folders through sshfs, so say up front whether it's present.
        auto *sshfs = new QLabel(w);
        sshfs->setObjectName(QStringLiteral("connectionSshfsHint"));
        sshfs->setWordWrap(true);
        sshfs->setTextInteractionFlags(Qt::TextSelectableByMouse);
        if (RemoteMount::sshfsAvailable()) {
            sshfs->setProperty("role", "faint");
            sshfs->setText(tr("sshfs is installed: remote workspaces and the Files pane can mount remote folders."));
        } else {
            sshfs->setProperty("role", "warning");
            sshfs->setText(RemoteMount::sshfsMissingHint());
        }
        l->addWidget(sshfs);
    }
    l->addStretch(1);

    // ── behaviour ────────────────────────────────────────────────────────
    fillHostCombo();
    loadHostFields();

    connect(m_remoteHosts, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (m_syncing) return;
        const QString id = m_remoteHosts->currentData().toString();
        if (id.isEmpty()) return;
        m_draftActiveHost = id;
        loadHostFields();
        updateDirty();
    });

    connect(m_remoteAdd, &QPushButton::clicked, this, [this]() {
        HostProfile p;
        p.id = HostManager::newProfileId();
        m_draftHosts.append(p);
        m_draftActiveHost = p.id;
        fillHostCombo();
        loadHostFields();
        m_remoteDestination->setFocus();
        updateDirty();
    });

    connect(m_remoteRemove, &QPushButton::clicked, this, [this]() {
        const QString id = m_remoteHosts->currentData().toString();
        if (id.isEmpty() || id == QLatin1String(HostManager::localId())) return;
        const int idx = draftHostIndex(id);
        if (idx >= 0) m_draftHosts.removeAt(idx);
        if (m_draftActiveHost == id) m_draftActiveHost = QLatin1String(HostManager::localId());
        fillHostCombo();
        loadHostFields();
        updateDirty();
    });

    const auto syncFields = [this]() {
        if (m_syncing || !m_remoteHosts) return;
        const QString id = m_draftActiveHost;
        const int idx = draftHostIndex(id);
        if (idx < 0) return;
        HostProfile &p = m_draftHosts[idx];
        if (p.isLocal()) return;
        const QString oldDest = p.destination;
        p.destination = m_remoteDestination->text().trimmed();
        if (p.label.isEmpty() || p.label == oldDest) p.label = p.destination;
        p.options = m_remoteOptions->text().trimmed();
        p.launcher = m_remoteLauncher->text().trimmed();
        // Keep the host list readable while typing: the label follows the destination.
        const int row = m_remoteHosts->findData(id);
        const QSignalBlocker block(m_remoteHosts);
        if (row >= 0) m_remoteHosts->setItemText(row, p.displayName());
        updateDirty();
    };
    connect(m_remoteDestination, &QLineEdit::textChanged, this, [syncFields](const QString &) { syncFields(); });
    connect(m_remoteOptions, &QLineEdit::textChanged, this, [syncFields](const QString &) { syncFields(); });
    connect(m_remoteLauncher, &QLineEdit::textChanged, this, [syncFields](const QString &) { syncFields(); });
    connect(m_remoteDestination, &QLineEdit::editingFinished, this, [this, syncFields]() {
        if (m_remoteDestination->text().trimmed() != m_remoteDestination->text()) {
            const QSignalBlocker block(m_remoteDestination);
            m_remoteDestination->setText(m_remoteDestination->text().trimmed());
        }
        syncFields();
    });
    connect(m_remoteOptions, &QLineEdit::editingFinished, this, [syncFields]() { syncFields(); });
    connect(m_remoteLauncher, &QLineEdit::editingFinished, this, [syncFields]() { syncFields(); });
    connect(test, &QPushButton::clicked, this, &SettingsDialog::testConnection);

    return pageWidget;
}

void SettingsDialog::testConnection() {
    if (!m_remoteResult) return;
    const int idx = draftHostIndex(m_draftActiveHost);
    const HostProfile p = idx >= 0 ? m_draftHosts.at(idx) : HostProfile();
    if (p.isLocal() || p.id.isEmpty()) {
        m_remoteResult->setText(tr("This machine is the local default — nothing to look up."));
        return;
    }
    const QString dest = m_remoteDestination->text().trimmed();
    if (dest.isEmpty()) {
        m_remoteResult->setText(tr("Enter a destination first (user@host)."));
        return;
    }
    // Test what is typed; Save stores it (test does not persist settings).
    m_remoteResult->setText(tr("Looking for hermes on %1…").arg(dest));
    m_remoteSpinner->setVisible(true);
    m_remoteSpinner->setRunning(true);
    const QStringList opts = QProcess::splitCommand(m_remoteOptions->text());
    HermesRemote::probeAsync(this, dest, opts, [this](const RemoteProbe &probe) {
        if (!m_remoteResult) return;
        m_remoteSpinner->setRunning(false);
        m_remoteSpinner->setVisible(false);
        m_remoteResult->setText(probe.ok ? tr("Found: %1").arg(probe.text())
                                         : tr("Not usable: %1").arg(probe.text()));
    });
}

// ─── Local model ─────────────────────────────────────────────────────────

QWidget *SettingsDialog::buildLocalModel() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Local Model"),
                               tr("A small model, so Consiglio has something to talk to before any "
                                  "provider is set up. It runs on this machine, on the CPU, and belongs "
                                  "to you — no account, no keys, no cloud."),
                               &w, &l);

    QVBoxLayout *cl;
    auto *status = card(w, &cl);
    auto row = [&](const QString &name, QLabel **target) {
        auto *r = new QHBoxLayout();
        auto *k = new QLabel(name, status);
        k->setProperty("role", "muted");
        k->setMinimumWidth(th().px(90));
        *target = new QLabel(QString(), status);
        (*target)->setWordWrap(true);
        (*target)->setTextInteractionFlags(Qt::TextSelectableByMouse);
        r->addWidget(k);
        r->addWidget(*target, 1);
        cl->addLayout(r);
    };
    row(tr("Hermes default for new sessions"), &m_lmHermesDefault);
    m_lmHermesDefault->setObjectName(QStringLiteral("localModelHermesDefault"));
    m_lmHermesDefault->setText(ProviderState::instance().globalDisplayLine());
    cl->addWidget(divider(status));
    row(tr("Server"), &m_lmServer);
    cl->addWidget(divider(status));
    row(tr("Model"), &m_lmModel);
    cl->addWidget(divider(status));
    row(tr("Service"), &m_lmService);
    l->addWidget(status);

    l->addWidget(label(tr("ACTIONS"), "section", w));
    QVBoxLayout *al;
    auto *actions = card(w, &al);
    auto *buttons = new QWidget(actions);
    auto *flow = new ui::FlowLayout(buttons, th().px(8), th().px(8));
    flow->setContentsMargins(0, 0, 0, 0);
    m_lmInstall = button(tr("Install Model…"), "download",
                         tr("Download llama.cpp and a 0.5B model (about 500 MB, once)"), buttons);
    m_lmStart = button(tr("Start"), "circle-play", tr("Start the model server"), buttons);
    m_lmStop = button(tr("Stop"), "circle-pause", tr("Stop the model server"), buttons);
    m_lmUse = button(tr("Use with Hermes"), "plug",
                     tr("Set the Hermes default for new sessions (config.yaml) to the local endpoint — confirm + "
                        "config backup, then new sessions use it (hermes config set)"), buttons, "primary");
    m_lmRemove = button(tr("Remove"), "trash-2", tr("Delete the model and the server"), buttons);
    for (auto *b : {m_lmInstall, m_lmStart, m_lmStop, m_lmUse, m_lmRemove}) flow->addWidget(b);
    al->addWidget(buttons);
    m_lmProgress = label(QString(), "faint", actions);
    m_lmProgress->setWordWrap(true);
    m_lmProgress->setTextInteractionFlags(Qt::TextSelectableByMouse);
    al->addWidget(m_lmProgress);
    l->addWidget(actions);

    l->addWidget(label(tr("Loopback only · writes four model.* settings into Hermes, never a key · "
                          "serves a 64K window (Hermes's minimum). Actions run immediately and are not "
                          "staged by Save."),
                       "faint", w));
    l->addStretch(1);

    connect(m_lmInstall, &QPushButton::clicked, this, [this]() { runLocalModelAction("install"); });
    connect(m_lmStart, &QPushButton::clicked, this, [this]() { runLocalModelAction("start"); });
    connect(m_lmStop, &QPushButton::clicked, this, [this]() { runLocalModelAction("stop"); });
    connect(m_lmUse, &QPushButton::clicked, this, [this]() {
        // Prove the server answers before pointing Hermes at it: a stopped
        // or broken server would leave Hermes on a dead endpoint.
        m_lmUse->setEnabled(false);
        m_lmProgress->setText(tr("Checking %1…").arg(LocalModel::baseUrl()));
        QPointer<SettingsDialog> self(this);
        LocalProvider::probe(LocalModel::baseUrl(), this, [self](const LocalProvider::ProbeResult &probe) {
            if (!self) return;
            if (!probe.ok()) {
                self->refreshLocalModel();
                self->m_lmProgress->setText(tr("Hermes was not changed: %1").arg(probe.message));
                return;
            }
            self->m_lmProgress->setText(tr("Reading Hermes's current settings…"));
            const ModelRef ref = ProviderState::instance().fromEndpoint(LocalModel::baseUrl(),
                                                                         LocalModel::modelName(),
                                                                         LocalModel::contextLength());
            ProviderState::instance().applyHermesDefault(ref, QStringLiteral("local-model"), self,
                [self](const HermesConfig::Result &r) {
                if (!self) return;
                QString text;
                switch (r.outcome) {
                case HermesConfig::Outcome::Cancelled: text = tr("Nothing was changed — the Hermes default for new sessions is unchanged."); break;
                case HermesConfig::Outcome::Unchanged:
                    text = tr("Hermes default for new sessions already uses %1.").arg(LocalModel::modelName()); break;
                case HermesConfig::Outcome::Failed: text = tr("Failed: %1").arg(r.error); break;
                case HermesConfig::Outcome::Applied: {
                    text = tr("Hermes default for new sessions now uses %1. New sessions use it.").arg(LocalModel::modelName());
                    if (!r.commitId.isEmpty())
                        text += QLatin1Char(' ') + tr("Config version %1 recorded.").arg(r.commitId);
                    if (!r.historyWarning.isEmpty())
                        text += QLatin1Char('\n') + tr("Warning: %1").arg(r.historyWarning);
                    break;
                }
                }
                self->refreshLocalModel();
                self->m_lmProgress->setText(text);
                if (r.outcome == HermesConfig::Outcome::Applied || r.outcome == HermesConfig::Outcome::Unchanged)
                    emit self->providerChanged(LocalModel::modelName(), LocalModel::baseUrl());
            });
        });
    });
    connect(m_lmRemove, &QPushButton::clicked, this, [this, w]() {
        const auto answer = QMessageBox::question(this, tr("Remove the local model"),
                                                  tr("Delete the downloaded server and model? Hermes keeps its "
                                                     "settings, so it will report a dead endpoint until you point "
                                                     "it somewhere else."),
                                                  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes) return;
        LocalModel::remove();
        refreshLocalModel();
        m_lmProgress->setText(tr("Removed."));
        emit connectionChanged();
    });

    refreshLocalModel();
    return pageWidget;
}

void SettingsDialog::refreshLocalModel() {
    if (!m_lmServer) return;
    const LocalModelStatus s = LocalModel::status();
    if (m_lmHermesDefault) {
        m_lmHermesDefault->setText(ProviderState::instance().globalDisplayLine());
        const ModelRef g = ProviderState::instance().globalDefault();
        if (g.valid) m_lmHermesDefault->setToolTip(g.tooltip());
    }
    // File names and sizes on the row; the absolute paths live in the tooltip.
    // Full paths here wrapped to three lines and pushed the page into a scroll.
    m_lmServer->setText(s.serverKnown ? tr("llama.cpp %1 — installed here").arg(LocalModel::serverTag())
                                      : tr("not installed"));
    m_lmServer->setToolTip(s.serverPath);
    m_lmModel->setText(s.modelInstalled
                           ? tr("%1 (q4_k_m, about 470 MB)").arg(LocalModel::modelName())
                           : tr("%1 — not downloaded (about 470 MB)").arg(LocalModel::modelName()));
    m_lmModel->setToolTip(LocalModel::modelFile());
    m_lmService->setText(s.running ? tr("running on %1").arg(LocalModel::baseUrl())
                                   : s.detail);
    m_lmInstall->setEnabled(!s.modelInstalled || !s.serverKnown);
    m_lmStart->setEnabled(s.serverKnown && s.modelInstalled && !s.running);
    m_lmStop->setEnabled(s.running);
    m_lmUse->setEnabled(s.serverKnown && s.modelInstalled);
    m_lmRemove->setEnabled(s.serverKnown || s.modelInstalled);
    m_lmProgress->setText(s.detail);
}

// Long work (a 500 MB download, unpacking, a model load) runs off the GUI
// thread; every UI touch goes through the dialog's own thread.
void SettingsDialog::runLocalModelAction(const QString &action) {
    if (!m_lmProgress) return;
    for (auto *b : {m_lmInstall, m_lmStart, m_lmStop, m_lmUse, m_lmRemove}) b->setEnabled(false);
    m_lmProgress->setText(tr("Working…"));

    QPointer<SettingsDialog> self(this);
    const QString hermesExecutable = HermesCli::executable();
    auto post = [self](const QString &line) {
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, line]() {
            if (self && self->m_lmProgress) self->m_lmProgress->setText(line);
        }, Qt::QueuedConnection);
    };
    auto finish = [self](const QString &detail, bool ok) {
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, detail, ok]() {
            if (!self) return;
            self->refreshLocalModel();
            if (self->m_lmProgress) self->m_lmProgress->setText(ok ? detail : tr("Failed: %1").arg(detail));
            if (ok) emit self->connectionChanged();
        }, Qt::QueuedConnection);
    };

    std::thread([action, hermesExecutable, post, finish]() {
        QString error;
        bool ok = false;
        QString detail;
        if (action == QLatin1String("install")) {
            ok = LocalModel::installServer(&error, post) && LocalModel::installModel(&error, post);
            if (ok) {
                post(QObject::tr("Starting the model server (first load takes a moment)…"));
                ok = LocalModel::start(&error);
            }
            detail = ok ? QObject::tr("Installed and running on %1.").arg(LocalModel::baseUrl()) : error;
        } else if (action == QLatin1String("start")) {
            post(QObject::tr("Starting the model server…"));
            ok = LocalModel::start(&error);
            detail = ok ? QObject::tr("Running on %1.").arg(LocalModel::baseUrl()) : error;
        } else if (action == QLatin1String("stop")) {
            ok = LocalModel::stop(&error);
            detail = ok ? QObject::tr("Stopped.") : error;
        }
        finish(detail, ok);
    }).detach();
}

// ─── Configuration ────────────────────────────────────────────────────────

QWidget *SettingsDialog::buildConfig() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Configuration"),
                               tr("Hermes's own settings (config.yaml), as reported by “hermes config show”. "
                                  "API keys are never displayed."),
                               &w, &l);
    auto *bar = new QHBoxLayout();
    bar->setSpacing(th().px(8));
    m_configState = label(QString(), "faint", w);
    bar->addWidget(m_configState, 1);
    auto *refresh = button(tr("Refresh"), "refresh-cw", tr("Reload hermes config show"), w);
    auto *open = button(tr("Open config.yaml"), "external-link", tr("Open Hermes's config file in your editor"), w);
    auto *backups = button(tr("Backups…"), "history", tr("Config backups Consiglio made; restore one to undo a change"), w);
    backups->setObjectName(QStringLiteral("configBackupsButton"));
    bar->addWidget(refresh);
    bar->addWidget(open);
    bar->addWidget(backups);
    l->addLayout(bar);
    connect(backups, &QPushButton::clicked, this, [this]() {
        ConfigBackupsDialog dlg(this);
        connect(&dlg, &ConfigBackupsDialog::restored, this, [this]() {
            loadConfiguration();
            emit configRestored();
        });
        dlg.exec();
    });
    connect(refresh, &QPushButton::clicked, this, &SettingsDialog::loadConfiguration);
    connect(open, &QPushButton::clicked, this, [this]() {
        HermesCli::run({"config", "path"}, this, [this](int code, const QString &out) {
            const QString path = out.trimmed().section('\n', -1).trimmed();
            if (code == 0 && QFileInfo::exists(path)) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
            else QMessageBox::information(this, tr("Config file"), tr("Couldn't locate config.yaml:\n%1").arg(out));
        }, 20000);
    });

    QVBoxLayout *sl;
    auto *setCard = card(w, &sl);
    sl->addWidget(label(tr("Change a setting"), "heading", setCard));
    sl->addWidget(label(tr("Uses “hermes config set”, after showing the current and new value for you to "
                           "confirm; config.yaml is backed up first. Set runs immediately and is not queued "
                           "by the dialog's Save. Changing model.provider, model.base_url, model.default or "
                           "model.context_length updates the Hermes default for new sessions everywhere "
                           "(same consequence as Use This Model / Local Model / Config Versions restore). "
                           "Keys are dotted paths, e.g. model.default, display.personality, terminal.timeout."),
                       "muted", setCard));
    auto *row = new QHBoxLayout();
    row->setSpacing(th().px(8));
    m_setKey = new QLineEdit(setCard);
    m_setKey->setObjectName(QStringLiteral("configSetKey"));
    m_setKey->setPlaceholderText(tr("Key, e.g. model.default"));
    ui::describe(m_setKey, tr("Setting key"));
    m_setValue = new QLineEdit(setCard);
    m_setValue->setObjectName(QStringLiteral("configSetValue"));
    m_setValue->setPlaceholderText(tr("Value"));
    ui::describe(m_setValue, tr("Setting value"));
    auto *apply = button(tr("Set"), "check", tr("Run hermes config set <key> <value>"), setCard, "primary");
    apply->setObjectName(QStringLiteral("configSetApply"));
    row->addWidget(m_setKey, 2);
    row->addWidget(m_setValue, 3);
    row->addWidget(apply);
    sl->addLayout(row);
    m_setResult = label(QString(), "faint", setCard);
    m_setResult->setObjectName(QStringLiteral("configSetResult"));
    m_setResult->setVisible(false);
    sl->addWidget(m_setResult);
    auto doSet = [this]() {
        const QString key = m_setKey->text().trimmed();
        if (key.isEmpty()) {
            m_setKey->setFocus();
            return;
        }
        if (key.contains(QRegularExpression(QStringLiteral("(?i)(api[_-]?key|token|secret|password)")))) {
            m_setResult->setText(tr("Secrets aren't set from here — use Configure Provider… on the Hermes "
                                    "Agent page so keys never pass through this window."));
            m_setResult->setVisible(true);
            return;
        }
        m_setResult->setText(tr("Reading the current value…"));
        m_setResult->setVisible(true);
        QPointer<SettingsDialog> self(this);
        const QString value = m_setValue->text();
        const bool modelKey = key == QLatin1String("model.provider") || key == QLatin1String("model.base_url")
            || key == QLatin1String("model.default") || key == QLatin1String("model.context_length");
        HermesConfig::ConfirmDetails details;
        if (modelKey) {
            // #195: a model.* Set is a Hermes-default change; use the same
            // title/scope/current-session consequence wording as every other
            // Hermes-default surface.
            ProviderState::instance().reloadConfigCatalog();
            const ModelRef cur = ProviderState::instance().globalDefault();
            QString prov = cur.providerId;
            QString base = cur.baseUrl;
            QString model = cur.modelId;
            qint64 ctx = cur.contextLength;
            if (key == QLatin1String("model.provider")) prov = value;
            else if (key == QLatin1String("model.base_url")) base = value;
            else if (key == QLatin1String("model.default")) model = value;
            else if (key == QLatin1String("model.context_length")) ctx = value.trimmed().toLongLong();
            const ModelRef target = ProviderState::instance().fromConfig(prov, base, model, ctx);
            details.title = tr("Change Hermes default model?");
            details.intro = tr("Consiglio will change the Hermes default for new sessions in Hermes's config file. "
                               "Nothing is written until you click Apply.");
            details.appliesTo = ProviderState::instance().confirmAppliesTo(target);
        }
        HermesConfig::apply({{key, value}}, this, [self, key, modelKey](const HermesConfig::Result &r) {
            if (!self) return;
            switch (r.outcome) {
            case HermesConfig::Outcome::Cancelled:
                self->m_setResult->setText(tr("Nothing was changed."));
                break;
            case HermesConfig::Outcome::Unchanged:
                self->m_setResult->setText(tr("%1 already has that value.").arg(key));
                break;
            case HermesConfig::Outcome::Failed:
                self->m_setResult->setText(tr("Couldn't set %1: %2").arg(key, r.error));
                break;
            case HermesConfig::Outcome::Applied: {
                QString text = r.backupPath.isEmpty()
                    ? tr("✓ Saved %1. New sessions use it; some settings need an agent restart.").arg(key)
                    : tr("✓ Saved %1 (previous config: %2). New sessions use it; some settings need an agent "
                         "restart.").arg(key, QFileInfo(r.backupPath).fileName());
                if (!r.commitId.isEmpty())
                    text += QLatin1Char(' ') + tr("Config version %1 recorded in Config Versions.").arg(r.commitId);
                if (!r.historyWarning.isEmpty())
                    text += QLatin1Char('\n') + tr("Warning: %1").arg(r.historyWarning);
                if (modelKey)
                    text += QLatin1Char(' ') + tr("Scope: Hermes default for new sessions — every provider panel and "
                                                  "new sessions use it; the current tab's session model is separate.");
                self->m_setResult->setText(text);
                self->loadConfiguration();
                if (modelKey)
                    ProviderState::instance().reloadAndNotifyApplied(QStringLiteral("configuration-set"), self);
                break;
            }
            }
        }, details);
    };
    connect(apply, &QPushButton::clicked, this, doSet);
    connect(m_setValue, &QLineEdit::returnPressed, this, doSet);
    l->addWidget(setCard);

    m_configSections = new QWidget(w);
    m_configLayout = new QVBoxLayout(m_configSections);
    m_configLayout->setContentsMargins(0, 0, 0, 0);
    m_configLayout->setSpacing(th().px(12));
    l->addWidget(m_configSections);
    l->addStretch(1);
    return pageWidget;
}

void SettingsDialog::loadConfiguration() {
    if (m_configLoading) return;
    m_configLoading = true;
    m_configState->setText(tr("Loading…"));
    QPointer<SettingsDialog> self(this);
    HermesCli::run({"config", "show"}, this, [self](int code, const QString &out) {
        if (!self) return;
        self->m_configLoading = false;
        self->m_configLoaded = true;
        if (code != 0) {
            self->m_configState->setText(tr("Couldn't run hermes config show (exit %1).").arg(code));
            self->renderConfig(QString());
            return;
        }
        self->m_configState->setText(tr("Loaded from %1").arg(HermesCli::executable()));
        self->renderConfig(out);
    }, 30000);
}

void SettingsDialog::renderConfig(const QString &output) {
    while (QLayoutItem *item = m_configLayout->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
    const auto sections = HermesCli::parseConfigShow(output);
    for (const auto &s : sections) {
        if (s.rows.isEmpty()) continue;
        m_configLayout->addWidget(label(s.title.toUpper(), "section", m_configSections));
        QVBoxLayout *cl;
        auto *c = card(m_configSections, &cl);
        auto *grid = new QGridLayout();
        grid->setHorizontalSpacing(th().px(18));
        grid->setVerticalSpacing(th().px(8));
        grid->setColumnStretch(1, 1);
        int r = 0;
        for (const auto &row : s.rows) {
            auto *k = new QLabel(row.key, c);
            k->setProperty("role", "muted");
            grid->addWidget(k, r, 0, Qt::AlignTop);
            if (row.secret || !row.set) {
                auto *badge = new QLabel(row.value, c);
                badge->setProperty("role", "badge");
                if (!row.set) badge->setStyleSheet(QStringLiteral("background: %1; color: %2;")
                                                       .arg(th().tokens().hover.name(), th().tokens().textMuted.name()));
                grid->addWidget(badge, r, 1, Qt::AlignLeft | Qt::AlignTop);
            } else {
                auto *v = new QLabel(row.value, c);
                v->setWordWrap(true);
                v->setTextInteractionFlags(Qt::TextSelectableByMouse);
                grid->addWidget(v, r, 1);
            }
            ++r;
        }
        cl->addLayout(grid);
        m_configLayout->addWidget(c);
    }
    if (sections.isEmpty()) {
        QVBoxLayout *cl;
        auto *c = card(m_configSections, &cl);
        cl->addWidget(label(output.trimmed().isEmpty() ? tr("No configuration to show.")
                                                       : ui::maskSecrets(output.trimmed()), "mono", c));
        m_configLayout->addWidget(c);
    }
}

// ─── Config Versions ─────────────────────────────────────────────────────

QWidget *SettingsDialog::buildConfigHistory() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Config Versions"),
                               tr("Git history of Hermes config.yaml and Consiglio settings; restore any version."),
                               &w, &l);
    l->setSpacing(th().px(5));

    QVBoxLayout *cl;
    auto *statusCard = card(w, &cl);
    cl->setContentsMargins(th().px(14), th().px(7), th().px(14), th().px(7));
    cl->setSpacing(th().px(4));
    m_chStatus = label(tr("Loading…"), "muted", statusCard);
    m_chStatus->setObjectName(QStringLiteral("configHistoryStatus"));
    m_chStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_chStatus->setWordWrap(true);
    m_chStatus->setToolTip(tr("Dedicated configuration-history repository (never inside ~/.hermes): %1\n"
                              "Tracked files: hermes/config.yaml, consiglio/Consiglio.ini")
                               .arg(ConfigHistory::repoDir()));
    cl->addWidget(m_chStatus);
    m_chExcluded = label(tr("Never stored: .env, auth.json, sessions/, state.db, skills/, caches/, "
                            "logs/, backups/, metrics.json"),
                         "faint", statusCard);
    m_chExcluded->setObjectName(QStringLiteral("configHistoryExcluded"));
    m_chExcluded->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_chExcluded->setWordWrap(true);
    m_chExcluded->setToolTip(tr("Tracked: hermes/config.yaml, consiglio/Consiglio.ini\n"
                                "Never stored in history: %1")
                                 .arg(ConfigHistory::excludedLabels().join(QStringLiteral(", "))));
    cl->addWidget(m_chExcluded);

    auto *buttonsBox = new QWidget(w);
    auto *bar = new QGridLayout(buttonsBox);
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setHorizontalSpacing(th().px(8));
    bar->setVerticalSpacing(th().px(8));
    auto *refresh = button(tr("Refresh"), "refresh-cw", tr("Reload the configuration version list"), buttonsBox);
    refresh->setObjectName(QStringLiteral("configHistoryRefresh"));
    m_chSnapshot = button(tr("Snapshot"), "camera", tr("Record the current configuration as a new version"), buttonsBox);
    m_chSnapshot->setObjectName(QStringLiteral("configHistorySnapshot"));
    auto *openFolder = button(tr("Open Folder"), "folder-open",
                              tr("Show the configuration history repository in your file manager"), buttonsBox);
    openFolder->setObjectName(QStringLiteral("configHistoryOpenFolder"));
    m_chRestore = button(tr("Restore…"), "archive-restore",
                         tr("Restore the selected configuration version (asks first; current state is saved)"),
                         buttonsBox, "primary");
    m_chRestore->setObjectName(QStringLiteral("configHistoryRestore"));
    m_chRestore->setEnabled(false);
    // One column of buttons: at narrow widths or with large system fonts
    // (Windows offscreen metrics), two columns can exceed the page viewport and
    // push Restore… past the right edge (observed in CI). Stacking keeps every
    // action inside the dialog at 720x480 and high zoom.
    bar->addWidget(refresh, 0, 0);
    bar->addWidget(m_chSnapshot, 1, 0);
    bar->addWidget(openFolder, 2, 0);
    bar->addWidget(m_chRestore, 3, 0);
    buttonsBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    l->addWidget(buttonsBox);
    l->addWidget(label(tr("Refresh, Snapshot, Open Folder and Restore… are immediate actions (Restore asks first "
                          "and snapshots the current state so it can be undone); they are not staged by Save."),
                       "faint", w));
    // Keep the status card below the action buttons so Restore… stays on screen
    // at compact sizes even when the status text wraps to several lines (Windows
    // font metrics made a topless layout push it below the fold, #191).
    l->addWidget(statusCard);

    l->addWidget(label(tr("VERSIONS"), "section", w));
    m_chList = new QListWidget(w);
    m_chList->setObjectName(QStringLiteral("configHistoryList"));
    m_chList->setMinimumHeight(th().px(84));
    m_chList->setMaximumHeight(th().px(110));
    m_chList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_chList->setWordWrap(true);
    m_chList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_chList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    ui::describe(m_chList, tr("Configuration versions"),
                 tr("Each entry is a snapshot commit with its time, hash, message and changed files"));
    l->addWidget(m_chList, 1);

    l->addWidget(label(tr("DIFF / DETAILS"), "section", w));
    m_chDiff = new HistoryDiffEdit(w);
    m_chDiff->setObjectName(QStringLiteral("configHistoryDiff"));
    m_chDiff->setReadOnly(true);
    m_chDiff->setMinimumHeight(th().px(110));
    m_chDiff->setPlaceholderText(tr("Select a version to view its diff."));
    m_chDiff->setStyleSheet(QStringLiteral("font-family: \"JetBrains Mono\", \"DejaVu Sans Mono\", monospace;"));
    ui::describe(m_chDiff, tr("Configuration version details"), tr("Diff and metadata for the selected version"));
    l->addWidget(m_chDiff, 3);

    connect(refresh, &QPushButton::clicked, this, &SettingsDialog::refreshConfigHistory);
    connect(m_chSnapshot, &QPushButton::clicked, this, [this]() {
        const ConfigHistory::Result r =
            ConfigHistory::instance().snapshot(QStringLiteral("Manual snapshot by user"), false);
        refreshConfigHistory();
        if (!m_chStatus) return;
        if (r.outcome == ConfigHistory::Outcome::Committed) {
            m_chStatus->setText(tr("✓ Snapshot %1 recorded: %2").arg(r.commitId, r.message));
            m_chStatus->setProperty("role", "muted");
        } else if (r.outcome == ConfigHistory::Outcome::Unchanged) {
            m_chStatus->setText(tr("No configuration changes to snapshot."));
            m_chStatus->setProperty("role", "faint");
        } else {
            m_chStatus->setText(r.warning.isEmpty() ? r.error : r.warning);
            m_chStatus->setProperty("role", "warning");
        }
        m_chStatus->style()->unpolish(m_chStatus);
        m_chStatus->style()->polish(m_chStatus);
    });
    connect(openFolder, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(ConfigHistory::repoDir()));
    });
    connect(m_chRestore, &QPushButton::clicked, this, &SettingsDialog::restoreSelectedConfigHistory);
    connect(m_chList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (!m_chDiff || !m_chRestore || !m_chList) return;
        if (row < 0 || row >= m_chList->count()) {
            m_chDiff->clear();
            m_chRestore->setEnabled(false);
            return;
        }
        const QString id = m_chList->item(row)->data(Qt::UserRole).toString();
        if (id.startsWith(QLatin1String("__fallback__:"))) {
            m_chDiff->setPlainText(tr("Timestamped fallback snapshot (git was unavailable):\n%1")
                                       .arg(id.mid(QStringLiteral("__fallback__:").size())));
            m_chRestore->setEnabled(false);
            return;
        }
        QString error;
        const QString d = ConfigHistory::instance().diff(id, &error);
        m_chDiff->setPlainText(error.isEmpty() ? d : tr("Couldn't load details: %1").arg(error));
        m_chRestore->setEnabled(error.isEmpty());
    });
    return pageWidget;
}

void SettingsDialog::refreshConfigHistory() {
    if (!m_chList) return;
    QString error;
    const QList<ConfigHistory::Commit> commits = ConfigHistory::instance().history(&error);
    const QList<ConfigHistory::Snapshot> snapshots = ConfigHistory::instance().fallbackSnapshots();
    m_chCommits = commits;
    m_chFallbackCount = snapshots.size();

    QSignalBlocker listBlock(m_chList);
    m_chList->clear();
    const QDateTime now = QDateTime::currentDateTime();
    for (const auto &c : commits) {
        const QString files = c.files.isEmpty() ? tr("(no tracked file changes)") : c.files.join(QStringLiteral(", "));
        auto *item = new QListWidgetItem(
            tr("%1  ·  %2  ·  %3\nFiles: %4  ·  %5")
                .arg(QLocale().toString(c.when, QLocale::ShortFormat), c.shortId, c.message,
                     files, ui::relativeTime(c.when, now)),
            m_chList);
        item->setData(Qt::UserRole, c.id);
        item->setToolTip(QStringLiteral("%1\n%2\n%3").arg(c.id, c.message, files));
    }
    for (const auto &s : snapshots) {
        auto *item = new QListWidgetItem(
            tr("[timestamped snapshot] %1  ·  %2  ·  %3\nFolder: %4")
                .arg(QLocale().toString(s.when, QLocale::ShortFormat),
                     s.message.isEmpty() ? tr("configuration snapshot") : s.message,
                     ui::relativeTime(s.when, now), s.path),
            m_chList);
        item->setData(Qt::UserRole, QStringLiteral("__fallback__:") + s.path);
        item->setToolTip(s.path);
    }
    const int row = m_chList->count() > 0 ? 0 : -1;
    m_chList->setCurrentRow(row);
    listBlock.unblock();

    // Compute status and sync the details pane for the selection.
    QString gitExe;
    const bool haveGit = ConfigHistory::instance().gitAvailable(&gitExe);
    QString statusText;
    QString role = "muted";
    if (!haveGit) {
        statusText = tr("git is not available on PATH, so versioned history is disabled. Consiglio writes "
                        "timestamped fallback snapshots instead (%1 found in %2).")
                         .arg(snapshots.size())
                         .arg(QDir(ConfigHistory::repoDir()).filePath(QStringLiteral("snapshots")));
        role = "warning";
    } else if (!error.isEmpty()) {
        statusText = tr("Configuration history couldn't be read: %1").arg(error);
        role = "error";
    } else if (commits.isEmpty()) {
        statusText = tr("No configuration versions yet. One is created the first time Consiglio writes a "
                        "configuration setting.");
        role = "faint";
    } else {
        QString versionText = commits.size() == 1
            ? tr("1 configuration version")
            : tr("%1 configuration versions").arg(commits.size());
        if (!snapshots.isEmpty()) {
            versionText += snapshots.size() == 1
                ? tr(" · 1 timestamped fallback snapshot")
                : tr(" · %1 timestamped fallback snapshots").arg(snapshots.size());
        }
        statusText = versionText;
        if (!m_chCommits.isEmpty()) {
            const auto &c = m_chCommits.first();
            statusText += tr(" · Latest %1 — %2").arg(c.shortId, c.message);
        }
    }
    if (m_chStatus) {
        m_chStatus->setText(statusText);
        m_chStatus->setProperty("role", role);
        m_chStatus->style()->unpolish(m_chStatus);
        m_chStatus->style()->polish(m_chStatus);
    }
    if (m_chRestore) {
        const QString id = m_chList->currentItem() ? m_chList->currentItem()->data(Qt::UserRole).toString() : QString();
        m_chRestore->setEnabled(!id.isEmpty() && !id.startsWith(QLatin1String("__fallback__:")));
    }
    if (m_chDiff) {
        const QString id = m_chList->currentItem() ? m_chList->currentItem()->data(Qt::UserRole).toString() : QString();
        if (id.isEmpty()) m_chDiff->clear();
        else if (id.startsWith(QLatin1String("__fallback__:")))
            m_chDiff->setPlainText(tr("Timestamped fallback snapshot (git was unavailable):\n%1")
                                       .arg(id.mid(QStringLiteral("__fallback__:").size())));
        else {
            QString diffErr;
            const QString d = ConfigHistory::instance().diff(id, &diffErr);
            m_chDiff->setPlainText(diffErr.isEmpty() ? d : tr("Couldn't load details: %1").arg(diffErr));
        }
    }
}

int SettingsDialog::configHistoryCount() const {
    return m_chList ? m_chList->count() : 0;
}

void SettingsDialog::selectConfigHistory(int row) {
    if (m_chList) m_chList->setCurrentRow(row);
}

QString SettingsDialog::configHistoryStatus() const {
    return m_chStatus ? m_chStatus->text() : QString();
}

QString SettingsDialog::configHistoryDiffText() const {
    return m_chDiff ? m_chDiff->toPlainText() : QString();
}

bool SettingsDialog::restoreSelectedConfigHistory() {
    if (!m_chList) return false;
    const int row = m_chList->currentRow();
    if (row < 0 || row >= m_chList->count()) return false;
    const QString id = m_chList->item(row)->data(Qt::UserRole).toString();
    if (id.startsWith(QLatin1String("__fallback__:"))) {
        if (m_chStatus) m_chStatus->setText(tr("Timestamped fallback snapshots can't be restored from here."));
        return false;
    }
    ConfigHistory::Commit commit;
    bool found = false;
    for (const auto &c : m_chCommits) if (c.id == id) { commit = c; found = true; break; }
    if (!found) {
        refreshConfigHistory();
        if (m_chStatus) m_chStatus->setText(tr("That configuration version no longer exists."));
        return false;
    }
    auto confirmRestore = [this](const ConfigHistory::Commit &c) -> bool {
        if (const auto handler = ConfigHistory::restoreConfirmHandler()) return handler(this, c);
        const QString files = c.files.isEmpty() ? tr("(no tracked files)") : c.files.join(QStringLiteral(", "));
        QMessageBox box(QMessageBox::Warning, tr("Restore this configuration version?"),
                        tr("Replace the current configuration with this historical version?\n\n"
                           "Commit: %1\nDate: %2\nMessage: %3\nFiles changed: %4\n\n"
                           "Are you sure? The current configuration files will be replaced. Consiglio "
                           "snapshots the current state first, so this restore can itself be undone from "
                           "this page.")
                            .arg(c.shortId, QLocale().toString(c.when, QLocale::LongFormat), c.message, files),
                        QMessageBox::Cancel, this);
        box.setTextFormat(Qt::PlainText);
        box.setTextInteractionFlags(Qt::TextSelectableByMouse);
        QPushButton *ok = box.addButton(tr("Restore"), QMessageBox::AcceptRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.setEscapeButton(QMessageBox::Cancel);
        box.exec();
        return box.clickedButton() == ok;
    };
    if (!confirmRestore(commit)) {
        if (m_chStatus) m_chStatus->setText(tr("Nothing was restored."));
        return false;
    }
    if (!ConfigHistory::instance().commitExists(commit.id)) {
        refreshConfigHistory();
        if (m_chStatus) {
            m_chStatus->setText(tr("Restore cancelled: that configuration version no longer exists."));
            m_chStatus->setProperty("role", "error");
            m_chStatus->style()->unpolish(m_chStatus);
            m_chStatus->style()->polish(m_chStatus);
        }
        return false;
    }
    QString error;
    if (!ConfigHistory::instance().restore(commit.id, &error)) {
        if (m_chStatus) {
            m_chStatus->setText(tr("Restore failed: %1").arg(error));
            m_chStatus->setProperty("role", "error");
            m_chStatus->style()->unpolish(m_chStatus);
            m_chStatus->style()->polish(m_chStatus);
        }
        return false;
    }
    refreshConfigHistory();
    if (m_chStatus) {
        m_chStatus->setText(error.isEmpty()
            ? tr("✓ Restored configuration version %1 (%2). Hermes default for new sessions uses the restored "
                 "Hermes config; new sessions inherit it. Restart Consiglio if you restored Consiglio settings.").arg(commit.shortId, commit.message)
            : error);
        m_chStatus->setProperty("role", error.isEmpty() ? "muted" : "warning");
        m_chStatus->style()->unpolish(m_chStatus);
        m_chStatus->style()->polish(m_chStatus);
    }
    if (m_configLoaded) loadConfiguration();
    emit configRestored();
    return true;
}

// ─── Shortcuts ────────────────────────────────────────────────────────────

QWidget *SettingsDialog::buildShortcuts() {
    QWidget *w;
    QVBoxLayout *l;
    QWidget *pageWidget = page(tr("Keyboard Shortcuts"), tr("Everything in Consiglio is reachable from the keyboard."),
                               &w, &l);
    auto *holder = new QWidget(w);
    m_shortcutsLayout = new QVBoxLayout(holder);
    m_shortcutsLayout->setContentsMargins(0, 0, 0, 0);
    l->addWidget(holder);
    l->addStretch(1);
    return pageWidget;
}

void SettingsDialog::setShortcuts(const QList<QPair<QString, QString>> &shortcuts) {
    while (QLayoutItem *item = m_shortcutsLayout->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
    QVBoxLayout *cl;
    auto *c = card(m_shortcutsLayout->parentWidget(), &cl);
    cl->setSpacing(th().px(6));
    bool first = true;
    for (const auto &s : shortcuts) {
        if (!first) cl->addWidget(divider(c));
        first = false;
        auto *row = new QHBoxLayout();
        row->addWidget(new QLabel(s.first, c), 1);
        for (const QString &part : s.second.split(QStringLiteral(", "))) {
            auto *k = new QLabel(part, c);
            k->setProperty("role", "kbd");
            row->addWidget(k);
        }
        cl->addLayout(row);
    }
    m_shortcutsLayout->addWidget(c);
}
