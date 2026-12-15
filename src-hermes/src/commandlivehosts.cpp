#include "commandlivehosts.h"

#include "theme.h"
#include "uiutil.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QDesktopServices>
#include <QUrl>
#include <QRegularExpression>
#include <QVBoxLayout>

namespace {

QString quoteArg(const QString &s) {
    QString out = s;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    out.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + out + QLatin1Char('"');
}

bool textAction(const QString &action) {
    return action == QLatin1String("set") || action == QLatin1String("draft")
        || action == QLatin1String("subgoal-add") || action == QLatin1String("add")
        || action == QLatin1String("create") || action == QLatin1String("search")
        || action == QLatin1String("install") || action == QLatin1String("apply");
}

} // namespace

// ─── LivePanelHost ────────────────────────────────────────────────────────

void LivePanelHost::build(CommandHostDialog &shell) {
    m_shell = &shell;
    auto *root = shell.bodyLayout();
    auto *page = shell.bodyWidget();
    if (!root || !page) return;
    auto &t = Theme::instance();

    m_status = new QLabel(page);
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
    m_status->setObjectName(QStringLiteral("commandLiveStatus"));
    m_status->setProperty("role", "card");
    m_status->setProperty("state", QStringLiteral("completed"));
    m_status->setText(CommandHostDialog::tr("Loading…"));
    m_status->setStyleSheet(QStringLiteral("padding: %1px %2px;").arg(t.px(10)).arg(t.px(12)));
    root->addWidget(m_status);

    auto *toolbar = new QHBoxLayout();
    toolbar->setSpacing(t.px(8));

    m_action = new QComboBox(page);
    m_action->setMinimumWidth(180);
    ui::describe(m_action, CommandHostDialog::tr("Action"),
                 CommandHostDialog::tr("Choose what Save will apply"));
    for (const auto &a : actions())
        m_action->addItem(a.second, a.first);
    if (m_action->count() > 0) m_action->setCurrentIndex(0);
    QObject::connect(m_action, static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged),
                     &shell, [this](int) { refreshChrome(); });
    toolbar->addWidget(m_action, 1);

    m_interval = new QLineEdit(page);
    m_interval->setPlaceholderText(CommandHostDialog::tr("Interval (e.g. 10m)"));
    m_interval->setMaximumWidth(140);
    ui::describe(m_interval, CommandHostDialog::tr("Interval"),
                 CommandHostDialog::tr("How often the heartbeat or loop should run"));
    QObject::connect(m_interval, &QLineEdit::textChanged, &shell, [this]() {
        if (this->shell()) this->shell()->refreshSaveEnabled();
    });
    toolbar->addWidget(m_interval);

    m_days = new QSpinBox(page);
    m_days->setRange(1, 365);
    m_days->setValue(7);
    m_days->setSuffix(CommandHostDialog::tr(" days"));
    ui::describe(m_days, CommandHostDialog::tr("Days"),
                 CommandHostDialog::tr("How many days of insights to show"));
    toolbar->addWidget(m_days);

    m_diffMode = new QComboBox(page);
    m_diffMode->addItem(CommandHostDialog::tr("Session (with last)"), QStringLiteral(""));
    m_diffMode->addItem(CommandHostDialog::tr("Branch"), QStringLiteral("--branch"));
    m_diffMode->addItem(CommandHostDialog::tr("All"), QStringLiteral("--all"));
    ui::describe(m_diffMode, CommandHostDialog::tr("Diff mode"),
                 CommandHostDialog::tr("Which files to include in the report"));
    toolbar->addWidget(m_diffMode);

    m_optionStat = new QCheckBox(CommandHostDialog::tr("Summary only"), page);
    m_optionStat->setChecked(true);
    ui::describe(m_optionStat, CommandHostDialog::tr("Summary only"),
                 CommandHostDialog::tr("Show a compact --stat report instead of a full patch"));
    toolbar->addWidget(m_optionStat);

    m_optionAll = new QCheckBox(CommandHostDialog::tr("Restore all files"), page);
    ui::describe(m_optionAll, CommandHostDialog::tr("Restore all files"),
                 CommandHostDialog::tr("Include --all so the rollback is not limited to files touched this session"));
    toolbar->addWidget(m_optionAll);

    toolbar->addStretch(1);
    root->addLayout(toolbar);

    m_prompt = new QPlainTextEdit(page);
    m_prompt->setObjectName(QStringLiteral("commandLivePrompt"));
    m_prompt->setPlaceholderText(CommandHostDialog::tr("Text"));
    ui::describe(m_prompt, CommandHostDialog::tr("Text"),
                 CommandHostDialog::tr("Text to apply for the selected action"));
    m_prompt->setMaximumHeight(t.px(96));
    m_prompt->setTabChangesFocus(true);
    QObject::connect(m_prompt, &QPlainTextEdit::textChanged, &shell, [this]() {
        if (this->shell()) this->shell()->refreshSaveEnabled();
    });
    root->addWidget(m_prompt);

    m_list = new QListWidget(page);
    m_list->setObjectName(QStringLiteral("commandLiveList"));
    m_list->setAlternatingRowColors(true);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setMinimumHeight(t.px(100));
    ui::describe(m_list, CommandHostDialog::tr("Items"),
                 CommandHostDialog::tr("Select a row to act on. Nothing is changed until you Save."));
    QObject::connect(m_list, &QListWidget::currentItemChanged, &shell, [this]() {
        if (this->shell()) this->shell()->refreshSaveEnabled();
    });
    root->addWidget(m_list, 1);

    if (showQueueEditor()) {
        auto *editRow = new QHBoxLayout();
        editRow->setSpacing(t.px(8));
        m_addItem = new QPushButton(CommandHostDialog::tr("Add"), page);
        m_removeItem = new QPushButton(CommandHostDialog::tr("Remove"), page);
        m_moveUp = new QPushButton(CommandHostDialog::tr("Move up"), page);
        m_moveDown = new QPushButton(CommandHostDialog::tr("Move down"), page);
        ui::describe(m_addItem, CommandHostDialog::tr("Add"),
                     CommandHostDialog::tr("Append the text above as a new queued prompt (applied on Save)"));
        ui::describe(m_removeItem, CommandHostDialog::tr("Remove"),
                     CommandHostDialog::tr("Remove the selected prompt from the list (applied on Save)"));
        ui::describe(m_moveUp, CommandHostDialog::tr("Move up"),
                     CommandHostDialog::tr("Move the selected prompt earlier in the queue"));
        ui::describe(m_moveDown, CommandHostDialog::tr("Move down"),
                     CommandHostDialog::tr("Move the selected prompt later in the queue"));
        QObject::connect(m_addItem, &QPushButton::clicked, &shell, [this]() { addItemFromField(); });
        QObject::connect(m_removeItem, &QPushButton::clicked, &shell, [this]() {
            removeSelectedLiveItem();
            updateStatus();
            if (this->shell()) this->shell()->refreshSaveEnabled();
        });
        QObject::connect(m_moveUp, &QPushButton::clicked, &shell, [this]() {
            moveSelectedLiveItem(-1);
            updateStatus();
            if (this->shell()) this->shell()->refreshSaveEnabled();
        });
        QObject::connect(m_moveDown, &QPushButton::clicked, &shell, [this]() {
            moveSelectedLiveItem(1);
            updateStatus();
            if (this->shell()) this->shell()->refreshSaveEnabled();
        });
        editRow->addWidget(m_addItem);
        editRow->addWidget(m_removeItem);
        editRow->addWidget(m_moveUp);
        editRow->addWidget(m_moveDown);
        editRow->addStretch(1);
        root->addLayout(editRow);
    }

    m_body = new QPlainTextEdit(page);
    m_body->setObjectName(QStringLiteral("commandLiveBody"));
    m_body->setReadOnly(true);
    m_body->setMinimumHeight(t.px(72));
    m_body->setPlaceholderText(CommandHostDialog::tr("Report"));
    m_body->setStyleSheet(QStringLiteral("font-family: \"JetBrains Mono\", \"DejaVu Sans Mono\", monospace;"));
    ui::describe(m_body, CommandHostDialog::tr("Report"),
                 CommandHostDialog::tr("Output from Hermes for this command"));
    root->addWidget(m_body, 1);

    refreshChrome();
}

