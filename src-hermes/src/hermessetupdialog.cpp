#include "hermessetupdialog.h"

#include <QFile>

#include <QCoreApplication>

#include "hermescli.h"
#include "hostmanager.h"
#include "installprocess.h"
#include "theme.h"
#include "uiutil.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTimer>
#include <QRadioButton>
#include <QVBoxLayout>

namespace {
Theme &th() { return Theme::instance(); }

QLabel *text(const QString &s, const QString &role, QWidget *parent) {
    auto *l = new QLabel(s, parent);
    if (!role.isEmpty()) l->setProperty("role", role);
    l->setWordWrap(true);
    return l;
}

QLabel *mono(const QString &s, QWidget *parent) {
    auto *l = text(s, "mono", parent);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    l->setMinimumWidth(1);
    l->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    return l;
}

QFrame *card(QWidget *parent, QVBoxLayout **layout) {
    auto *c = new QFrame(parent);
    c->setProperty("role", "card");
    auto *l = new QVBoxLayout(c);
    l->setContentsMargins(th().px(16), th().px(14), th().px(16), th().px(14));
    l->setSpacing(th().px(8));
    *layout = l;
    return c;
}

QWidget *chip(const QString &icon, const QString &label, QWidget *parent) {
    auto *w = new QPushButton(th().icon(icon), label, parent);
    w->setProperty("role", "chip");
    w->setEnabled(true);
    w->setFocusPolicy(Qt::NoFocus);
    w->setIconSize(QSize(th().px(13), th().px(13)));
    w->setAttribute(Qt::WA_TransparentForMouseEvents);
    return w;
}

QWidget *header(const QString &icon, const QString &title, const QString &subtitle, QWidget *parent) {
    auto &t = th();
    auto *w = new QWidget(parent);
    auto *l = new QHBoxLayout(w);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(t.px(12));
    auto *tile = new QLabel(w);
    const int s = t.px(40);
    tile->setFixedSize(s, s);
    tile->setAlignment(Qt::AlignCenter);
    const QColor soft = t.tokens().accentSoft;
    tile->setStyleSheet(QStringLiteral("background: rgba(%1,%2,%3,%4); border-radius: %5px;")
                            .arg(soft.red()).arg(soft.green()).arg(soft.blue())
                            .arg(QString::number(soft.alphaF() * 1.6, 'f', 3)).arg(t.px(10)));
    tile->setPixmap(t.pixmap(icon, t.px(20), t.tokens().accent));
    l->addWidget(tile, 0, Qt::AlignTop);
    auto *col = new QVBoxLayout();
    col->setSpacing(t.px(2));
    auto *ttl = new QLabel(title, w);
    ttl->setProperty("role", "heading");
    col->addWidget(ttl);
    col->addWidget(text(subtitle, "muted", w));
    l->addLayout(col, 1);
    return w;
}

bool isExecutable(const QString &p) {
    const QFileInfo fi(p);
    return fi.exists() && fi.isFile() && fi.isExecutable();
}

bool isInside(const QString &child, const QString &parent) {
    if (parent.isEmpty()) return false;
    const QString c = QDir::cleanPath(QFileInfo(child).absoluteFilePath());
    const QString p = QDir::cleanPath(QFileInfo(parent).absoluteFilePath());
    return c == p || c.startsWith(p + QLatin1Char('/'));
}
} // namespace