void LivePanelHost::seedReport(const QString &report) {
    ingestReport(name(), report);
}

void LivePanelHost::setStatusText(const QString &text) {
    m_statusText = text;
    updateStatus();
}

void LivePanelHost::refreshChrome() {
    const QString a = liveAction();
    const QString n = name();
    const bool needsText = textAction(a)
        || (showQueueEditor() && a == QLatin1String("edit"))
        || (n == QLatin1String("diff") && a == QLatin1String("refresh"));
    if (m_prompt) {
        m_prompt->setVisible(needsText);
        m_prompt->setPlaceholderText(placeholder(a));
        if (showQueueEditor()) m_prompt->setMaximumHeight(56);
    }
    if (m_interval) {
        m_interval->setVisible(showInterval());
        if (showInterval() && n == QLatin1String("cron")) {
            m_interval->setPlaceholderText(CommandHostDialog::tr("Schedule (e.g. every 2h)"));
            m_interval->setMaximumWidth(220);
            ui::describe(m_interval, CommandHostDialog::tr("Schedule"),
                         CommandHostDialog::tr("When the task should run, such as every 2h or a cron expression"));
        } else {
            m_interval->setPlaceholderText(CommandHostDialog::tr("Interval (e.g. 10m)"));
            m_interval->setMaximumWidth(140);
            ui::describe(m_interval, CommandHostDialog::tr("Interval"),
                         CommandHostDialog::tr("How often the heartbeat or loop should run"));
        }
    }
    if (m_days) m_days->setVisible(showDays());
    if (m_diffMode) m_diffMode->setVisible(showDiffOpts());
    if (m_optionStat) m_optionStat->setVisible(showDiffOpts());
    if (m_optionAll) m_optionAll->setVisible(showOptionAll());
    if (m_list) m_list->setVisible(showList());
    const bool reportFirst = n == QLatin1String("debug") || n == QLatin1String("insights")
        || n == QLatin1String("diff");
    const bool bodyOn = showBody() || !showList() || n == QLatin1String("memory");
    if (m_body) {
        const bool hasText = !m_body->toPlainText().trimmed().isEmpty();
        m_body->setVisible(bodyOn && (hasText || reportFirst));
    }
    const bool editorOn = showQueueEditor() && a != QLatin1String("clear");
    if (m_addItem) m_addItem->setVisible(editorOn);
    if (m_removeItem) m_removeItem->setVisible(editorOn);
    if (m_moveUp) m_moveUp->setVisible(editorOn);
    if (m_moveDown) m_moveDown->setVisible(editorOn);

    if (auto *s = this->shell()) {
        const Kind k = kindOf(a);
        if (k == Kind::Never) {
            s->setSaveVisible(false);
        } else if (isDangerous(a)) {
            s->setSaveVisible(true);
            s->setSaveText(CommandHostDialog::tr("Confirm"));
        } else if (n == QLatin1String("insights") || n == QLatin1String("diff")
                   || a == QLatin1String("search") || a == QLatin1String("inspect")
                   || a == QLatin1String("diff-item")) {
            s->setSaveVisible(true);
            s->setSaveText(CommandHostDialog::tr("Run"));
        } else {
            s->setSaveVisible(true);
            s->setSaveText(CommandHostDialog::tr("Save"));
        }
        s->refreshSaveEnabled();
    }
}

void LivePanelHost::updateStatus(const QString &report) {
    if (!report.isEmpty()) {
        const QString status = CommandUi::statusFromReport(report);
        if (!status.isEmpty()) m_statusText = status;
    }
    if (m_status) {
        QString text = m_statusText;
        if (text.isEmpty()) text = CommandHostDialog::tr("Nothing loaded yet. Press Refresh, or Save when you have a change.");
        if (showQueueEditor() && m_items != m_original)
            text += CommandHostDialog::tr("\nEdits are local until you Save.");
        m_status->setText(text);
    }
}

bool LivePanelHost::isDangerous(const QString &action) const {
    return action == QLatin1String("restore") || action == QLatin1String("clear")
        || action == QLatin1String("remove") || action == QLatin1String("prune")
        || action == QLatin1String("upload") || action == QLatin1String("install")
        || action == QLatin1String("stop") || action == QLatin1String("run");
}

bool LivePanelHost::isReportAction(const QString &action) const {
    return action == QLatin1String("refresh") || action == QLatin1String("search")
        || action == QLatin1String("inspect") || action == QLatin1String("diff-item");
}

bool LivePanelHost::keepOpenFor(const QString &action) const {
    return action != QLatin1String("restore") && action != QLatin1String("upload");
}

QString LivePanelHost::placeholder(const QString &action) const {
    Q_UNUSED(action);
    return CommandHostDialog::tr("Text");
}

void LivePanelHost::afterIngest(const QString &command, const QString &text) {
    Q_UNUSED(command);
    Q_UNUSED(text);
}

bool LivePanelHost::dirty() const {
    const QString a = liveAction();
    switch (kindOf(a)) {
    case Kind::Always:
        return true;
    case Kind::NeedsSelection:
        return !selectedValue().isEmpty();
    case Kind::NeedsText:
        return !textArgument().isEmpty();
    case Kind::NeedsIntervalOrText:
        return !textArgument().isEmpty() || !intervalText().isEmpty();
    case Kind::ListEdit:
        return m_items != m_original;
    case Kind::Report:
        if (a == QLatin1String("search")) return !textArgument().isEmpty();
        if (a == QLatin1String("inspect") || a == QLatin1String("diff-item"))
            return !selectedValue().isEmpty();
        return true;
    case Kind::Never:
        return false;
    }
    return false;
}

QString LivePanelHost::line() const {
    const QStringList lines = applyLines();
    return lines.isEmpty() ? QString() : lines.first();
}