HermesSetupDialog::HermesSetupDialog(const HermesSetup::Environment &env, const HermesSetup::Detection &detection,
                                     QWidget *parent)
    : QDialog(parent), m_env(env), m_detection(detection) {
    setWindowTitle(tr("Set up Hermes Agent"));
    setObjectName(QStringLiteral("hermesSetupDialog"));
    setModal(true);
    setMinimumWidth(th().px(600));
    m_launcher = [](const HermesSetup::InstallCommand &c, QString *err) { return HermesCli::openInstallerInTerminal(c, err); };
    m_terminalAvailable = []() { return HermesCli::terminalAvailable(); };
    m_confirm = [this](const QString &title, const QString &text) {
        QMessageBox box(QMessageBox::Question, title, text, QMessageBox::Cancel, this);
        box.setTextInteractionFlags(Qt::TextSelectableByMouse);
        QPushButton *go = box.addButton(tr("Install"), QMessageBox::AcceptRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        return box.clickedButton() == go;
    };
    m_runner = new InstallProcess(this);
    connect(m_runner, &InstallProcess::output, this, [this](const QString &text) {
        if (!m_log) return;
        m_log->moveCursor(QTextCursor::End);
        m_log->insertPlainText(text);
        m_log->verticalScrollBar()->setValue(m_log->verticalScrollBar()->maximum());
    });
    connect(m_runner, &InstallProcess::finished, this, &HermesSetupDialog::onInAppFinished);
    // While a terminal install runs, look for the new hermes so the dialog
    // continues by itself (the "Check again" button stays as a fallback).
    m_poll = new QTimer(this);
    m_poll->setInterval(2000);
    connect(m_poll, &QTimer::timeout, this, [this]() {
        if (m_installerStarted && !installRunning()) checkTerminalInstall(false);
    });
    build();
    ui::fitOnShow(this);
}

HermesSetupDialog::~HermesSetupDialog() = default;

void HermesSetupDialog::setInstallerLauncher(std::function<bool(const HermesSetup::InstallCommand &, QString *)> l) {
    m_launcher = std::move(l);
    m_terminalAvailable = []() { return true; };
}

void HermesSetupDialog::setTerminalAvailable(bool available) {
    m_terminalAvailable = [available]() { return available; };
    updateState();
}

void HermesSetupDialog::setInAppScriptOverride(const QString &script) { m_inAppOverride = script; }
void HermesSetupDialog::setPollInterval(int ms) { m_poll->setInterval(ms); }
void HermesSetupDialog::setConfirmHandler(std::function<bool(const QString &, const QString &)> c) { m_confirm = std::move(c); }

// What already exists where this install would write ("" = nothing): the
// installer must never run over an existing Hermes.
QString HermesSetupDialog::existingHermesAt(Option option) const {
    if (option == Option::InstallSeparate) {
        const QString root = separateRoot();
        for (const QString &p : HermesSetup::separateExecutableCandidates(root, m_env.windows))
            if (QFileInfo::exists(p)) return QDir::toNativeSeparators(p);
        const QString home = HermesSetup::separateHermesHome(root);
        for (const char *marker : {"config.yaml", "hermes-agent", ".env", "state.db"})
            if (QFileInfo::exists(QDir(home).filePath(QString::fromLatin1(marker))))
                return QDir::toNativeSeparators(QDir(home).filePath(QString::fromLatin1(marker)));
        return {};
    }
    // The version probe tells a working Hermes from the broken launcher a
    // failed install leaves behind (which installing again may finish).
    const auto d = HermesSetup::detect(m_env, 3000);
    if (d.workingHermesFound()) return QDir::toNativeSeparators(d.executable);
    if (d.dataExists) return d.dataDir;
    return {};
}

bool HermesSetupDialog::confirmInstall(const HermesSetup::InstallCommand &cmd, bool separate) {
    if (!m_confirm) return false;
    const QString where = separate
        ? tr("Everything goes under %1 (HOME and HERMES_HOME are pointed there).").arg(QDir::toNativeSeparators(separateRoot()))
        : m_env.windows
            ? tr("It creates %1 (Hermes's data and the hermes command) and may add it to your PATH.")
                  .arg(QDir::toNativeSeparators(cmd.hermesHome))
            : tr("It creates %1 (Hermes's data), a hermes launcher in %2, and may add that folder to your shell profile's PATH.")
                  .arg(QDir::toNativeSeparators(cmd.hermesHome.isEmpty() ? QDir(m_env.home).filePath(".hermes") : cmd.hermesHome),
                       QDir::toNativeSeparators(QDir(m_env.home).filePath(".local/bin")));
    return m_confirm(tr("Install Hermes Agent?"),
                     tr("Consiglio checked: no Hermes is installed here, so nothing existing is replaced.\n\n"
                        "This downloads and runs the official installer from hermes-agent.nousresearch.com. %1\n\n"
                        "Continue?").arg(where));
}
bool HermesSetupDialog::installRunning() const { return m_runner && m_runner->isRunning(); }
QString HermesSetupDialog::statusText() const { return m_status && !m_status->isHidden() ? m_status->text() : QString(); }
QString HermesSetupDialog::logText() const { return m_log ? m_log->toPlainText() : QString(); }

QRadioButton *HermesSetupDialog::radio(Option o) const {
    return m_group ? qobject_cast<QRadioButton *>(m_group->button(int(o))) : nullptr;
}

void HermesSetupDialog::build() {
    auto &t = th();
    auto *l = new QVBoxLayout(this);
    l->setContentsMargins(t.px(24), t.px(22), t.px(24), t.px(18));
    l->setSpacing(t.px(12));

    const auto &d = m_detection;
    QString subtitle;
    QString title;
    QString icon;
    if (sandboxed() && !d.executableFound()) {
        subtitle = tr("Sandbox mode: no hermes was found. An install goes inside %1 and touches nothing "
                      "outside it.").arg(QDir::toNativeSeparators(m_env.sandboxRoot));
        title = d.workingHermesFound() ? tr("Existing Hermes found") : tr("Set up Hermes Agent");
        icon = d.anythingFound() ? "shield-check" : "download";
    } else if (!d.executableProblem.isEmpty()) {
        title = tr("Hermes executable not found");
        icon = "triangle-alert";
        subtitle = d.workingHermesFound()
            ? tr("%1 Choose another hermes executable, or continue with the Hermes found on this "
                 "computer instead (that clears the invalid path).").arg(d.executableProblem)
            : tr("%1 Choose another hermes executable, or install a fresh copy.").arg(d.executableProblem);
    } else {
        if (d.workingHermesFound())
            subtitle = tr("Consiglio found a Hermes Agent on this computer. Choose how to use it — nothing is "
                          "installed or changed until you continue.");
        else if (d.dataExists)
            subtitle = tr("Consiglio found Hermes data but no hermes executable. Nothing is installed or changed "
                          "until you continue.");
        else if (!d.brokenExecutable.isEmpty())
            subtitle = tr("A previous Hermes install didn't finish: the hermes it left behind doesn't run. "
                          "Installing again finishes it; nothing of yours is there to replace.");
        else
            subtitle = tr("Consiglio talks to Hermes Agent, which isn't installed yet.");
        title = d.workingHermesFound() ? tr("Existing Hermes found") : tr("Set up Hermes Agent");
        icon = d.anythingFound() ? "shield-check" : "download";
    }
    l->addWidget(header(icon, title, subtitle, this));

    // What was found.
    m_details = new QWidget(this);
    auto *dl = new QVBoxLayout(m_details);
    dl->setContentsMargins(0, 0, 0, 0);
    l->addWidget(m_details);
    rebuildDetails();

    // Choices.
    m_group = new QButtonGroup(this);
    auto *choices = new QWidget(this);
    m_choices = choices;
    auto *cl = new QVBoxLayout(choices);
    cl->setContentsMargins(0, t.px(2), 0, 0);
    cl->setSpacing(t.px(6));
    auto addOption = [&](Option o, const QString &title, const QString &desc) {
        auto *r = new QRadioButton(title, choices);
        r->setStyleSheet("font-weight: 600;");
        ui::describe(r, title, desc);
        m_group->addButton(r, int(o));
        cl->addWidget(r);
        auto *dlab = text(desc, "muted", choices);
        dlab->setContentsMargins(t.px(26), 0, 0, t.px(2));
        cl->addWidget(dlab);
        return r;
    };

    const bool sepOk = HermesSetup::separateInstallSupported(m_env);
    const QString sepDesc = sepOk
        ? tr("Installs a second Hermes in its own folder with its own home, so your existing Hermes, "
             "its launcher and your shell profile are left alone.")
        : tr("Not available on Windows: the Hermes installer always adds itself to your user PATH, which "
             "would change which hermes your terminals run.");

    if (d.workingHermesFound()) {
        addOption(Option::UseExisting, tr("Use this Hermes as it is (recommended)"),
                  tr("Consiglio won't modify, update, reinstall or migrate its configuration, environment or "
                     "data. It keeps finding hermes the usual way, so `hermes update` keeps working."));
    }
    if (!sandboxed() && !d.workingHermesFound() && !d.dataExists) {
        addOption(Option::InstallOfficial, tr("Install Hermes with the official installer"),
                  m_terminalAvailable()
                      ? tr("Opens a terminal running the installer from hermes-agent.nousresearch.com, so you can "
                           "see and answer every step.")
                      : tr("Runs the installer from hermes-agent.nousresearch.com here and shows its output. "
                           "Takes a few minutes; you choose a model provider afterwards."));
    }
    addOption(Option::ChooseExecutable, tr("Use a different hermes executable…"),
              tr("Point Consiglio at a specific hermes. That path is used as given."));
    m_exePath = new QLineEdit(choices);
    m_exePath->setPlaceholderText(tr("Path to hermes"));
    m_exePath->setClearButtonEnabled(true);
    ui::describe(m_exePath, tr("hermes executable"), tr("The hermes executable to use"));
    auto *exeRow = new QWidget(choices);
    auto *erl = new QHBoxLayout(exeRow);
    erl->setContentsMargins(t.px(26), 0, 0, 0);
    erl->addWidget(m_exePath, 1);
    auto *browseExe = new QPushButton(t.icon("folder-open"), tr("Browse…"), exeRow);
    ui::describe(browseExe, tr("Browse…"), tr("Choose the hermes executable"));
    erl->addWidget(browseExe);
    cl->addWidget(exeRow);
    connect(browseExe, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getOpenFileName(this, tr("Choose the hermes executable"), m_env.home);
        if (!f.isEmpty()) { m_exePath->setText(f); selectOption(Option::ChooseExecutable); }
    });

    if (sandboxed() || d.anythingFound()) {
        auto *r = sandboxed()
            ? addOption(Option::InstallSeparate, tr("Install Hermes into the sandbox"),
                        tr("Runs the official installer with HOME and HERMES_HOME inside the sandbox folder."))
            : addOption(Option::InstallSeparate, tr("Install a separate, fresh copy"), sepDesc);
        r->setEnabled(sepOk);
        m_rootPath = new QLineEdit(sandboxed() ? m_env.sandboxRoot : HermesSetup::defaultSeparateRoot(), choices);
        m_rootPath->setEnabled(sepOk && !sandboxed());
        ui::describe(m_rootPath, tr("Folder for the separate copy"),
                     tr("Everything the separate copy installs goes under this folder"));
        auto *rootRow = new QWidget(choices);
        auto *rrl = new QHBoxLayout(rootRow);
        rrl->setContentsMargins(t.px(26), 0, 0, 0);
        rrl->addWidget(m_rootPath, 1);
        auto *browseRoot = new QPushButton(t.icon("folder-open"), tr("Browse…"), rootRow);
        browseRoot->setEnabled(sepOk && !sandboxed());
        ui::describe(browseRoot, tr("Browse…"), tr("Choose a folder for the separate copy"));
        rrl->addWidget(browseRoot);
        cl->addWidget(rootRow);
        connect(browseRoot, &QPushButton::clicked, this, [this]() {
            const QString f = QFileDialog::getExistingDirectory(this, tr("Folder for the separate Hermes"), m_env.home);
            if (!f.isEmpty()) { m_rootPath->setText(f); selectOption(Option::InstallSeparate); }
        });
        connect(m_rootPath, &QLineEdit::textChanged, this, [this]() { updateState(); });
    }
    // Hermes data without an executable is still an existing Hermes: it is
    // never installed over (no "install into my data" option). The user can
    // point Consiglio at a hermes, or install a separate copy elsewhere.
    l->addWidget(choices);

    // API keys and provider settings found in this environment (names only —
    // values are never read into the dialog). Ask before including them in a
    // new copy, or in the Hermes processes Consiglio starts.
    const QStringList allKeys = d.allKeyNames();
    const bool existingHasEnv = d.dataExists && (d.hasKeys || d.hasProviderSettings());
    if (!allKeys.isEmpty() || existingHasEnv) {
        QVBoxLayout *kl = nullptr;
        auto *keysCard = card(this, &kl);
        kl->addWidget(text(tr("API KEYS AND PROVIDER"), "section", keysCard));
        QStringList found;
        if (d.hasProviderSettings()) {
            QString line = tr("Provider: %1").arg(d.provider.isEmpty() ? tr("(default)") : d.provider);
            if (!d.modelDefault.isEmpty()) line += QStringLiteral(" · ") + d.modelDefault;
            if (!d.modelBaseUrl.isEmpty()) line += QStringLiteral(" · ") + d.modelBaseUrl;
            found << line;
        }
        if (!allKeys.isEmpty())
            found << tr("API keys: %1  (names only — values are never shown)").arg(allKeys.join(QStringLiteral(", ")));
        kl->addWidget(text(found.join(QLatin1Char('\n')), "muted", keysCard));
        m_includeKeys = new QCheckBox(tr("Include the existing API keys and provider settings"), keysCard);
        m_includeKeys->setObjectName(QStringLiteral("setupIncludeExisting"));
        m_includeKeys->setChecked(!d.dataExists);
        kl->addWidget(m_includeKeys);
        m_keysNote = text(QString(), "faint", keysCard);
        m_keysNote->setObjectName(QStringLiteral("setupIncludeNote"));
        m_keysNote->setWordWrap(true);
        kl->addWidget(m_keysNote);
        connect(m_includeKeys, &QCheckBox::clicked, this, [this](bool) { m_includeTouched = true; });
        connect(m_includeKeys, &QCheckBox::toggled, this, [this](bool) { updateState(); });
        l->addWidget(keysCard);
    }

    // What will happen.
    QVBoxLayout *pl = nullptr;
    auto *previewCard = card(this, &pl);
    pl->setSpacing(t.px(4));
    pl->addWidget(text(tr("WHAT HAPPENS"), "section", previewCard));
    m_preview = mono(QString(), previewCard);
    m_preview->setAccessibleName(tr("What happens"));
    pl->addWidget(m_preview);
    l->addWidget(previewCard);

    m_status = text(QString(), "faint", this);
    m_status->setObjectName(QStringLiteral("setupStatus"));
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->setVisible(false);
    l->addWidget(m_status);

    // In-app installer output.
    m_log = new QPlainTextEdit(this);
    m_log->setObjectName(QStringLiteral("setupLog"));
    m_log->setReadOnly(true);
    m_log->setAccessibleName(tr("Installer output"));
    m_log->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    QFont mono = QApplication::font();
    mono.setFamily(QStringLiteral("monospace"));
    mono.setStyleHint(QFont::Monospace);
    if (mono.pointSizeF() > 0) mono.setPointSizeF(mono.pointSizeF() * 0.9);
    else if (mono.pixelSize() > 0) mono.setPixelSize(qMax(9, qRound(mono.pixelSize() * 0.9)));
    m_log->setFont(mono);
    m_log->setMinimumHeight(t.px(180));
    m_log->setVisible(false);
    l->addWidget(m_log, 1);

    auto *buttons = new QDialogButtonBox(this);
    m_skip = buttons->addButton(tr("Skip for now"), QDialogButtonBox::RejectRole);
    ui::describe(m_skip, tr("Skip for now"),
                 tr("Don't set anything up now. Consiglio asks again next time while no hermes is found"));
    // Outside the button box: QDialogButtonBox re-shows hidden buttons.
    m_cancel = new QPushButton(tr("Cancel install"), this);
    m_cancel->setObjectName(QStringLiteral("setupCancel"));
    ui::describe(m_cancel, tr("Cancel install"), tr("Stop the installer"));
    m_cancel->setVisible(false);
    m_continue = buttons->addButton(tr("Continue"), QDialogButtonBox::AcceptRole);
    m_continue->setProperty("role", "primary");
    m_continue->setObjectName(QStringLiteral("setupContinue"));
    m_skip->setObjectName(QStringLiteral("setupSkip"));
    m_continue->setDefault(true);
    ui::describe(m_continue, tr("Continue"), tr("Use the selected option"));
    auto *buttonRow = new QHBoxLayout();
    buttonRow->setContentsMargins(0, 0, 0, 0);
    buttonRow->addStretch(1);
    buttonRow->addWidget(m_cancel);
    buttonRow->addWidget(buttons);
    l->addLayout(buttonRow);
    connect(m_continue, &QPushButton::clicked, this, &HermesSetupDialog::onContinue);
    connect(m_skip, &QPushButton::clicked, this, &HermesSetupDialog::onSkip);
    connect(m_cancel, &QPushButton::clicked, this, &HermesSetupDialog::cancelInstall);
    connect(m_group, QOverload<int>::of(&QButtonGroup::buttonClicked), this, [this](int) { updateState(); });
    connect(m_exePath, &QLineEdit::textChanged, this, [this]() { updateState(); });

    // Defaults: an existing Hermes is used as-is.
    if (d.workingHermesFound()) selectOption(Option::UseExisting);
    else if (sandboxed()) selectOption(Option::InstallSeparate);
    else if (!d.dataExists) selectOption(Option::InstallOfficial);
    else selectOption(Option::ChooseExecutable);
    if (!d.executableProblem.isEmpty()) setStatus(d.executableProblem, true);
}