CommandApplyRequest LivePanelHost::request() const {
    CommandApplyRequest req = CommandHost::request();
    req.quietLines = applyLines();
    if (req.quietLines.isEmpty() && !req.quietLine.isEmpty())
        req.quietLines << req.quietLine;
    req.keepOpen = keepOpenFor(liveAction());
    req.reseedAfter = req.keepOpen && !isReportAction(liveAction());
    req.value = selectedValue();
    return req;
}

QString LivePanelHost::liveAction() const {
    return m_action ? m_action->currentData().toString() : QString();
}

void LivePanelHost::setLiveAction(const QString &action) {
    if (!m_action) return;
    const int i = m_action->findData(action);
    if (i >= 0) m_action->setCurrentIndex(i);
}

void LivePanelHost::rebuildList() {
    if (!m_list) return;
    const QString keep = selectedValue();
    QSignalBlocker block(m_list);
    m_list->clear();
    for (const auto &it : m_items) {
        auto *row = new QListWidgetItem(it.name.isEmpty() ? it.value : it.name);
        row->setData(Qt::UserRole, it.value);
        if (!it.description.isEmpty()) row->setToolTip(it.description);
        m_list->addItem(row);
    }
    if (!keep.isEmpty()) {
        for (int i = 0; i < m_list->count(); ++i) {
            if (m_list->item(i)->data(Qt::UserRole).toString() == keep) {
                m_list->setCurrentRow(i);
                break;
            }
        }
    }
}

void LivePanelHost::setLiveItems(const QList<CommandPickerItem> &items, bool markClean) {
    m_items = items;
    if (markClean) m_original = items;
    rebuildList();
    updateStatus();
    if (this->shell()) this->shell()->refreshSaveEnabled();
}

void LivePanelHost::addLiveItem(const QString &text) {
    const QString t = text.trimmed();
    if (t.isEmpty()) return;
    m_items.push_back({t, t, QString(), QString()});
    rebuildList();
    if (m_list) m_list->setCurrentRow(m_list->count() - 1);
    updateStatus();
    if (this->shell()) this->shell()->refreshSaveEnabled();
}

void LivePanelHost::addItemFromField() {
    const QString t = textArgument();
    if (t.isEmpty()) return;
    addLiveItem(t);
    setTextArgument(QString());
}

void LivePanelHost::removeSelectedLiveItem() {
    const QString v = selectedValue();
    if (v.isEmpty() && !m_items.isEmpty() && m_list && m_list->currentRow() < 0) {
        // No current row: drop the last item (used by tests after an add).
    }
    int row = m_list ? m_list->currentRow() : -1;
    if (row < 0 || row >= m_items.size()) return;
    m_items.removeAt(row);
    rebuildList();
    if (m_list && m_list->count() > 0)
        m_list->setCurrentRow(qMin(row, m_list->count() - 1));
}

void LivePanelHost::moveSelectedLiveItem(int delta) {
    int row = m_list ? m_list->currentRow() : -1;
    if (row < 0) {
        const QString v = selectedValue();
        for (int i = 0; i < m_items.size(); ++i) {
            if (m_items[i].value == v) { row = i; break; }
        }
    }
    const int dest = row + delta;
    if (row < 0 || dest < 0 || dest >= m_items.size()) return;
    m_items.swapItemsAt(row, dest);
    rebuildList();
    if (m_list) m_list->setCurrentRow(dest);
}

QString LivePanelHost::selectedValue() const {
    if (m_list && m_list->currentItem())
        return m_list->currentItem()->data(Qt::UserRole).toString();
    return {};
}

void LivePanelHost::setSelectedValue(const QString &value) {
    if (!m_list) return;
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->data(Qt::UserRole).toString() == value) {
            m_list->setCurrentRow(i);
            return;
        }
    }
}

QString LivePanelHost::textArgument() const {
    return m_prompt ? m_prompt->toPlainText().trimmed() : QString();
}

void LivePanelHost::setTextArgument(const QString &text) {
    if (m_prompt) m_prompt->setPlainText(text);
}

QString LivePanelHost::intervalText() const {
    return m_interval ? m_interval->text().trimmed() : QString();
}

void LivePanelHost::setIntervalText(const QString &text) {
    if (m_interval) m_interval->setText(text);
}

int LivePanelHost::insightDays() const {
    return m_days ? m_days->value() : 7;
}

void LivePanelHost::setInsightDays(int n) {
    if (m_days) m_days->setValue(n);
}

QString LivePanelHost::diffMode() const {
    return m_diffMode ? m_diffMode->currentData().toString() : QString();
}

void LivePanelHost::setDiffMode(const QString &mode) {
    if (!m_diffMode) return;
    const int i = m_diffMode->findData(mode);
    if (i >= 0) m_diffMode->setCurrentIndex(i);
}

bool LivePanelHost::optionAll() const {
    return m_optionAll && m_optionAll->isChecked();
}

void LivePanelHost::setOptionAll(bool on) {
    if (m_optionAll) m_optionAll->setChecked(on);
}

bool LivePanelHost::optionStat() const {
    return m_optionStat && m_optionStat->isChecked();
}

void LivePanelHost::setOptionStat(bool on) {
    if (m_optionStat) m_optionStat->setChecked(on);
}

void LivePanelHost::ingestReport(const QString &commandName, const QString &text) {
    const QString n = name();
    if (m_body && (commandName == QLatin1String("debug") || commandName == QLatin1String("insights")
                   || commandName == QLatin1String("diff") || commandName == QLatin1String("agents")
                   || commandName == QLatin1String("rollback") || commandName == QLatin1String("skills")
                   || commandName.startsWith(QLatin1String("rollback ")))) {
        if (m_body->isVisible() || commandName == QLatin1String("debug")
            || commandName == QLatin1String("insights") || commandName == QLatin1String("diff"))
            m_body->setPlainText(text);
    }
    const QString seedName = (n == QLatin1String("subgoal") || commandName == QLatin1String("subgoal")
                              || commandName == QLatin1String("goal"))
                             ? (commandName == QLatin1String("subgoal") ? QStringLiteral("goal") : n)
                             : (commandName.isEmpty() ? n : commandName);
    if (commandName == QLatin1String("goal") || commandName == QLatin1String("heartbeat")
        || commandName == QLatin1String("loop") || commandName == QLatin1String("queue")
        || commandName == QLatin1String("memory") || commandName == QLatin1String("cron")
        || commandName == QLatin1String("snapshot") || commandName == QLatin1String("suggestions")
        || commandName == QLatin1String("blueprint") || commandName == QLatin1String("agents")
        || commandName == QLatin1String("skills") || commandName == QLatin1String("rollback")
        || commandName == QLatin1String("usage") || commandName == QLatin1String("debug")
        || commandName == QLatin1String("insights") || commandName == QLatin1String("diff")
        || commandName.isEmpty()) {
        const QString status = CommandUi::statusFromReport(text);
        if (!status.isEmpty()) m_statusText = status;
    }
    const QList<CommandPickerItem> parsed = CommandUi::itemsFromLiveReport(seedName, text);
    const bool isListSeed = commandName == QLatin1String("subgoal")
        || commandName == QLatin1String("queue") || commandName == QLatin1String("memory")
        || commandName == QLatin1String("skills") || commandName == QLatin1String("rollback")
        || commandName == QLatin1String("snapshot") || commandName == QLatin1String("cron")
        || commandName == QLatin1String("suggestions") || commandName == QLatin1String("blueprint")
        || commandName == QLatin1String("agents")
        || ((n == QLatin1String("goal") || n == QLatin1String("subgoal"))
            && commandName == QLatin1String("subgoal"));
    if (isListSeed) {
        setLiveItems(parsed, true);
    } else if (commandName != QLatin1String("goal") && commandName != QLatin1String("heartbeat")
               && commandName != QLatin1String("loop") && !parsed.isEmpty()
               && m_items.isEmpty()) {
        setLiveItems(parsed, true);
    }
    if (m_body && (commandName == QLatin1String("memory") || commandName == QLatin1String("queue")
                   || commandName == QLatin1String("cron") || commandName == QLatin1String("snapshot")
                   || commandName == QLatin1String("suggestions") || commandName == QLatin1String("blueprint"))) {
        if (m_body->toPlainText().trimmed().isEmpty()) m_body->setPlainText(text);
    }
    afterIngest(commandName, text);
    updateStatus();
    if (this->shell()) this->shell()->refreshSaveEnabled();
}