void HermesSetupDialog::rebuildDetails() {
    auto &t = th();
    auto *dl = qobject_cast<QVBoxLayout *>(m_details->layout());
    while (QLayoutItem *it = dl->takeAt(0)) { if (it->widget()) it->widget()->deleteLater(); delete it; }
    const auto &d = m_detection;
    if (!d.anythingFound() && d.hermesBinProblem.isEmpty() && d.executableProblem.isEmpty()) return;
    QVBoxLayout *cl = nullptr;
    auto *c = card(m_details, &cl);
    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(t.px(14));
    grid->setVerticalSpacing(t.px(6));
    grid->setColumnStretch(1, 1);
    int row = 0;
    auto addRow = [&](const QString &k, QWidget *v) {
        auto *kl = text(k, "muted", c);
        kl->setWordWrap(false);
        grid->addWidget(kl, row, 0, Qt::AlignTop);
        grid->addWidget(v, row, 1);
        ++row;
    };
    if (!d.pinnedExecutable.isEmpty()) {
        addRow(tr("Configured"),
               mono(d.executableProblem.isEmpty() ? d.pinnedExecutable
                                                  : tr("%1  (invalid)").arg(d.pinnedExecutable), c));
    }
    if (d.executableFound()) {
        addRow(tr("Version"), mono(d.version.isEmpty() ? tr("unknown (hermes --version gave no answer)") : d.version, c));
        const QString src = d.source == QLatin1String("HERMES_BIN") ? tr("from $HERMES_BIN")
                          : d.source == QLatin1String("PATH") ? tr("on PATH") : tr("in a standard install folder");
        addRow(tr("Executable"), mono(QStringLiteral("%1\n(%2)").arg(d.executable, src), c));
    }
    if (!d.executableProblem.isEmpty()) {
        auto *prob = text(d.executableProblem, "error", c);
        prob->setObjectName(QStringLiteral("setupExecutableProblem"));
        addRow(tr("Problem"), prob);
    }
    if (!d.hermesBinProblem.isEmpty()) addRow(tr("Note"), text(d.hermesBinProblem, "faint", c));
    if (d.dataExists) {
        addRow(tr("Data"), mono(d.dataDir, c));
        auto *chips = new QWidget(c);
        auto *flow = new ui::FlowLayout(chips, t.px(6), t.px(6));
        if (d.hasConfig) flow->addWidget(chip("file-code", tr("config.yaml"), chips));
        if (d.hasKeys) flow->addWidget(chip("shield", tr("API keys (.env, not read)"), chips));
        if (d.hasSessions)
            flow->addWidget(chip("history", tr("sessions (%1)").arg(QLocale().formattedDataSize(d.sessionsBytes)), chips));
        if (d.skillCount > 0) flow->addWidget(chip("sparkles", d.skillCount == 1 ? tr("1 skill") : tr("%1 skills").arg(d.skillCount), chips));
        if (d.hasCheckout) flow->addWidget(chip("package", tr("install (hermes-agent)"), chips));
        addRow(QString(), chips);
    } else if (!d.brokenExecutable.isEmpty()) {
        addRow(tr("Note"), text(tr("%1 was left by an install that didn't finish, and it doesn't run%2. "
                                   "Installing again finishes it.").arg(d.brokenExecutable,
                                   d.version.isEmpty() ? QString() : tr(" (%1)").arg(d.version)), "faint", c));
    } else if (!d.leftoverDir.isEmpty() && !d.executableFound()) {
        addRow(tr("Note"), text(tr("%1 holds what an unfinished install left behind (no settings, keys, sessions "
                                   "or skills). Installing again reuses it.").arg(d.leftoverDir), "faint", c));
    }
    cl->addLayout(grid);
    dl->addWidget(c);
}

HermesSetupDialog::Option HermesSetupDialog::selectedOption() const {
    return Option(m_group->checkedId());
}

void HermesSetupDialog::selectOption(Option option) {
    if (QRadioButton *r = radio(option)) r->setChecked(true);
    updateState();
}

bool HermesSetupDialog::isOptionAvailable(Option option) const { return radio(option) != nullptr; }
bool HermesSetupDialog::isOptionEnabled(Option option) const { return radio(option) && radio(option)->isEnabled(); }
QString HermesSetupDialog::commandPreview() const { return m_preview ? m_preview->text() : QString(); }
QString HermesSetupDialog::executablePath() const { return m_exePath->text().trimmed(); }
void HermesSetupDialog::setExecutablePath(const QString &p) { m_exePath->setText(p); }
QString HermesSetupDialog::separateRoot() const { return m_rootPath ? m_rootPath->text().trimmed() : QString(); }
void HermesSetupDialog::setSeparateRoot(const QString &p) { if (m_rootPath) m_rootPath->setText(p); }
bool HermesSetupDialog::includeExistingChecked() const { return m_includeKeys && m_includeKeys->isChecked(); }
void HermesSetupDialog::setIncludeExisting(bool on) {
    if (m_includeKeys) {
        m_includeTouched = true;
        m_includeKeys->setChecked(on);
    }
}