// ─── Per-command hosts ────────────────────────────────────────────────────

QString GoalHost::goalHint() const {
    return CommandUi::liveHint(QStringLiteral("goal"),
                               name() == QLatin1String("goal") ? command().argsHint : QString());
}

QString GoalHost::subgoalHint() const {
    return CommandUi::liveHint(QStringLiteral("subgoal"),
                               name() == QLatin1String("subgoal") ? command().argsHint : QString());
}

QList<QPair<QString, QString>> GoalHost::actions() const {
    // Offer what this Hermes advertises; with no catalog yet, offer everything.
    const QString g = goalHint();
    const QString s = subgoalHint();
    auto offers = [](const QString &hint, const char *word) {
        return hint.isEmpty() || CommandUi::hintOffers(hint, QLatin1String(word));
    };
    QList<QPair<QString, QString>> out;
    out << qMakePair(QStringLiteral("set"), CommandHostDialog::tr("Set goal"));
    if (offers(g, "draft")) out << qMakePair(QStringLiteral("draft"), CommandHostDialog::tr("Draft from instruction"));
    if (offers(g, "pause")) out << qMakePair(QStringLiteral("pause"), CommandHostDialog::tr("Pause"));
    if (offers(g, "resume")) out << qMakePair(QStringLiteral("resume"), CommandHostDialog::tr("Resume"));
    if (offers(g, "clear")) out << qMakePair(QStringLiteral("clear"), CommandHostDialog::tr("Clear goal"));
    out << qMakePair(QStringLiteral("subgoal-add"), CommandHostDialog::tr("Add subgoal"));
    if (s.isEmpty() || CommandUi::hintOffers(s, QStringLiteral("remove")) || CommandUi::hintOffers(s, QStringLiteral("rm")))
        out << qMakePair(QStringLiteral("subgoal-remove"), CommandHostDialog::tr("Remove selected"));
    if (offers(s, "clear")) out << qMakePair(QStringLiteral("subgoal-clear"), CommandHostDialog::tr("Clear subgoals"));
    return out;
}

LivePanelHost::Kind GoalHost::kindOf(const QString &action) const {
    if (action == QLatin1String("pause") || action == QLatin1String("resume")
        || action == QLatin1String("clear") || action == QLatin1String("subgoal-clear"))
        return Kind::Always;
    if (action == QLatin1String("subgoal-remove")) return Kind::NeedsSelection;
    if (action == QLatin1String("set") || action == QLatin1String("draft")
        || action == QLatin1String("subgoal-add"))
        return Kind::NeedsText;
    return Kind::Never;
}

QString GoalHost::placeholder(const QString &action) const {
    if (action == QLatin1String("subgoal-add")) return CommandHostDialog::tr("Subgoal text");
    return CommandHostDialog::tr("Goal text");
}

void GoalHost::afterIngest(const QString &command, const QString &text) {
    Q_UNUSED(command);
    Q_UNUSED(text);
}

QStringList GoalHost::applyLines() const {
    const QString a = liveAction();
    const QString text = textArgument();
    const QString selected = selectedValue();
    const QString g = goalHint();
    const QString s = subgoalHint();
    if (a == QLatin1String("set") && !text.isEmpty()) {
        // Hermes 0.23 takes everything after /goal as the goal ("set" would be
        // part of it); "--" keeps a goal that starts with a verb ("pause the
        // deploy") from being read as one. An older/newer "set" verb wins.
        if (CommandUi::hintOffers(g, QStringLiteral("set"))) return {QStringLiteral("/goal set ") + text};
        if (g.isEmpty() || CommandUi::hintOffers(g, QStringLiteral("--"))) return {QStringLiteral("/goal -- ") + text};
        return {QStringLiteral("/goal ") + text};
    }
    if (a == QLatin1String("draft") && !text.isEmpty()) return {QStringLiteral("/goal draft ") + text};
    if (a == QLatin1String("pause")) return {QStringLiteral("/goal pause")};
    if (a == QLatin1String("resume")) return {QStringLiteral("/goal resume")};
    if (a == QLatin1String("clear")) return {QStringLiteral("/goal clear")};
    if (a == QLatin1String("subgoal-add") && !text.isEmpty()) {
        if (CommandUi::hintOffers(s, QStringLiteral("add"))) return {QStringLiteral("/subgoal add ") + text};
        return {QStringLiteral("/subgoal ") + text};
    }
    if (a == QLatin1String("subgoal-remove") && !selected.isEmpty())
        return {QStringLiteral("/subgoal %1 %2").arg(CommandUi::hintVerb(s, {QStringLiteral("remove"), QStringLiteral("rm")}), selected)};
    if (a == QLatin1String("subgoal-clear")) return {QStringLiteral("/subgoal clear")};
    return {};
}

CommandApplyRequest GoalHost::request() const {
    CommandApplyRequest req = LivePanelHost::request();
    const QString a = liveAction();
    if (a == QLatin1String("set") || a == QLatin1String("draft")) {
        // Setting or drafting a goal starts Hermes working on it: that turn
        // belongs in the conversation, not in a hidden command.
        req.method = CommandApply::SendPrompt;
        req.quietLine = line();
        req.keepOpen = false;
        req.reseedAfter = false;
    }
    return req;
}

QList<QPair<QString, QString>> HeartbeatHost::actions() const {
    return {
        {QStringLiteral("set"), CommandHostDialog::tr("Set")},
        {QStringLiteral("pause"), CommandHostDialog::tr("Pause")},
        {QStringLiteral("resume"), CommandHostDialog::tr("Resume")},
        {QStringLiteral("clear"), CommandHostDialog::tr("Clear")},
    };
}