void HermesSetupDialog::updateState() {
    if (!m_group || m_group->checkedId() < 0 || !m_preview) return;
    const Option o = selectedOption();
    QString preview;
    bool ok = true;
    switch (o) {
    case Option::UseExisting:
        preview = tr("Run %1 acp\nNothing is installed, updated or changed.").arg(m_detection.executable);
        break;
    case Option::ChooseExecutable:
        ok = isExecutable(executablePath());
        preview = ok ? tr("Run %1 acp").arg(executablePath()) : tr("Choose a hermes executable.");
        break;
    case Option::InstallSeparate: {
        const QString root = separateRoot();
        // The sandbox is throwaway by design: its own HERMES_HOME is the
        // copy's home, so the overlap check doesn't apply there.
        const bool clash = root.isEmpty()
            || (!sandboxed() && (isInside(m_detection.dataDir, root) || isInside(root, m_detection.dataDir)))
            || QDir::cleanPath(root) == QDir::cleanPath(m_env.home);
        ok = HermesSetup::separateInstallSupported(m_env) && !clash;
        const auto c = HermesSetup::separateInstall(m_env, root);
        preview = clash ? tr("Choose a folder that isn't your home folder and doesn't contain or sit inside %1.").arg(m_detection.dataDir)
                        : (!m_terminalAvailable() && !c.inAppDisplay.isEmpty() ? c.inAppDisplay : c.display);
        break;
    }
    case Option::InstallOfficial: {
        const auto c = HermesSetup::officialInstall(m_env);
        preview = !m_terminalAvailable() && !c.inAppDisplay.isEmpty() ? c.inAppDisplay : c.display;
        break;
    }
    case Option::InstallIntoExistingData:
        ok = m_consent && m_consent->isChecked();
        preview = HermesSetup::officialInstall(m_env).display;
        break;
    }
    m_preview->setText(preview);
    m_continue->setEnabled(ok);
    if (m_includeKeys) {
        const bool existingHasEnv = m_detection.dataExists && (m_detection.hasKeys || m_detection.hasProviderSettings());
        if (o == Option::UseExisting) {
            m_includeKeys->setEnabled(false);
            if (!m_includeTouched) m_includeKeys->setChecked(true);
            m_keysNote->setText(tr("This Hermes keeps using its own API keys and provider settings; nothing is copied or changed."));
        } else if (o == Option::InstallSeparate && existingHasEnv) {
            m_includeKeys->setEnabled(true);
            if (!m_includeTouched) m_includeKeys->setChecked(false);
            m_includeKeys->setText(tr("Include the existing API keys and provider settings in the new copy"));
            m_keysNote->setText(tr("Copies .env and sets model.provider, model.base_url and model.default in the new copy's "
                                   "HERMES_HOME after the install. Leave unchecked for a completely fresh environment."));
        } else {
            m_includeKeys->setEnabled(true);
            if (!m_includeTouched) m_includeKeys->setChecked(!existingHasEnv);
            m_includeKeys->setText(tr("Include the API keys found in the environment"));
            m_keysNote->setText(m_includeKeys->isChecked()
                ? tr("Hermes runs with these environment variables as they are.")
                : tr("Hermes will be started without these API-key variables, so it starts with no provider."));
        }
    }
    if (!m_installerStarted) {
        const bool install = o == Option::InstallOfficial || o == Option::InstallSeparate || o == Option::InstallIntoExistingData;
        m_continue->setText(!install ? tr("Continue") : m_terminalAvailable() ? tr("Open installer") : tr("Install"));
    }
}

void HermesSetupDialog::setStatus(const QString &text, bool error) {
    m_status->setText(text);
    m_status->setProperty("role", error ? "error" : "faint");
    m_status->style()->unpolish(m_status);
    m_status->style()->polish(m_status);
    m_status->setVisible(!text.isEmpty());
    if (isVisible()) ui::refit(this);
}

void HermesSetupDialog::setInstalling(bool installing) {
    m_choices->setEnabled(!installing);
    m_cancel->setVisible(installing);
    m_skip->setVisible(!installing);
    m_continue->setEnabled(!installing);
    if (installing) m_continue->setText(tr("Installing…"));
}

bool HermesSetupDialog::startInstaller(const HermesSetup::InstallCommand &cmd) {
    QString error;
    if (m_terminalAvailable() && m_launcher) {
        static int counter = 0;
        HermesSetup::InstallCommand terminalCmd = cmd;
        terminalCmd.statusFile = QDir(QDir::tempPath()).filePath(
            QStringLiteral("consiglio-install-%1-%2.status").arg(QCoreApplication::applicationPid()).arg(++counter));
        QFile::remove(terminalCmd.statusFile);
        QFile::remove(terminalCmd.statusFile + QStringLiteral(".hint"));
        if (m_launcher(terminalCmd, &error)) {
            m_statusFile = terminalCmd.statusFile;
            m_installerStarted = true;
            m_continueEarlyArmed = false;
            setStatus(tr("The installer is running in a terminal: answer its questions there. Consiglio "
                         "continues by itself when it finishes."));
            m_continue->setText(tr("Check again"));
            m_poll->start();
            return true;
        }
    }
    // No terminal (or it wouldn't open): run the installer here instead.
    if (!cmd.inAppScript.isEmpty() || !m_inAppOverride.isEmpty()) {
        startInAppInstall(cmd);
        return true;
    }
    setStatus(error.isEmpty() ? tr("Couldn't start the installer.") : error, true);
    return false;
}