QList<CommandConfigChange> HeartbeatHost::pendingChanges() const {
    const QString a = liveAction();
    const QString now = statusText();
    QString next;
    if (a == QLatin1String("set")) next = CommandHostDialog::tr("every %1: %2").arg(intervalText(), textArgument());
    else if (a == QLatin1String("pause")) next = CommandHostDialog::tr("paused");
    else if (a == QLatin1String("resume")) next = CommandHostDialog::tr("running");
    else if (a == QLatin1String("clear")) next = CommandHostDialog::tr("no heartbeat");
    else return {};
    return {{CommandHostDialog::tr("Heartbeat (this session)"), now, next, false}};
}

bool HeartbeatHost::dirty() const {
    // Hermes needs both the interval and the prompt.
    if (liveAction() == QLatin1String("set")) return !intervalText().isEmpty() && !textArgument().isEmpty();
    return LivePanelHost::dirty();
}

LivePanelHost::Kind HeartbeatHost::kindOf(const QString &action) const {
    if (action == QLatin1String("set")) return Kind::NeedsIntervalOrText;
    if (action == QLatin1String("pause") || action == QLatin1String("resume")
        || action == QLatin1String("clear"))
        return Kind::Always;
    return Kind::Never;
}

QString HeartbeatHost::placeholder(const QString &action) const {
    Q_UNUSED(action);
    return CommandHostDialog::tr("Heartbeat prompt");
}

QStringList HeartbeatHost::applyLines() const {
    const QString a = liveAction();
    if (a == QLatin1String("set")) {
        if (intervalText().isEmpty() || textArgument().isEmpty()) return {};
        const QString verb = CommandUi::hintVerb(CommandUi::liveHint(QStringLiteral("heartbeat"), command().argsHint),
                                                 {QStringLiteral("every"), QStringLiteral("set")});
        return {QStringLiteral("/heartbeat %1 %2 %3").arg(verb, intervalText(), textArgument())};
    }
    if (a == QLatin1String("pause")) return {QStringLiteral("/heartbeat pause")};
    if (a == QLatin1String("resume")) return {QStringLiteral("/heartbeat resume")};
    if (a == QLatin1String("clear")) return {QStringLiteral("/heartbeat clear")};
    return {};
}

QList<QPair<QString, QString>> LoopHost::actions() const {
    return {
        {QStringLiteral("set"), CommandHostDialog::tr("Set")},
        {QStringLiteral("stop"), CommandHostDialog::tr("Stop")},
    };
}

LivePanelHost::Kind LoopHost::kindOf(const QString &action) const {
    if (action == QLatin1String("set")) return Kind::NeedsIntervalOrText;
    if (action == QLatin1String("stop")) return Kind::Always;
    return Kind::Never;
}

QString LoopHost::placeholder(const QString &action) const {
    Q_UNUSED(action);
    return CommandHostDialog::tr("Loop instruction");
}

QStringList LoopHost::applyLines() const {
    const QString a = liveAction();
    if (a == QLatin1String("set")) {
        QString line = QStringLiteral("/loop");
        if (!intervalText().isEmpty()) line += QLatin1Char(' ') + intervalText();
        if (!textArgument().isEmpty()) line += QLatin1Char(' ') + textArgument();
        return {line};
    }
    if (a == QLatin1String("stop")) return {QStringLiteral("/loop stop")};
    return {};
}

// Hermes's ACP adapter treats everything after /queue as a prompt to submit
// (its advertised hint is "prompt to run next"), so "/queue list" would start
// a model turn. The queue shown here is Consiglio's own: prompts wait in the
// client and go out, visibly, one after another as each turn finishes.
QList<QPair<QString, QString>> QueueHost::actions() const {
    return {
        {QStringLiteral("edit"), CommandHostDialog::tr("Edit list")},
        {QStringLiteral("clear"), CommandHostDialog::tr("Clear queue")},
    };
}

CommandApplyRequest QueueHost::request() const {
    CommandApplyRequest req;
    req.method = CommandApply::ClientQueue;
    if (liveAction() != QLatin1String("clear"))
        for (const auto &it : m_items) req.quietLines << it.name;
    req.keepOpen = false;
    req.reseedAfter = false;
    return req;
}

LivePanelHost::Kind QueueHost::kindOf(const QString &action) const {
    if (action == QLatin1String("clear")) return m_original.isEmpty() && m_items.isEmpty() ? Kind::Never : Kind::Always;
    return Kind::ListEdit;
}

QString QueueHost::placeholder(const QString &action) const {
    Q_UNUSED(action);
    return CommandHostDialog::tr("New queued prompt");
}

QStringList QueueHost::applyLines() const {
    // Nothing goes to Hermes as a command: the queued prompts themselves are
    // sent as ordinary turns. Exposed for the Command console preview.
    if (liveAction() == QLatin1String("clear")) return {};
    QStringList lines;
    for (const auto &it : m_items) lines << it.name;
    return m_items == m_original ? QStringList() : lines;
}

QList<QPair<QString, QString>> AgentsHost::actions() const {
    return {{QStringLiteral("refresh"), CommandHostDialog::tr("View only")}};
}

LivePanelHost::Kind AgentsHost::kindOf(const QString &action) const {
    Q_UNUSED(action);
    return Kind::Never;
}

QList<QPair<QString, QString>> MemoryHost::actions() const {
    return {
        {QStringLiteral("approve"), CommandHostDialog::tr("Approve selected")},
        {QStringLiteral("reject"), CommandHostDialog::tr("Reject selected")},
        {QStringLiteral("gate-on"), CommandHostDialog::tr("Require write approval")},
        {QStringLiteral("gate-off"), CommandHostDialog::tr("Auto-apply writes")},
    };
}

LivePanelHost::Kind MemoryHost::kindOf(const QString &action) const {
    if (action == QLatin1String("approve") || action == QLatin1String("reject"))
        return Kind::NeedsSelection;
    if (action == QLatin1String("gate-on") || action == QLatin1String("gate-off"))
        return Kind::Always;
    return Kind::Never;
}

QStringList MemoryHost::applyLines() const {
    const QString a = liveAction();
    const QString selected = selectedValue();
    if (a == QLatin1String("approve") && !selected.isEmpty())
        return {QStringLiteral("/memory approve ") + selected};
    if (a == QLatin1String("reject") && !selected.isEmpty())
        return {QStringLiteral("/memory reject ") + selected};
    if (a == QLatin1String("gate-on")) return {QStringLiteral("/memory write-approval on")};
    if (a == QLatin1String("gate-off")) return {QStringLiteral("/memory write-approval off")};
    return {};
}

QList<QPair<QString, QString>> SkillsHost::actions() const {
    return {
        {QStringLiteral("search"), CommandHostDialog::tr("Search")},
        {QStringLiteral("inspect"), CommandHostDialog::tr("Inspect selected")},
        {QStringLiteral("install"), CommandHostDialog::tr("Install…")},
        {QStringLiteral("approve"), CommandHostDialog::tr("Approve selected")},
        {QStringLiteral("reject"), CommandHostDialog::tr("Reject selected")},
        {QStringLiteral("gate-on"), CommandHostDialog::tr("Require write approval")},
        {QStringLiteral("gate-off"), CommandHostDialog::tr("Auto-apply skill writes")},
    };
}

LivePanelHost::Kind SkillsHost::kindOf(const QString &action) const {
    if (action == QLatin1String("search") || action == QLatin1String("install"))
        return action == QLatin1String("search") ? Kind::Report : Kind::NeedsText;
    if (action == QLatin1String("inspect") || action == QLatin1String("approve")
        || action == QLatin1String("reject"))
        return action == QLatin1String("inspect") ? Kind::Report : Kind::NeedsSelection;
    if (action == QLatin1String("gate-on") || action == QLatin1String("gate-off"))
        return Kind::Always;
    return Kind::Never;
}

QString SkillsHost::placeholder(const QString &action) const {
    if (action == QLatin1String("search")) return CommandHostDialog::tr("Skill search");
    if (action == QLatin1String("install")) return CommandHostDialog::tr("Skill name or source to install");
    return CommandHostDialog::tr("Text");
}

QStringList SkillsHost::applyLines() const {
    const QString a = liveAction();
    const QString text = textArgument();
    const QString selected = selectedValue();
    if (a == QLatin1String("approve") && !selected.isEmpty())
        return {QStringLiteral("/skills approve ") + selected};
    if (a == QLatin1String("reject") && !selected.isEmpty())
        return {QStringLiteral("/skills reject ") + selected};
    if (a == QLatin1String("gate-on")) return {QStringLiteral("/skills write-approval on")};
    if (a == QLatin1String("gate-off")) return {QStringLiteral("/skills write-approval off")};
    if (a == QLatin1String("search")) return {QStringLiteral("/skills search ") + text};
    if (a == QLatin1String("inspect") && !selected.isEmpty())
        return {QStringLiteral("/skills inspect ") + selected};
    if (a == QLatin1String("install") && !text.isEmpty())
        return {QStringLiteral("/skills install ") + text};
    return {};
}

CommandApplyRequest SkillsHost::request() const {
    // Hermes 0.23/1.0 refuse /skills search|inspect|install over ACP ("not
    // available on the shared gateway yet"). The skills hub is served by the
    // hermes CLI instead.
    CommandApplyRequest req = LivePanelHost::request();
    const QString a = liveAction();
    const QString text = textArgument().trimmed();
    const QString selected = selectedValue().trimmed();
    const QString S = QStringLiteral("skills");
    if (a == QLatin1String("search")) {
        req.cliKind = QStringLiteral("skills-search");
        req.cliArgs = text.isEmpty()
            ? QStringList{S, QStringLiteral("browse")}
            : QStringList{S, QStringLiteral("search"), text, QStringLiteral("--json"),
                          QStringLiteral("--limit"), QStringLiteral("25")};
    } else if (a == QLatin1String("inspect") && !selected.isEmpty()) {
        req.cliKind = QStringLiteral("skills-inspect");
        req.cliArgs = QStringList{S, QStringLiteral("inspect"), selected};
    } else if (a == QLatin1String("install")) {
        const QString id = !text.isEmpty() ? text : selected;
        if (id.isEmpty()) return req;
        req.cliKind = QStringLiteral("skills-install");
        req.cliArgs = QStringList{S, QStringLiteral("install"), id, QStringLiteral("--yes")};
    } else {
        return req;
    }
    req.method = CommandApply::HermesCli;
    req.keepOpen = true;
    req.reseedAfter = false;
    return req;
}

void SkillsHost::showCliOutput(const QString &text, const QString &status) {
    if (m_body) {
        m_body->setPlainText(text);
        m_body->setVisible(true);
    }
    if (!status.isEmpty()) setStatusText(status);
}

void SkillsHost::showSearchResults(const QList<CommandPickerItem> &results, const QString &status) {
    setLiveItems(results, true);
    if (m_body) m_body->clear();
    setStatusText(status);
}

QList<QPair<QString, QString>> RollbackHost::actions() const {
    return {
        {QStringLiteral("restore"), CommandHostDialog::tr("Restore selected")},
        {QStringLiteral("diff-item"), CommandHostDialog::tr("Diff selected")},
    };
}

LivePanelHost::Kind RollbackHost::kindOf(const QString &action) const {
    if (action == QLatin1String("restore") || action == QLatin1String("diff-item"))
        return action == QLatin1String("diff-item") ? Kind::Report : Kind::NeedsSelection;
    return Kind::Never;
}

bool RollbackHost::keepOpenFor(const QString &action) const {
    return action != QLatin1String("restore");
}

QStringList RollbackHost::applyLines() const {
    const QString a = liveAction();
    const QString selected = selectedValue();
    if (a == QLatin1String("restore") && !selected.isEmpty()) {
        QString line = QStringLiteral("/rollback ") + selected;
        if (optionAll()) line += QStringLiteral(" --all");
        return {line};
    }
    if (a == QLatin1String("diff-item") && !selected.isEmpty())
        return {QStringLiteral("/rollback --diff ") + selected};
    return {};
}

QList<QPair<QString, QString>> SnapshotHost::actions() const {
    return {
        {QStringLiteral("create"), CommandHostDialog::tr("Create snapshot")},
        {QStringLiteral("restore"), CommandHostDialog::tr("Restore selected")},
        {QStringLiteral("prune"), CommandHostDialog::tr("Prune")},
    };
}

LivePanelHost::Kind SnapshotHost::kindOf(const QString &action) const {
    if (action == QLatin1String("create") || action == QLatin1String("prune"))
        return Kind::Always; // label on create is optional
    if (action == QLatin1String("restore")) return Kind::NeedsSelection;
    return Kind::Never;
}

QString SnapshotHost::placeholder(const QString &action) const {
    Q_UNUSED(action);
    return CommandHostDialog::tr("Optional snapshot label");
}

bool SnapshotHost::keepOpenFor(const QString &action) const {
    return action != QLatin1String("restore");
}

QStringList SnapshotHost::applyLines() const {
    const QString a = liveAction();
    if (a == QLatin1String("create")) {
        QString line = QStringLiteral("/snapshot");
        if (!textArgument().isEmpty()) line += QLatin1Char(' ') + textArgument();
        return {line};
    }
    if (a == QLatin1String("restore") && !selectedValue().isEmpty())
        return {QStringLiteral("/snapshot restore ") + selectedValue()};
    if (a == QLatin1String("prune")) return {QStringLiteral("/snapshot prune")};
    return {};
}

QList<QPair<QString, QString>> DebugHost::actions() const {
    return {
        {QStringLiteral("refresh"), CommandHostDialog::tr("View report")},
        {QStringLiteral("upload"), CommandHostDialog::tr("Upload report")},
    };
}