void HermesSetupDialog::startInAppInstall(const HermesSetup::InstallCommand &cmd) {
    m_log->clear();
    m_log->setVisible(true);
    m_installerStarted = true;
    setInstalling(true);
    setStatus(tr("Installing Hermes Agent. This takes a few minutes; the installer's output is below."));
    const QString script = m_inAppOverride.isEmpty() ? cmd.inAppScript : m_inAppOverride;
    m_log->appendPlainText(tr("Running the official Hermes installer without a terminal (steps that would ask "
                              "questions are skipped):"));
    m_log->appendPlainText(QStringLiteral("$ %1\n").arg(m_inAppOverride.isEmpty() ? cmd.inAppDisplay : script));
    m_runner->start(script);
}

void HermesSetupDialog::cancelInstall() {
    if (!installRunning()) return;
    m_cancel->setEnabled(false);
    setStatus(tr("Stopping the installer…"));
    m_runner->cancel();
}

void HermesSetupDialog::onInAppFinished(int code, bool cancelled, const QString &error) {
    m_cancel->setEnabled(true);
    setInstalling(false);
    if (cancelled) {
        m_installerStarted = false;
        updateState();
        setStatus(tr("Install cancelled. Anything the installer had already downloaded is left where it was; "
                     "running it again picks up from there."));
        return;
    }
    if (code == 0 && hermesAppeared()) return;
    m_installerStarted = false;
    updateState();
    m_continue->setText(tr("Try again"));
    // The script's own diagnosis (missing curl/git, no network) wins.
    QString hint;
    for (const QString &line : logText().split(QLatin1Char('\n')))
        if (line.startsWith(QLatin1String("consiglio-hint: "))) hint = line.mid(16).trimmed();
    if (!error.isEmpty()) setStatus(error, true);
    else if (!hint.isEmpty()) setStatus(hint, true);
    else if (code == 0)
        setStatus(tr("The installer finished, but no hermes executable turned up in the usual places. "
                     "Check the output above, or point Consiglio at hermes with “Use a different hermes executable”."), true);
    else
        setStatus(tr("The installer stopped with an error (exit code %1). The output above says why; "
                     "fix that and click Try again.").arg(code), true);
}

// Is the hermes the pending install was meant to produce there now? If so,
// remember the choice (nothing pinned) and close.
bool HermesSetupDialog::hermesAppeared() {
    if (m_pendingInstall == Option::InstallSeparate) {
        for (const QString &p : HermesSetup::separateExecutableCandidates(separateRoot(), m_env.windows)) {
            if (isExecutable(p)) {
                if (m_includeKeys && m_includeKeys->isChecked() && m_detection.dataExists
                    && (m_detection.hasKeys || m_detection.hasProviderSettings())) {
                    QString err;
                    if (!HermesSetup::includeExistingInSeparate(m_env, m_detection, separateRoot(), &err))
                        m_includeError = err;
                }
                HermesSetup::saveChoice(HermesSetup::Choice::Separate, QString(), separateRoot());
                succeed(HermesSetup::Choice::Separate);
                return true;
            }
        }
        return false;
    }
    m_detection = HermesSetup::detect(m_env, 3000);
    // A launcher that doesn't run isn't a finished install.
    if (!m_detection.workingHermesFound()) return false;
    HermesSetup::saveChoice(HermesSetup::Choice::Installed);
    succeed(HermesSetup::Choice::Installed);
    return true;
}

void HermesSetupDialog::succeed(HermesSetup::Choice choice) {
    m_saved = choice;
    m_installedNow = true;
    m_poll->stop();
    accept();
}

void HermesSetupDialog::reject() {
    // Escape / the close button while installing means "stop", not "leave
    // an orphaned installer running".
    if (installRunning()) { cancelInstall(); return; }
    QDialog::reject();
}