LivePanelHost::Kind DebugHost::kindOf(const QString &action) const {
    if (action == QLatin1String("upload")) return Kind::Always;
    return Kind::Never; // refresh is the Refresh button
}

bool DebugHost::keepOpenFor(const QString &action) const {
    return action != QLatin1String("upload");
}

QStringList DebugHost::applyLines() const {
    if (liveAction() == QLatin1String("upload")) {
        // Hermes 0.23: "/debug upload" (the word is the consent); older builds took "--upload".
        const QString verb = CommandUi::hintVerb(CommandUi::liveHint(QStringLiteral("debug"), command().argsHint),
                                                 {QStringLiteral("upload"), QStringLiteral("--upload")});
        return {QStringLiteral("/debug ") + verb};
    }
    return {};
}

QList<QPair<QString, QString>> InsightsHost::actions() const {
    return {{QStringLiteral("refresh"), CommandHostDialog::tr("Refresh report")}};
}

LivePanelHost::Kind InsightsHost::kindOf(const QString &action) const {
    Q_UNUSED(action);
    return Kind::Report;
}

QStringList InsightsHost::applyLines() const {
    return {QStringLiteral("/insights %1").arg(insightDays())};
}

QList<QPair<QString, QString>> DiffHost::actions() const {
    return {{QStringLiteral("refresh"), CommandHostDialog::tr("Refresh diff")}};
}

LivePanelHost::Kind DiffHost::kindOf(const QString &action) const {
    Q_UNUSED(action);
    return Kind::Report;
}

QString DiffHost::placeholder(const QString &action) const {
    Q_UNUSED(action);
    return CommandHostDialog::tr("Optional path");
}

QStringList DiffHost::applyLines() const {
    QString line = QStringLiteral("/diff");
    if (!diffMode().isEmpty()) line += QLatin1Char(' ') + diffMode();
    if (optionStat()) line += QStringLiteral(" --stat");
    if (!textArgument().isEmpty()) line += QLatin1Char(' ') + textArgument();
    return {line};
}

QList<QPair<QString, QString>> CronHost::actions() const {
    return {
        {QStringLiteral("add"), CommandHostDialog::tr("Add scheduled task")},
        {QStringLiteral("pause"), CommandHostDialog::tr("Pause selected")},
        {QStringLiteral("resume"), CommandHostDialog::tr("Resume selected")},
        {QStringLiteral("run"), CommandHostDialog::tr("Run selected now")},
        {QStringLiteral("remove"), CommandHostDialog::tr("Remove selected")},
    };
}

LivePanelHost::Kind CronHost::kindOf(const QString &action) const {
    if (action == QLatin1String("add")) return Kind::NeedsIntervalOrText;
    return Kind::NeedsSelection;
}

QString CronHost::placeholder(const QString &action) const {
    if (action == QLatin1String("add"))
        return CommandHostDialog::tr("What the task should do");
    return LivePanelHost::placeholder(action);
}

bool CronHost::dirty() const {
    if (liveAction() == QLatin1String("add"))
        return !intervalText().isEmpty() && !textArgument().isEmpty();
    return LivePanelHost::dirty();
}

QStringList CronHost::applyLines() const {
    const QString a = liveAction();
    if (a == QLatin1String("add")) {
        if (intervalText().isEmpty() || textArgument().isEmpty()) return {};
        return {QStringLiteral("/cron add ") + quoteArg(intervalText())
                + QLatin1Char(' ') + quoteArg(textArgument())};
    }
    const QString selected = selectedValue();
    if (selected.isEmpty()) return {};
    if (a == QLatin1String("pause")) return {QStringLiteral("/cron pause ") + selected};
    if (a == QLatin1String("resume")) return {QStringLiteral("/cron resume ") + selected};
    if (a == QLatin1String("run")) return {QStringLiteral("/cron run ") + selected};
    if (a == QLatin1String("remove")) return {QStringLiteral("/cron remove ") + selected};
    return {};
}

QList<QPair<QString, QString>> SuggestionsHost::actions() const {
    return {
        {QStringLiteral("accept"), CommandHostDialog::tr("Accept selected")},
        {QStringLiteral("dismiss"), CommandHostDialog::tr("Dismiss selected")},
    };
}

LivePanelHost::Kind SuggestionsHost::kindOf(const QString &action) const {
    Q_UNUSED(action);
    return Kind::NeedsSelection;
}

QStringList SuggestionsHost::applyLines() const {
    const QString a = liveAction();
    const QString selected = selectedValue();
    if (selected.isEmpty()) return {};
    if (a == QLatin1String("accept")) return {QStringLiteral("/suggestions accept ") + selected};
    if (a == QLatin1String("dismiss")) return {QStringLiteral("/suggestions dismiss ") + selected};
    return {};
}

QList<QPair<QString, QString>> BlueprintHost::actions() const {
    return {{QStringLiteral("apply"), CommandHostDialog::tr("Create from template")}};
}

LivePanelHost::Kind BlueprintHost::kindOf(const QString &action) const {
    Q_UNUSED(action);
    return Kind::NeedsSelection;
}

QString BlueprintHost::placeholder(const QString &action) const {
    Q_UNUSED(action);
    return CommandHostDialog::tr("Optional slot=value pairs");
}

QStringList BlueprintHost::applyLines() const {
    if (liveAction() != QLatin1String("apply") || selectedValue().isEmpty()) return {};
    QString line = QStringLiteral("/blueprint ") + selectedValue();
    if (!textArgument().isEmpty()) line += QLatin1Char(' ') + textArgument();
    return {line};
}

// ─── Usage (Info + confirm reset) ─────────────────────────────────────────

void UsageHost::build(CommandHostDialog &shell) {
    m_shell = &shell;
    shell.buildInfoBody();
    m_reset = shell.addChromeButton(CommandHostDialog::tr("Reset…"));
    if (!m_reset) return;
    ui::describe(m_reset, CommandHostDialog::tr("Reset"),
                 CommandHostDialog::tr("Redeem a banked Codex usage limit (asks for confirmation)"));
    QObject::connect(m_reset, &QPushButton::clicked, &shell, [this]() {
        if (!m_reset || !this->shell()) return;
        if (m_reset->property("armed").toBool()) {
            const CommandApplyRequest req = request();
            m_reset->setProperty("armed", false);
            m_reset->setText(CommandHostDialog::tr("Reset…"));
            this->shell()->submitApply(req);
        } else {
            m_reset->setProperty("armed", true);
            m_reset->setText(CommandHostDialog::tr("Confirm reset"));
        }
    });
}

void UsageHost::seedReport(const QString &report) {
    if (!shell()) return;
    shell()->setBodyText(report.trimmed().isEmpty()
        ? CommandHostDialog::tr("Hermes has no usage report for this session yet.")
        : report.trimmed());
}

QString UsageHost::line() const {
    if (m_reset && m_reset->property("armed").toBool())
        return QStringLiteral("/usage reset --force");
    return slash();
}