void HermesSetupDialog::onContinue() {
    const Option o = selectedOption();
    if (m_installerStarted) { recheck(); return; }
    switch (o) {
    case Option::UseExisting:
        HermesSetup::saveIncludeExistingKeys(true);
        HermesSetup::saveChoice(HermesSetup::Choice::UseExisting);
        m_saved = HermesSetup::Choice::UseExisting;
        accept();
        return;
    case Option::ChooseExecutable:
        if (!isExecutable(executablePath())) return;
        HermesSetup::saveIncludeExistingKeys(true);
        HermesSetup::saveChoice(HermesSetup::Choice::Custom, executablePath());
        m_saved = HermesSetup::Choice::Custom;
        accept();
        return;
    case Option::InstallSeparate:
    case Option::InstallOfficial: {
        // Look again right before installing: something may have appeared
        // since the dialog opened, and nothing existing is ever installed over.
        const QString existing = existingHermesAt(o);
        if (!existing.isEmpty()) {
            setStatus(tr("A Hermes is already there (%1). Consiglio never installs over an existing Hermes — "
                         "use it as it is, or choose another folder.").arg(existing), true);
            if (o == Option::InstallOfficial) {
                m_detection = HermesSetup::detect(m_env, 3000);
                rebuildDetails();
            }
            return;
        }
        const auto cmd = o == Option::InstallSeparate ? HermesSetup::separateInstall(m_env, separateRoot())
                                                      : HermesSetup::officialInstall(m_env);
        // Remember the answer to "include the existing API keys and provider
        // settings?". Checked = include them; unchecked = a clean start (the
        // named variables are kept out of the Hermes processes Consiglio starts).
        const bool include = !m_includeKeys || m_includeKeys->isChecked();
        HermesSetup::saveIncludeExistingKeys(include, include ? QStringList() : m_detection.allKeyNames());
        if (!confirmInstall(cmd, o == Option::InstallSeparate)) {
            setStatus(tr("Nothing was installed."));
            return;
        }
        m_pendingInstall = o;
        startInstaller(cmd);
        return;
    }
    case Option::InstallIntoExistingData:
        return;   // never offered: an existing Hermes is not installed over
    }
}

void HermesSetupDialog::recheck() {
    if (installRunning()) return;
    checkTerminalInstall(true);
}

void HermesSetupDialog::installFailed(const QString &message) {
    m_poll->stop();
    m_installerStarted = false;
    m_continueEarlyArmed = false;
    updateState();
    m_continue->setText(tr("Try again"));
    setStatus(message, true);
}

void HermesSetupDialog::checkTerminalInstall(bool clicked) {
    QFile status(m_statusFile);
    if (!m_statusFile.isEmpty() && status.open(QIODevice::ReadOnly)) {
        bool ok = false;
        const int code = QString::fromUtf8(status.readAll()).trimmed().toInt(&ok);
        status.close();
        if (!ok) return;   // being written; next tick
        QString hint;
        QFile hf(m_statusFile + QStringLiteral(".hint"));
        if (hf.open(QIODevice::ReadOnly)) hint = QString::fromUtf8(hf.readAll()).trimmed();
        QFile::remove(m_statusFile);
        QFile::remove(m_statusFile + QStringLiteral(".hint"));
        m_statusFile.clear();
        if (code == 0) {
            if (hermesAppeared()) return;
            installFailed(tr("The installer finished, but no hermes executable turned up in the usual places. "
                             "Check the terminal's output, or point Consiglio at hermes with “Use a different "
                             "hermes executable”."));
        } else if (!hint.isEmpty()) {
            installFailed(hint);
        } else if (code == 129) {
            installFailed(tr("The terminal was closed before the installer finished. Click Try again to run it again."));
        } else {
            installFailed(tr("The installer stopped with an error (exit code %1). The terminal shows why; fix that "
                             "and click Try again.").arg(code));
        }
        return;
    }
    if (!clicked) return;   // still running; keep waiting
    // Still running. A hermes can exist long before the installer is done
    // (it then asks setup questions), so continuing now needs a second click.
    const auto d = HermesSetup::detect(m_env, 0);
    const bool present = m_pendingInstall == Option::InstallSeparate ? !existingHermesAt(Option::InstallSeparate).isEmpty()
                                                                     : d.workingHermesFound();
    if (!present) {
        setStatus(tr("The installer is still running in the terminal. Consiglio continues by itself when it finishes."));
        return;
    }
    if (m_continueEarlyArmed) {
        if (hermesAppeared()) return;
    }
    m_continueEarlyArmed = true;
    setStatus(tr("Hermes is installed, but the installer is still running in the terminal (it may be asking setup "
                 "questions). Finish it there, or click Check again once more to continue now."));
}

void HermesSetupDialog::onSkip() {
    // Not permanent: shouldPrompt() asks again on the next launch while no
    // hermes resolves.
    HermesSetup::saveChoice(HermesSetup::Choice::Skipped);
    m_saved = HermesSetup::Choice::Skipped;
    QDialog::reject();
}

HermesSetup::Choice HermesSetupDialog::runIfNeeded(QWidget *parent, bool *installedNow) {
    if (installedNow) *installedNow = false;
    // A remote host runs its own Hermes; nothing to set up on this machine.
    if (!HostManager::active().isLocal()) return HermesSetup::savedChoice();
    const auto env = HermesSetup::Environment::current();
    if (!HermesSetup::shouldPrompt(env)) return HermesSetup::savedChoice();
    HermesSetupDialog dlg(env, HermesSetup::detect(env), parent);
    dlg.exec();
    if (installedNow) *installedNow = dlg.installedNow();
    return dlg.savedChoice();
}