CommandApplyRequest UsageHost::request() const {
    CommandApplyRequest req = CommandHost::request();
    if (m_reset && m_reset->property("armed").toBool()) {
        req.quietLine = QStringLiteral("/usage reset --force");
        req.quietLines = QStringList{req.quietLine};
        req.keepOpen = true;
        req.reseedAfter = true;
    }
    return req;
}

// ─── View-only reports ────────────────────────────────────────────────────

void ViewReportHost::build(CommandHostDialog &shell) {
    m_shell = &shell;
    shell.buildInfoBody();
}

void ViewReportHost::seedReport(const QString &report) {
    if (this->shell()) this->shell()->setBodyText(report);
}

// ─── Fixed-choice pickers ─────────────────────────────────────────────────

void ChoicePickerHost::build(CommandHostDialog &shell) {
    m_shell = &shell;
    shell.buildPickerBody();
    shell.setPickerItems(m_choices, QString());
}

void ChoicePickerHost::seedReport(const QString &report) {
    if (!this->shell()) return;
    QStringList known;
    for (const auto &it : m_choices) known << it.value;
    // currentFromReport only trusts a stated value ("mode: x", "is off"),
    // never a choice that merely appears in advice like "Change with /busy queue".
    const QString current = CommandUi::currentFromReport(report, known);
    this->shell()->setPickerItems(m_choices, current);
    if (!report.trimmed().isEmpty() && this->shell()->previewBody().isEmpty())
        this->shell()->setBodyText(report);
}

bool ChoicePickerHost::dirty() const {
    if (!this->shell()) return false;
    const QString selected = this->shell()->selectedValue();
    if (selected.isEmpty()) return false;
    const QString current = this->shell()->currentPickerValue();
    return current.isEmpty() || selected != current;
}

QString ChoicePickerHost::line() const {
    const QString value = this->shell() ? this->shell()->selectedValue() : QString();
    return value.isEmpty() ? slash() : slash() + QLatin1Char(' ') + value;
}

CommandApplyRequest ChoicePickerHost::request() const {
    CommandApplyRequest req = CommandHost::request();
    if (this->shell()) req.value = this->shell()->selectedValue();
    return req;
}

// ─── Billing ──────────────────────────────────────────────────────────────

void BillingHost::build(CommandHostDialog &shell) {
    m_shell = &shell;
    shell.buildInfoBody();
    m_open = shell.addChromeButton(CommandHostDialog::tr("Open portal"));
    if (m_open) {
        ui::describe(m_open, CommandHostDialog::tr("Open portal"),
                     CommandHostDialog::tr("Open the billing or subscription page in your browser"));
        m_open->setEnabled(false);
        QObject::connect(m_open, &QPushButton::clicked, &shell, [this]() {
            if (!m_portalUrl.isEmpty())
                QDesktopServices::openUrl(QUrl(m_portalUrl));
        });
    }
}

void BillingHost::setPortal(const QString &report) {
    m_portalUrl.clear();
    const QRegularExpression url(QStringLiteral("https?://[^\\s\\)>\"']+"),
                                 QRegularExpression::CaseInsensitiveOption);
    // Only a real billing/portal page counts: a refusal's parity-table link
    // (or any docs page) must not turn into an "Open portal" button.
    if (CommandUi::refusalOf(report, true).isEmpty()) {
        auto it = url.globalMatch(report);
        while (it.hasNext()) {
            const QString u = it.next().captured(0);
            if (!CommandUi::isDocsUrl(u)) { m_portalUrl = u; break; }
        }
    }
    if (m_open) m_open->setEnabled(!m_portalUrl.isEmpty());
}

void BillingHost::seedReport(const QString &report) {
    if (this->shell()) this->shell()->setBodyText(report);
    setPortal(report);
}

// ─── Init ─────────────────────────────────────────────────────────────────

void InitHost::build(CommandHostDialog &shell) {
    m_shell = &shell;
    shell.buildTextPromptBody();
    shell.buildInfoBody();
    if (auto *body = shell.findChild<QPlainTextEdit *>(QStringLiteral("commandInfoBodyText"))) {
        body->setMinimumHeight(Theme::instance().px(100));
        body->setPlaceholderText(CommandHostDialog::tr(
            "The report from /init will appear here after you Save."));
        body->clear();
    }
}

void InitHost::seedReport(const QString &report) {
    if (this->shell() && !report.trimmed().isEmpty())
        this->shell()->setBodyText(report);
}

QString InitHost::line() const {
    const QString notes = this->shell() ? this->shell()->textArgument() : QString();
    return notes.isEmpty() ? slash() : slash() + QLatin1Char(' ') + notes;
}

CommandApplyRequest InitHost::request() const {
    CommandApplyRequest req = CommandHost::request();
    req.quietLine = line();
    req.quietLines = QStringList{line()};
    req.keepOpen = true;
    req.reseedAfter = false;
    return req;
}

// ─── Resume ───────────────────────────────────────────────────────────────

void ResumeHost::build(CommandHostDialog &shell) {
    m_shell = &shell;
    shell.buildPickerBody();
    shell.buildTextPromptBody();
}

void ResumeHost::setSessions(const QList<AcpClient::SessionInfo> &sessions) {
    if (!this->shell()) return;
    m_cwdById.clear();
    QList<CommandPickerItem> items;
    for (const auto &s : sessions) {
        if (s.id.isEmpty()) continue;
        m_cwdById.insert(s.id, s.cwd);
        const QString title = s.title.isEmpty() ? s.id.left(8) : s.title;
        QString desc = s.cwd;
        if (!s.updatedAt.isEmpty())
            desc = desc.isEmpty() ? s.updatedAt : desc + QStringLiteral(" · ") + s.updatedAt;
        items.push_back({s.id, title, desc, s.cwd});
    }
    this->shell()->setPickerItems(items, QString());
    this->shell()->setBusy(false);
    this->shell()->refreshSaveEnabled();
}

bool ResumeHost::dirty() const {
    if (!this->shell()) return false;
    return !this->shell()->selectedValue().isEmpty() || !this->shell()->textArgument().isEmpty();
}

QString ResumeHost::line() const {
    if (!this->shell()) return slash();
    const QString typed = this->shell()->textArgument();
    if (!typed.isEmpty()) return slash() + QLatin1Char(' ') + typed;
    const QString id = this->shell()->selectedValue();
    return id.isEmpty() ? slash() : slash() + QLatin1Char(' ') + id;
}

CommandApplyRequest ResumeHost::request() const {
    CommandApplyRequest req = CommandHost::request();
    if (!this->shell()) return req;
    const QString typed = this->shell()->textArgument();
    const QString id = this->shell()->selectedValue();
    if (typed.isEmpty() && !id.isEmpty()) {
        req.method = CommandApply::ResumeSession;
        req.value = id;
        req.sessionCwd = m_cwdById.value(id);
        req.quietLine = line();
    } else {
        req.method = CommandApply::QuietCommand;
        req.quietLine = line();
        req.quietLines = QStringList{req.quietLine};
        req.value = typed;
    }
    return req;
}
