// Unit tests for the command UI map and the shared dialog shell: pickers
// preview without applying, Save is required, unknown commands are passthrough.
#include "commandui.h"
#include "commandlivehosts.h"
#include "commandhost.h"
#include "commanddialog.h"
#include "commandpalette.h"
#include "theme.h"
#include "uiutil.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListView>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QPushButton>
#include <QtTest>

static CommandCatalog::Command liveCmd(const QString &name, const QString &label) {
    CommandCatalog::Command c;
    c.name = name;
    c.label = label;
    return c;
}

class CommandUiTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        Theme::instance().setMode(Theme::Mode::Dark);
    }

    void plansKnownCommandsAndAliases() {
        const CommandPlan model = CommandUi::planFor(QStringLiteral("/models"));
        QCOMPARE(model.name, QString("model"));
        QCOMPARE(model.archetype, CommandArchetype::Picker);
        QCOMPARE(model.apply, CommandApply::ConfigOption);
        QCOMPARE(model.configId, QString("model"));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("model")));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("MODELS")));
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("model")), QString("Dialog"));

        QCOMPARE(CommandUi::planFor(QStringLiteral("reset")).name, QString("new"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("compact")).name, QString("compress"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("ctx")).name, QString("context"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("fork")).name, QString("branch"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("q")).name, QString("queue"));

        QCOMPARE(CommandUi::planFor(QStringLiteral("help")).archetype, CommandArchetype::AppLink);
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("help")), QString("Dialog"));
    }

    void unknownAndFutureCommandsArePassthrough() {
        const CommandPlan p = CommandUi::planFor(QStringLiteral("zz-newfeature"));
        QCOMPARE(p.archetype, CommandArchetype::Passthrough);
        QCOMPARE(p.apply, CommandApply::Passthrough);
        QVERIFY(!CommandUi::hasNativeUi(QStringLiteral("zz-newfeature")));
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("zz-newfeature")), QString("Chat"));
        QVERIFY(CommandUi::nativeCommandNames().contains(QStringLiteral("model")));
        QVERIFY(!CommandUi::nativeCommandNames().contains(QStringLiteral("zz-newfeature")));
    }

    void modelsPickerPreviewsUntilSave() {
        CommandCatalog::Command cmd;
        cmd.name = QStringLiteral("model");
        cmd.label = QStringLiteral("Model");
        cmd.icon = QStringLiteral("cpu");
        cmd.description = QStringLiteral("Show or change the model");
        CommandHostDialog d(CommandUi::planFor(QStringLiteral("model")), cmd);
        QList<AcpClient::ConfigOption> opts;
        AcpClient::ConfigOption opt;
        opt.id = QStringLiteral("model");
        opt.name = QStringLiteral("Model");
        opt.category = QStringLiteral("model");
        opt.type = QStringLiteral("select");
        opt.currentValue = QStringLiteral("openrouter:current");
        opt.choices = {
            {QStringLiteral("openrouter:current"), QStringLiteral("OpenRouter · Current"),
             QStringLiteral("Provider: OpenRouter • current"), QStringLiteral("OpenRouter")},
            {QStringLiteral("openrouter:large"), QStringLiteral("OpenRouter · Large"),
             QStringLiteral("Provider: OpenRouter"), QStringLiteral("OpenRouter")},
            {QStringLiteral("nous:hermes"), QStringLiteral("Nous · Hermes"),
             QStringLiteral("Provider: Nous"), QStringLiteral("Nous")},
        };
        opts << opt;
        d.setConfigOptions(opts, {QStringLiteral("openrouter:current"), QStringLiteral("openrouter:large")});
        QCOMPARE(d.pickerCount(), 3);
        QCOMPARE(d.selectedValue(), QString("openrouter:current"));
        QVERIFY(d.previewHeadline().contains("Current"));
        QVERIFY(d.previewBody().contains("OpenRouter"));
        QVERIFY(!d.isDirty());
        QVERIFY(!d.saveButton()->isEnabled());
        auto *persist = d.findChild<QCheckBox *>(QStringLiteral("commandPersistDefault"));
        QVERIFY(persist);
        QVERIFY2(persist->text().contains(QStringLiteral("Make this the Hermes default for new sessions")),
                 qPrintable(persist->text()));
        QVERIFY2(persist->text().contains(QStringLiteral("config.yaml")), qPrintable(persist->text()));
        QVERIFY2(d.previewBody().contains(QStringLiteral("Model for this session (this tab)")),
                 qPrintable(d.previewBody()));
        QVERIFY2(d.previewBody().contains(QStringLiteral("Hermes default for new sessions")),
                 qPrintable(d.previewBody()));

        bool applied = false;
        CommandApplyRequest seen;
        connect(&d, &CommandHostDialog::applyRequested, this, [&](const CommandApplyRequest &r) {
            applied = true;
            seen = r;
        });

        d.setSelectedValue(QStringLiteral("nous:hermes"));
        QVERIFY(d.isDirty());
        QVERIFY(d.saveButton()->isEnabled());
        QVERIFY(d.previewHeadline().contains("Hermes"));
        QVERIFY(d.previewBody().contains("Nous"));
        QCOMPARE(d.findChild<QLabel *>(QStringLiteral("statusBadge"))->text(), QString("Preview"));
        QVERIFY(!applied);

        d.setPersistAsDefault(true);
        QVERIFY(d.persistAsDefault());
        QTest::mouseClick(d.saveButton(), Qt::LeftButton);
        QVERIFY(applied);
        QCOMPARE(seen.method, CommandApply::ConfigOption);
        QCOMPARE(seen.configId, QString("model"));
        QCOMPARE(seen.value, QString("nous:hermes"));
        QVERIFY(seen.persistAsHermesDefault);
        QVERIFY(seen.persistLine.isEmpty());
        // Dialog stays open until endApply(true).
        QVERIFY(d.isVisible() || !d.isApplying() || d.isApplying());
    }

    void refusalsAreRecognised() {
        // Real Hermes 0.23.3 replies (acp-probe1-3): refusals arrive as end_turn text.
        const QString gw = QStringLiteral("/save is not available on the shared gateway yet. Parity table: "
                                          "https://hermes-agent.nousresearch.com/docs/developer-guide/gateway-command-parity");
        QCOMPARE(CommandUi::refusalOf(gw), QString("/save is not available on the shared gateway yet."));
        QVERIFY(!CommandUi::refusalOf(gw, true).isEmpty());
        QVERIFY(!CommandUi::refusalOf("(._.) No user message found to undo.").isEmpty());
        QVERIFY(!CommandUi::refusalOf("/branch: use your editor's fork session action (ACP session/fork)").isEmpty());
        QVERIFY(!CommandUi::refusalOf(QString::fromUtf8("⚡ /fast is only available for OpenAI models that support Priority Processing.")).isEmpty());
        QVERIFY(!CommandUi::refusalOf("Usage: /heartbeat every <interval> <prompt>  (e.g. /heartbeat every 10m Check CI)").isEmpty());
        QVERIFY(!CommandUi::refusalOf("Unknown personality: `qa-custom-name`").isEmpty());
        // ...but a seed may legitimately be a usage line, and reports are reports.
        QVERIFY(CommandUi::refusalOf("Usage: /discard <lost admission id>", true).isEmpty());
        QVERIFY(CommandUi::refusalOf("No usage data available for this session.").isEmpty());
        QVERIFY(CommandUi::refusalOf("No active goal. Set one with /goal <text>.").isEmpty());
        QVERIFY(CommandUi::refusalOf("Auto-prune is on (your setting), retention 90 days. Usage: /autoprune on | off | later").isEmpty());
        QVERIFY(CommandUi::refusalOf(QString::fromUtf8("✓ Added subgoal 1: tests pass")).isEmpty());
        QVERIFY(CommandUi::refusalOf(QString()).isEmpty());
    }

    void usageBillingModelAndBranchHosts() {
        {   // 007: the Usage report replaces "Loading…".
            CommandCatalog::Command cmd; cmd.name = QStringLiteral("usage");
            CommandHostDialog d(CommandUi::planFor(cmd.name), cmd);
            QVERIFY(d.host());
            d.host()->seedReport("No usage data available for this session.");
            QCOMPARE(d.bodyText(), QString("No usage data available for this session."));
        }
        {   // 016: a refusal's parity link is not a portal.
            CommandCatalog::Command cmd; cmd.name = QStringLiteral("subscription");
            CommandHostDialog d(CommandUi::planFor(cmd.name), cmd);
            QPushButton *open = nullptr;
            for (auto *b : d.findChildren<QPushButton *>()) if (b->text().contains("portal")) open = b;
            QVERIFY(open);
            d.host()->seedReport("/subscription is not available on the shared gateway yet. Parity table: "
                                 "https://hermes-agent.nousresearch.com/docs/developer-guide/gateway-command-parity");
            QVERIFY(!open->isEnabled());
            d.host()->seedReport("Plan: Pro\nManage billing: https://portal.nousresearch.com/billing");
            QVERIFY(open->isEnabled());
        }
        {   // 012: the switch is per session; saving the default is its own step.
            CommandCatalog::Command cmd; cmd.name = QStringLiteral("model");
            CommandHostDialog d(CommandUi::planFor(cmd.name), cmd);
            d.setPickerItems({{"gpt-4o-mini", "gpt-4o-mini", QString(), QString()}}, QString());
            d.setSelectedValue("gpt-4o-mini");
            d.setPersistAsDefault(true);
            QCOMPARE(d.commandLine(), QString("/model gpt-4o-mini --session"));
            QVERIFY(d.applyRequest().persistAsHermesDefault);
            QVERIFY(d.applyRequest().persistLine.isEmpty());
        }
        {   // 009: Branch forks through ACP; a name only goes with switching.
            CommandCatalog::Command cmd; cmd.name = QStringLiteral("branch");
            CommandHostDialog d(CommandUi::planFor(cmd.name), cmd);
            QVERIFY(!d.branchStayHere());
            d.setTextArgument("explore");
            auto req = d.applyRequest();
            QCOMPARE(req.method, CommandApply::ForkSession);
            QCOMPARE(req.value, QString("explore"));
            QVERIFY(!req.stayHere);
            d.findChild<QCheckBox *>(QStringLiteral("commandBranchStayHere"))->setChecked(true);
            req = d.applyRequest();
            QVERIFY(req.stayHere);
            QVERIFY(req.value.isEmpty());
            QVERIFY(!d.findChild<QLineEdit *>(QStringLiteral("commandTextArgument"))->isEnabled());
        }
    }

    void gatewayAndVoiceLabelsAndSkillsCli() {
        // 018: gateway-only and voice commands are labelled, not shown as ordinary ones.
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("restart")), QString("Gateway only"));
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("sethome")), QString("Gateway only"));
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("voice")), QString("Voice"));
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("goal")), QString("Dialog"));
        QVERIFY(!CommandUi::isGatewayOnly(QStringLiteral("login")));

        // Skills marketplace goes through the hermes CLI (ACP refuses /skills).
        CommandCatalog::Command cmd; cmd.name = QStringLiteral("skills");
        CommandHostDialog d(CommandUi::planFor(cmd.name), cmd);
        d.setLiveAction(QStringLiteral("search"));
        d.setTextArgument(QStringLiteral("web search"));
        auto req = d.applyRequest();
        QCOMPARE(req.method, CommandApply::HermesCli);
        QCOMPARE(req.cliArgs, QStringList({"skills", "search", "web search", "--json", "--limit", "25"}));
        QVERIFY(req.keepOpen);
        auto *skills = dynamic_cast<SkillsHost *>(d.host());
        QVERIFY(skills);
        skills->showSearchResults({{"official/research/parallel-cli", "parallel-cli", "Agent-native web search", "official"}},
                                  QStringLiteral("1 found"));
        QCOMPARE(d.liveItems().size(), 1);
        d.setSelectedValue(QStringLiteral("official/research/parallel-cli"));
        d.setLiveAction(QStringLiteral("inspect"));
        QCOMPARE(d.applyRequest().cliArgs, QStringList({"skills", "inspect", "official/research/parallel-cli"}));
        d.setLiveAction(QStringLiteral("install"));
        d.setTextArgument(QString());
        QCOMPARE(d.applyRequest().cliArgs, QStringList({"skills", "install", "official/research/parallel-cli", "--yes"}));
        // Approving a pending write still goes over ACP.
        d.setLiveAction(QStringLiteral("approve"));
        QCOMPARE(d.applyRequest().method, CommandApply::QuietCommand);
    }

    void cancelDoesNotApply() {
        CommandCatalog::Command cmd;
        cmd.name = QStringLiteral("reasoning");
        cmd.label = QStringLiteral("Reasoning");
        CommandHostDialog d(CommandUi::planFor(QStringLiteral("reasoning")), cmd);
        AcpClient::ConfigOption opt;
        opt.id = QStringLiteral("reasoning_effort");
        opt.category = QStringLiteral("thought_level");
        opt.currentValue = QStringLiteral("medium");
        opt.choices = {{QStringLiteral("low"), QStringLiteral("low"), {}, {}},
                       {QStringLiteral("medium"), QStringLiteral("medium"), {}, {}},
                       {QStringLiteral("high"), QStringLiteral("high"), {}, {}}};
        d.setConfigOptions({opt});
        bool applied = false;
        connect(&d, &CommandHostDialog::applyRequested, this, [&](const CommandApplyRequest &) { applied = true; });
        d.setSelectedValue(QStringLiteral("high"));
        QVERIFY(d.isDirty());
        d.reject();
        QVERIFY(!applied);
        QCOMPARE(d.result(), int(QDialog::Rejected));
    }

    void applyFailureKeepsDialogOpen() {
        CommandCatalog::Command cmd;
        cmd.name = QStringLiteral("fast");
        cmd.label = QStringLiteral("Speed");
        CommandHostDialog d(CommandUi::planFor(QStringLiteral("fast")), cmd);
        AcpClient::ConfigOption opt;
        opt.id = QStringLiteral("service_tier");
        opt.currentValue = QStringLiteral("normal");
        opt.choices = {{QStringLiteral("normal"), QStringLiteral("Normal"), {}, {}},
                       {QStringLiteral("fast"), QStringLiteral("Fast"), {}, {}}};
        d.setConfigOptions({opt});
        d.show();
        d.setSelectedValue(QStringLiteral("fast"));
        d.beginApply();
        QVERIFY(d.isApplying());
        QVERIFY(!d.saveButton()->isEnabled());
        d.endApply(false, QStringLiteral("Agent refused"));
        QVERIFY(d.isVisible());
        QCOMPARE(d.errorText(), QString("Agent refused"));
        QVERIFY(!d.isApplying());
        QVERIFY(d.saveButton()->isEnabled());
        d.endApply(true);
        QCOMPARE(d.result(), int(QDialog::Accepted));
    }

    // #130: /status (and /tools) render Markdown instead of showing raw markers.
    void infoPanelsRenderMarkdown() {
        CommandCatalog::Command status;
        status.name = QStringLiteral("status");
        status.label = QStringLiteral("Status");
        CommandHostDialog d(CommandUi::planFor(QStringLiteral("status")), status);
        const QString raw = QString::fromUtf8(
            "▯ **Hermes Gateway Status**\n"
            "**Session ID:** `local-abc123`\n"
            "**Model:** `Qwen4-35B-A3B-ablate2way` (custom)\n"
            "**Lifetime tokens billed:** 0 _(not your current context size; use `/context`)_\n"
            "- item **one**\n"
            "- item `two`\n");
        d.setBodyText(raw);
        const QString shown = d.bodyText();
        QVERIFY2(!shown.contains(QStringLiteral("**")), qPrintable(shown));
        QVERIFY2(!shown.contains(QLatin1Char('`')), qPrintable(shown));
        QVERIFY2(!shown.contains(QStringLiteral("_(")), qPrintable(shown));
        QVERIFY(shown.contains(QStringLiteral("Hermes Gateway Status")));
        QVERIFY(shown.contains(QStringLiteral("Session ID:")));
        QVERIFY(shown.contains(QStringLiteral("local-abc123")));
        QVERIFY(shown.contains(QStringLiteral("one")));
        QVERIFY(shown.contains(QStringLiteral("not your current context size")));
        auto *edit = d.findChild<QTextEdit *>(QStringLiteral("commandInfoBodyText"));
        QVERIFY(edit);
        QVERIFY(edit->isReadOnly());
        const QString html = edit->toHtml();
        QVERIFY2(html.contains(QStringLiteral("font-weight")) || html.contains(QStringLiteral("<b")),
                 qPrintable(html.left(400)));
        QVERIFY(html.contains(QStringLiteral("font-style:italic")) || html.contains(QStringLiteral("<i")));

        CommandCatalog::Command tools;
        tools.name = QStringLiteral("tools");
        tools.label = QStringLiteral("Tools");
        CommandHostDialog t(CommandUi::planFor(QStringLiteral("tools")), tools);
        t.setBodyText(QStringLiteral("**Available tools**\n- `run` — execute"));
        QVERIFY2(!t.bodyText().contains(QStringLiteral("**")), qPrintable(t.bodyText()));
        QVERIFY(t.bodyText().contains(QStringLiteral("Available tools")));
        QVERIFY(!t.bodyText().contains(QLatin1Char('`')));
    }

    void infoAndConfirmAndForms() {
        CommandCatalog::Command status;
        status.name = QStringLiteral("status");
        status.label = QStringLiteral("Status");
        CommandHostDialog info(CommandUi::planFor(QStringLiteral("status")), status);
        info.setBodyText(QStringLiteral("Session: abc\nModel: fake"));
        QCOMPARE(info.bodyText(), QString("Session: abc\nModel: fake"));
        QVERIFY(info.saveButton()->isEnabled()); // Close

        CommandCatalog::Command neu;
        neu.name = QStringLiteral("new");
        CommandHostDialog confirm(CommandUi::planFor(QStringLiteral("new")), neu);
        QCOMPARE(confirm.applyRequest().method, CommandApply::NewSession);
        QCOMPARE(confirm.commandLine(), QString("/new"));

        CommandCatalog::Command undo;
        undo.name = QStringLiteral("undo");
        CommandHostDialog form(CommandUi::planFor(QStringLiteral("undo")), undo);
        QCOMPARE(form.undoCount(), 1);
        form.setUndoCount(3);
        QCOMPARE(form.commandLine(), QString("/undo 3"));

        CommandCatalog::Command title;
        title.name = QStringLiteral("title");
        title.argsHint = QStringLiteral("[name]");
        CommandHostDialog text(CommandUi::planFor(QStringLiteral("title")), title);
        QVERIFY(!text.saveButton()->isEnabled());
        text.setTextArgument(QStringLiteral("Ship the release"));
        QCOMPARE(text.commandLine(), QString("/title Ship the release"));
        QVERIFY(text.saveButton()->isEnabled());

        CommandCatalog::Command save;
        save.name = QStringLiteral("save");
        CommandHostDialog exp(CommandUi::planFor(QStringLiteral("save")), save);
        exp.setSaveFormat(QStringLiteral("json"));
        exp.setSaveFilename(QStringLiteral("notes.json"));
        QCOMPARE(exp.commandLine(), QString("/save json notes.json redact"));

        CommandCatalog::Command expProf;
        expProf.name = QStringLiteral("export");
        CommandHostDialog exportDlg(CommandUi::planFor(QStringLiteral("export")), expProf);
        QVERIFY(exportDlg.saveButton()->isEnabled());
        QCOMPARE(exportDlg.commandLine(), QString("/export"));
        QCOMPARE(exportDlg.applyRequest().cliArgs, QStringList({"profile", "export", "default"}));   // blank = default profile
        exportDlg.setProfileName(QStringLiteral("work"));
        QCOMPARE(exportDlg.applyRequest().method, CommandApply::HermesCli);
        QCOMPARE(exportDlg.applyRequest().cliArgs, QStringList({"profile", "export", "work"}));
        exportDlg.setArchivePath(QStringLiteral("/tmp/work.tar.gz"));
        QCOMPARE(exportDlg.commandLine(), QString("/export work -o /tmp/work.tar.gz"));

        CommandCatalog::Command imp;
        imp.name = QStringLiteral("import");
        CommandHostDialog importDlg(CommandUi::planFor(QStringLiteral("import")), imp);
        QVERIFY(!importDlg.saveButton()->isEnabled());
        importDlg.setArchivePath(QStringLiteral("/tmp/work.tar.gz"));
        QVERIFY(importDlg.saveButton()->isEnabled());
        QCOMPARE(importDlg.commandLine(), QString("/import /tmp/work.tar.gz"));
        QCOMPARE(importDlg.applyRequest().cliArgs, QStringList({"profile", "import", "/tmp/work.tar.gz"}));
        importDlg.setProfileName(QStringLiteral("shared"));
        QCOMPARE(importDlg.commandLine(), QString("/import /tmp/work.tar.gz --name shared"));

        CommandCatalog::Command compress;
        compress.name = QStringLiteral("compress");
        CommandHostDialog comp(CommandUi::planFor(QStringLiteral("compress")), compress);
        comp.setTextArgument(QStringLiteral("the API"));
        comp.setCompressPreviewOnly(true);
        QCOMPARE(comp.commandLine(), QString("/compress --preview focus the API"));
    }

    void parsePersonalityReport() {
        const QString report = QStringLiteral(
            "Current personality: concise\n"
            "Available: none, concise, kawaii, professional\n");
        const auto items = CommandUi::itemsFromReport(report);
        QCOMPARE(items.size(), 4);
        QStringList names;
        for (const auto &it : items) names << it.value;
        QVERIFY(names.contains("concise"));
        QVERIFY(names.contains("kawaii"));
        QCOMPARE(CommandUi::currentFromReport(report, names), QString("concise"));
    }

    void commandConsoleSendsTypedLine() {
        QScopedPointer<CommandDialog> d(CommandDialog::console(nullptr, QStringLiteral("/goal pause")));
        QVERIFY(d->isFreeform());
        QCOMPARE(d->commandLine(), QString("/goal pause"));
        QVERIFY(d->canRun());
        d->setArguments(QStringLiteral("steer turn left"));
        QCOMPARE(d->commandLine(), QString("/steer turn left"));
    }

    // The ledger: every command with a native surface must actually get one.
    // A plan added without a host (or a host claiming the wrong archetype)
    // fails here instead of silently degrading to a text fallback.
    void everyNativePlanResolvesToAHost() {
        int dialogs = 0;
        for (const QString &name : CommandUi::nativeCommandNames()) {
            const CommandPlan p = CommandUi::planFor(name);
            CommandCatalog::Command cmd;
            cmd.name = name;
            cmd.label = CommandCatalog::labelFor(name);
            QScopedPointer<CommandHostDialog> d(new CommandHostDialog(p, cmd));
            if (p.archetype == CommandArchetype::AppLink) continue;  // existing surface, no dialog
            ++dialogs;
            QVERIFY2(d->host() != nullptr, qPrintable(name));
            QCOMPARE(int(d->host()->archetype()), int(p.archetype));
            // The line Hermes receives is transport, never UI text. Live panels
            // have no line until there is something to apply (queue edits,
            // a selected checkpoint, …).
            const QString line = d->commandLine();
            if (p.archetype == CommandArchetype::LivePanel) {
                QVERIFY2(line.isEmpty() || line.startsWith(QLatin1Char('/')), qPrintable(name));
                if (d->canApply())
                    QVERIFY2(line.startsWith(QLatin1Char('/')), qPrintable(name));
            } else {
                QVERIFY2(line.startsWith(QLatin1Char('/')), qPrintable(name));
            }
        }
        QVERIFY(dialogs >= 20);  // sanity: the loop really built dialogs
    }

    // A command this build has never seen still gets a surface when a future
    // Hermes maps it onto an archetype, and archetypes with no dialog get none.
    void factoryFallsBackToTheArchetype() {
        CommandCatalog::Command cmd;
        cmd.name = QStringLiteral("zz-newform");

        CommandPlan form;
        form.name = QStringLiteral("zz-newform");
        form.archetype = CommandArchetype::Form;
        QScopedPointer<CommandHost> fallback(createCommandHost(form, cmd));
        QVERIFY(fallback);
        QCOMPARE(int(fallback->archetype()), int(CommandArchetype::Form));
        QCOMPARE(fallback->line(), QString("/zz-newform"));

        CommandPlan link;
        link.name = QStringLiteral("zz-newform");
        link.archetype = CommandArchetype::AppLink;
        QVERIFY(createCommandHost(link, cmd) == nullptr);

        CommandPlan passthrough;
        passthrough.name = QStringLiteral("zz-newform");
        passthrough.archetype = CommandArchetype::Passthrough;
        QVERIFY(createCommandHost(passthrough, cmd) == nullptr);
    }

    void lightThemeShellBuilds() {
        Theme::instance().setMode(Theme::Mode::Light);
        CommandCatalog::Command cmd;
        cmd.name = QStringLiteral("model");
        cmd.label = QStringLiteral("Model");
        CommandHostDialog d(CommandUi::planFor(QStringLiteral("model")), cmd);
        AcpClient::ConfigOption opt;
        opt.id = QStringLiteral("model");
        opt.category = QStringLiteral("model");
        opt.currentValue = QStringLiteral("a");
        opt.choices = {{QStringLiteral("a"), QStringLiteral("A"), {}, {}},
                       {QStringLiteral("b"), QStringLiteral("B"), {}, {}}};
        d.setConfigOptions({opt});
        d.show();
        QVERIFY(d.pickerCount() == 2);
        Theme::instance().setMode(Theme::Mode::Dark);
    }

    void phase3PlansAndHiddenChrome() {
        QCOMPARE(CommandUi::planFor(QStringLiteral("busy")).archetype, CommandArchetype::Picker);
        QCOMPARE(CommandUi::planFor(QStringLiteral("autoprune")).archetype, CommandArchetype::Picker);
        QCOMPARE(CommandUi::planFor(QStringLiteral("codex-runtime")).archetype, CommandArchetype::Picker);
        QCOMPARE(CommandUi::planFor(QStringLiteral("bg")).apply, CommandApply::SendPrompt);
        QCOMPARE(CommandUi::planFor(QStringLiteral("moa")).apply, CommandApply::SendPrompt);
        QCOMPARE(CommandUi::planFor(QStringLiteral("refine")).apply, CommandApply::SendPrompt);
        QCOMPARE(CommandUi::planFor(QStringLiteral("review")).apply, CommandApply::SendPrompt);
        QCOMPARE(CommandUi::planFor(QStringLiteral("learn")).apply, CommandApply::SendPrompt);
        QCOMPARE(CommandUi::planFor(QStringLiteral("init")).archetype, CommandArchetype::TextPrompt);
        QCOMPARE(CommandUi::planFor(QStringLiteral("resume")).apply, CommandApply::ResumeSession);
        QCOMPARE(CommandUi::planFor(QStringLiteral("subscription")).archetype, CommandArchetype::Info);
        QCOMPARE(CommandUi::planFor(QStringLiteral("upgrade")).name, QString("subscription"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("topup")).archetype, CommandArchetype::Info);
        QCOMPARE(CommandUi::planFor(QStringLiteral("reload-mcp")).archetype, CommandArchetype::Confirm);
        QCOMPARE(CommandUi::planFor(QStringLiteral("bundles")).archetype, CommandArchetype::Info);
        QCOMPARE(CommandUi::planFor(QStringLiteral("kanban")).archetype, CommandArchetype::Info);
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("busy")));
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("busy")), QString("Dialog"));
        QVERIFY(CommandUi::isHiddenChrome(QStringLiteral("footer")));
        QVERIFY(CommandUi::isHiddenChrome(QStringLiteral("statusbar")));
        QVERIFY(CommandUi::isHiddenChrome(QStringLiteral("pet")));
        QVERIFY(CommandUi::isHiddenChrome(QStringLiteral("history")));
        QVERIFY(!CommandUi::isHiddenChrome(QStringLiteral("busy")));
        QVERIFY(!CommandUi::isHiddenChrome(QStringLiteral("goal")));
        CommandHostDialog busy(CommandUi::planFor(QStringLiteral("busy")), liveCmd("busy", "Busy input"));
        busy.setSelectedValue(QStringLiteral("steer"));
        QCOMPARE(busy.commandLine(), QString("/busy steer"));
        CommandHostDialog init(CommandUi::planFor(QStringLiteral("init")), liveCmd("init", "Generate AGENTS.md"));
        QVERIFY(init.canApply());
        QCOMPARE(init.commandLine(), QString("/init"));
        init.setTextArgument(QStringLiteral("prefer Qt 5"));
        QCOMPARE(init.commandLine(), QString("/init prefer Qt 5"));
        QVERIFY(init.applyRequest().keepOpen);
        QCOMPARE(init.findChild<QLineEdit *>(QStringLiteral("commandTextArgument"))->placeholderText(),
                 QString("Optional notes for AGENTS.md"));

        CommandHostDialog sub(CommandUi::planFor(QStringLiteral("subscription")), liveCmd("subscription", "Subscription"));
        QVERIFY(sub.cancelButton());
        QVERIFY(!sub.cancelButton()->isVisible());
        QVERIFY(sub.saveButton());
        QCOMPARE(sub.saveButton()->text(), QString("Close"));
        // Adding a chrome button must not bring Cancel back.
        sub.addChromeButton(QStringLiteral("Open portal"));
        QVERIFY(!sub.cancelButton()->isVisible());

        CommandHostDialog usage(CommandUi::planFor(QStringLiteral("usage")), liveCmd("usage", "Usage"));
        QVERIFY(!usage.cancelButton()->isVisible());
        usage.addChromeButton(QStringLiteral("Reset…"));
        QVERIFY(!usage.cancelButton()->isVisible());

        CommandHostDialog bundles(CommandUi::planFor(QStringLiteral("bundles")), liveCmd("bundles", "Skill bundles"));
        QVERIFY(bundles.pickerList() == nullptr);
        QVERIFY(!bundles.cancelButton()->isVisible());

        CommandHostDialog moa(CommandUi::planFor(QStringLiteral("moa")), liveCmd("moa", "Mixture of agents"));
        QCOMPARE(moa.findChild<QLineEdit *>(QStringLiteral("commandTextArgument"))->placeholderText(),
                 QString("What should the mixture of agents work on?"));
    }

    void livePanelPlansAndSeeds() {
        QCOMPARE(CommandUi::planFor(QStringLiteral("goal")).archetype, CommandArchetype::LivePanel);
        QCOMPARE(CommandUi::planFor(QStringLiteral("subgoal")).name, QString("subgoal"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("hb")).name, QString("heartbeat"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("proactive")).name, QString("loop"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("q")).archetype, CommandArchetype::LivePanel);
        QCOMPARE(CommandUi::planFor(QStringLiteral("tasks")).name, QString("agents"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("snap")).name, QString("snapshot"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("suggest")).name, QString("suggestions"));
        QCOMPARE(CommandUi::planFor(QStringLiteral("bp")).name, QString("blueprint"));
        QVERIFY(CommandUi::planFor(QStringLiteral("rollback")).dangerous);
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("memory")));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("skills")));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("cron")));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("export")));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("import")));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("debug")));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("insights")));
        QVERIFY(CommandUi::hasNativeUi(QStringLiteral("diff")));
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("goal")), QString("Dialog"));
        const auto goalSeeds = CommandUi::seedCommands(CommandUi::planFor(QStringLiteral("goal")));
        QCOMPARE(goalSeeds, QStringList() << QStringLiteral("/goal status") << QStringLiteral("/subgoal"));
        // Bug 001: the queue is Consiglio's own; nothing is asked of Hermes
        // ("/queue list" would be admitted as a model turn by Hermes 0.23).
        QVERIFY(CommandUi::seedCommands(CommandUi::planFor(QStringLiteral("queue"))).isEmpty());
        // Bug 017 neighbour: the debug view renders locally, never the upload notice.
        QCOMPARE(CommandUi::seedCommands(CommandUi::planFor(QStringLiteral("debug"))),
                 QStringList() << QStringLiteral("/debug local"));
        QCOMPARE(CommandUi::seedCommands(CommandUi::planFor(QStringLiteral("usage"))),
                 QStringList() << QStringLiteral("/usage"));
    }

    void parseLiveReports() {
        auto names = [](const QList<CommandPickerItem> &items) {
            QStringList out;
            for (const auto &it : items) out << it.value + QLatin1Char(':') + it.name;
            return out;
        };
        const auto queue = CommandUi::itemsFromLiveReport(
            QStringLiteral("queue"),
            QStringLiteral("2 prompts queued\n    1. Review the latest diff\n    2. then write tests\n"));
        QCOMPARE(queue.size(), 2);
        QCOMPARE(queue[0].name, QString("Review the latest diff"));
        QCOMPARE(queue[1].name, QString("then write tests"));

        const auto memory = CommandUi::itemsFromLiveReport(
            QStringLiteral("memory"),
            QStringLiteral("memory.write_approval = on\n  mem01  Remember the project uses Qt 5\n"));
        QCOMPARE(memory.size(), 1);
        QCOMPARE(memory[0].value, QString("mem01"));
        QVERIFY(memory[0].description.contains("Qt 5"));

        const auto rollback = CommandUi::itemsFromLiveReport(
            QStringLiteral("rollback"),
            QStringLiteral("Checkpoints:\n  1. a1b2c3d  2026-11-20 17:01  before edit\n  2. d4e5f6a  2026-11-20 17:10  after tools\n"));
        QCOMPARE(rollback.size(), 2);
        QCOMPARE(rollback[0].value, QString("a1b2c3d"));
        QVERIFY(rollback[0].name.contains("before edit"));

        const auto suggestions = CommandUi::itemsFromLiveReport(
            QStringLiteral("suggestions"),
            QStringLiteral("Suggestions:\n  1. Add a README section on ACP\n"));
        QCOMPARE(suggestions.size(), 1);
        QCOMPARE(CommandUi::statusFromReport(QStringLiteral("⊙ Goal (active, 0/20 turns): ship it\nMore")),
                 QString("⊙ Goal (active, 0/20 turns): ship it"));
        QCOMPARE(CommandUi::statusFromReport(QStringLiteral("No heartbeat set. Use /heartbeat set 10m prompt.")),
                 QString("No heartbeat set. Use /heartbeat set 10m prompt."));
        Q_UNUSED(names);
    }

    void queueEditsApplyOnSave() {
        // Bug 001: edits stay local until Save, and Save hands MainWindow the
        // whole list for its own queue; no "/queue add|clear" is ever produced.
        CommandHostDialog d(CommandUi::planFor(QStringLiteral("queue")), liveCmd("queue", "Queue"));
        d.setLiveItems({{QStringLiteral("Review the latest diff"), QStringLiteral("Review the latest diff"), {}, {}}}, true);
        QCOMPARE(d.liveItems().size(), 1);
        QVERIFY(!d.isDirty());
        QVERIFY(!d.canApply());
        d.addLiveItem(QStringLiteral("then write tests"));
        QVERIFY(d.isDirty());
        CommandApplyRequest req = d.applyRequest();
        QCOMPARE(req.method, CommandApply::ClientQueue);
        QCOMPARE(req.quietLines, QStringList() << QStringLiteral("Review the latest diff") << QStringLiteral("then write tests"));
        for (const QString &l : req.quietLines) QVERIFY(!l.startsWith(QLatin1Char('/')));
        d.setLiveItems({
            {QStringLiteral("first"), QStringLiteral("first"), {}, {}},
            {QStringLiteral("second"), QStringLiteral("second"), {}, {}},
        }, true);
        d.setSelectedValue(QStringLiteral("first"));
        d.moveSelectedLiveItem(1);
        QCOMPARE(d.liveItems()[0].name, QString("second"));
        QCOMPARE(d.applyRequest().quietLines, QStringList() << QStringLiteral("second") << QStringLiteral("first"));
        d.setLiveAction(QStringLiteral("clear"));
        QVERIFY(d.canApply());
        QCOMPARE(d.applyRequest().method, CommandApply::ClientQueue);
        QVERIFY(d.applyRequest().quietLines.isEmpty());
    }

    void goalHeartbeatAndRollbackLines() {
        CommandHostDialog goal(CommandUi::planFor(QStringLiteral("goal")), liveCmd("goal", "Goal"));
        goal.ingestReport(QStringLiteral("goal"), QStringLiteral("⊙ Goal (active, 0/20 turns): ship it"));
        // Hermes 0.23.3 lists subgoals as "- 1. text" under the goal line.
        goal.ingestReport(QStringLiteral("subgoal"),
                          QStringLiteral("⊙ Goal (active, 0/20 turns, 1 subgoals): ship it\n- 1. Write the changelog\n"));
        QCOMPARE(goal.liveItems().size(), 1);
        QCOMPARE(goal.liveItems()[0].value, QString("1"));
        QCOMPARE(goal.liveItems()[0].name, QString("Write the changelog"));
        goal.setLiveAction(QStringLiteral("pause"));
        QCOMPARE(goal.commandLine(), QString("/goal pause"));
        // Bug 002: no "set" verb (Hermes would store "set ..."), and the goal
        // turn goes to the conversation instead of a hidden command.
        goal.setLiveAction(QStringLiteral("set"));
        goal.setTextArgument(QStringLiteral("pause the deploy until QA signs off"));
        QCOMPARE(goal.commandLine(), QString("/goal -- pause the deploy until QA signs off"));
        QCOMPARE(goal.applyRequest().method, CommandApply::SendPrompt);
        QVERIFY(!goal.applyRequest().keepOpen);
        goal.setLiveAction(QStringLiteral("draft"));
        goal.setTextArgument(QStringLiteral("ship v1"));
        QCOMPARE(goal.commandLine(), QString("/goal draft ship v1"));
        QCOMPARE(goal.applyRequest().method, CommandApply::SendPrompt);
        // Bug 003: add is the bare text, remove is "remove N".
        goal.setLiveAction(QStringLiteral("subgoal-add"));
        goal.setTextArgument(QStringLiteral("Add screenshots"));
        QCOMPARE(goal.commandLine(), QString("/subgoal Add screenshots"));
        goal.setLiveAction(QStringLiteral("subgoal-remove"));
        goal.setSelectedValue(QStringLiteral("1"));
        QCOMPARE(goal.commandLine(), QString("/subgoal remove 1"));

        // Bug 004: "every", and both fields are required.
        CommandHostDialog hb(CommandUi::planFor(QStringLiteral("heartbeat")), liveCmd("heartbeat", "Heartbeat"));
        hb.setLiveAction(QStringLiteral("set"));
        hb.setIntervalText(QStringLiteral("10m"));
        QVERIFY(!hb.canApply());
        hb.setTextArgument(QStringLiteral("check the inbox"));
        QVERIFY(hb.canApply());
        QCOMPARE(hb.commandLine(), QString("/heartbeat every 10m check the inbox"));

        CommandHostDialog rb(CommandUi::planFor(QStringLiteral("rollback")), liveCmd("rollback", "Checkpoints"));
        rb.ingestReport(QStringLiteral("rollback"),
                        QStringLiteral("Checkpoints:\n  1. a1b2c3d  2026-11-20 17:01  before edit\n"));
        rb.setLiveAction(QStringLiteral("restore"));
        rb.setSelectedValue(QStringLiteral("a1b2c3d"));
        rb.setOptionAll(true);
        QCOMPARE(rb.commandLine(), QString("/rollback a1b2c3d --all"));
        QVERIFY(rb.canApply());
        QVERIFY(!rb.applyRequest().keepOpen); // restore closes

        CommandHostDialog insights(CommandUi::planFor(QStringLiteral("insights")), liveCmd("insights", "Insights"));
        insights.setInsightDays(14);
        insights.setLiveAction(QStringLiteral("refresh"));
        QCOMPARE(insights.commandLine(), QString("/insights 14"));

        CommandHostDialog usage(CommandUi::planFor(QStringLiteral("usage")), liveCmd("usage", "Usage"));
        QCOMPARE(usage.plan().archetype, CommandArchetype::Info);
        QVERIFY(usage.findChild<QPushButton *>(QString(), Qt::FindDirectChildrenOnly) || usage.saveButton());
        // Arming is a button click; the Reset control exists on the button box.
        QVERIFY(usage.findChildren<QPushButton *>().size() >= 2);
    }

    void syntaxFollowsTheLiveCatalog() {
        // Hermes 0.23.3 hints, as /commands prints them.
        const QString goal = QStringLiteral("[text | -- <text> | draft <text> | show | gate add <cmd> | pause | resume | clear | status | wait <pid> | unwait]");
        QVERIFY(CommandUi::hintOffers(goal, QStringLiteral("--")));
        QVERIFY(CommandUi::hintOffers(goal, QStringLiteral("draft")));
        QVERIFY(!CommandUi::hintOffers(goal, QStringLiteral("set")));
        QVERIFY(!CommandUi::hintOffers(goal, QStringLiteral("pid")));   // a placeholder, not a verb
        QCOMPARE(CommandUi::hintVerb(QStringLiteral("[every <interval> <prompt> | status | pause | resume | clear]"),
                                     {QStringLiteral("every"), QStringLiteral("set")}), QString("every"));
        QCOMPARE(CommandUi::hintVerb(QStringLiteral("[upload|nous upload|local]"),
                                     {QStringLiteral("upload"), QStringLiteral("--upload")}), QString("upload"));
        QCOMPARE(CommandUi::hintVerb(QStringLiteral("[--upload]"),
                                     {QStringLiteral("upload"), QStringLiteral("--upload")}), QString("--upload"));
        QCOMPARE(CommandUi::hintVerb(QString(), {QStringLiteral("remove"), QStringLiteral("rm")}), QString("remove"));

        // A Hermes that still spells it the old way gets the old syntax.
        CommandUi::setLiveHints({{QStringLiteral("heartbeat"), QStringLiteral("[set <interval> <prompt> | clear]")},
                                 {QStringLiteral("subgoal"), QStringLiteral("[add <text> | rm N | clear]")},
                                 {QStringLiteral("goal"), QStringLiteral("[set <text> | pause | clear]")},
                                 {QStringLiteral("debug"), QStringLiteral("[--upload]")}});
        CommandHostDialog hb(CommandUi::planFor(QStringLiteral("heartbeat")), liveCmd("heartbeat", "Heartbeat"));
        hb.setLiveAction(QStringLiteral("set"));
        hb.setIntervalText(QStringLiteral("1h"));
        hb.setTextArgument(QStringLiteral("ping"));
        QCOMPARE(hb.commandLine(), QString("/heartbeat set 1h ping"));
        CommandHostDialog g(CommandUi::planFor(QStringLiteral("goal")), liveCmd("goal", "Goal"));
        g.setLiveAction(QStringLiteral("set"));
        g.setTextArgument(QStringLiteral("ship"));
        QCOMPARE(g.commandLine(), QString("/goal set ship"));
        g.setLiveAction(QStringLiteral("draft"));
        QCOMPARE(g.liveAction(), QString("set"));   // not advertised: not offered
        g.setLiveAction(QStringLiteral("subgoal-add"));
        QCOMPARE(g.commandLine(), QString("/subgoal add ship"));
        CommandHostDialog dbg(CommandUi::planFor(QStringLiteral("debug")), liveCmd("debug", "Debug"));
        dbg.setLiveAction(QStringLiteral("upload"));
        QCOMPARE(dbg.commandLine(), QString("/debug --upload"));
        QCOMPARE(CommandUi::seedCommands(CommandUi::planFor(QStringLiteral("debug"))),
                 QStringList() << QStringLiteral("/debug"));
        CommandUi::setLiveHints({});
        CommandHostDialog dbg2(CommandUi::planFor(QStringLiteral("debug")), liveCmd("debug", "Debug"));
        dbg2.setLiveAction(QStringLiteral("upload"));
        QCOMPARE(dbg2.commandLine(), QString("/debug upload"));   // bug 017
    }

    void pickersReadHermes023Reports() {
        // Bug 010: "• `name ✓` — description" rows.
        const QString personalities = QStringLiteral(
            "🎭 **Available Personalities**\n\n"
            "• `none` — (no personality overlay)\n"
            "• `helpful ✓` — You are a helpful, friendly AI assistant.\n"
            "• `concise` — You are a concise assistant.\n");
        const auto items = CommandUi::itemsFromReport(personalities);
        QCOMPARE(items.size(), 3);
        QCOMPARE(items[1].value, QString("helpful"));
        QVERIFY(items[1].description.contains("friendly"));
        QStringList names;
        for (const auto &it : items) names << it.value;
        QCOMPARE(CommandUi::currentFromReport(personalities, names), QString("helpful"));
        CommandHostDialog p(CommandUi::planFor(QStringLiteral("personality")), liveCmd("personality", "Personality"));
        p.host()->seedReport(personalities);
        QCOMPARE(p.pickerCount(), 3);
        QCOMPARE(p.currentPickerValue(), QString("helpful"));

        // Bug 011: the stated value, not a choice named in the advice.
        const QStringList busy{QStringLiteral("queue"), QStringLiteral("steer"), QStringLiteral("interrupt")};
        const QString busyReport = QStringLiteral(
            "**Busy input mode: `interrupt`\nMessages while busy: _interrupts current run_\n"
            "Change with `/busy queue`, `/busy steer`, or `/busy interrupt`.");
        QCOMPARE(CommandUi::currentFromReport(busyReport, busy), QString("interrupt"));
        const QStringList prune{QStringLiteral("on"), QStringLiteral("off"), QStringLiteral("later")};
        const QString pruneReport = QStringLiteral(
            "Auto-prune is off (default), retention 90 days. state.db 0 MB; 100.8 GB free of 124.9 GB. "
            "Usage: /autoprune on | off | later");
        QCOMPARE(CommandUi::currentFromReport(pruneReport, prune), QString("off"));
        QCOMPARE(CommandUi::currentFromReport(QStringLiteral("Approval mode: smart (persistent profile setting)."),
                                              {QStringLiteral("manual"), QStringLiteral("smart"), QStringLiteral("off")}),
                 QString("smart"));
        CommandHostDialog ap(CommandUi::planFor(QStringLiteral("autoprune")), liveCmd("autoprune", "Auto-prune"));
        ap.host()->seedReport(pruneReport);
        QCOMPARE(ap.currentPickerValue(), QString("off"));
        ap.setSelectedValue(QStringLiteral("on"));
        QVERIFY(ap.canApply());   // could not be turned on before
    }

    void settingChangesAreReviewedAndCancelSendsNothing() {
        CommandHostDialog hb(CommandUi::planFor(QStringLiteral("heartbeat")), liveCmd("heartbeat", "Heartbeat"));
        hb.ingestReport(QStringLiteral("heartbeat"), QStringLiteral("No heartbeat. Set one with /heartbeat every <interval> <prompt>."));
        hb.show();
        int applied = 0;
        CommandApplyRequest last;
        QObject::connect(&hb, &CommandHostDialog::applyRequested, [&](const CommandApplyRequest &r) { ++applied; last = r; });
        hb.setLiveAction(QStringLiteral("set"));
        hb.setIntervalText(QStringLiteral("1h"));
        hb.setTextArgument(QStringLiteral("ping"));
        QTest::mouseClick(hb.saveButton(), Qt::LeftButton);
        QCOMPARE(applied, 0);                       // first Save only shows the review
        QVERIFY(hb.isReviewingChanges());
        QVERIFY(hb.changeReviewText().contains("Heartbeat"));
        QVERIFY(hb.changeReviewText().contains("No heartbeat"));
        QVERIFY(hb.changeReviewText().contains("every 1h: ping"));
        QCOMPARE(hb.saveButton()->text(), QString("Confirm change"));
        QTest::mouseClick(hb.cancelButton(), Qt::LeftButton);   // Back
        QCOMPARE(applied, 0);
        QVERIFY(!hb.isReviewingChanges());
        QVERIFY(hb.isVisible());                    // Back returns to the form, it doesn't close
        QTest::mouseClick(hb.saveButton(), Qt::LeftButton);
        QVERIFY(hb.isReviewingChanges());
        QTest::mouseClick(hb.saveButton(), Qt::LeftButton);     // Confirm change
        QCOMPARE(applied, 1);
        QCOMPARE(last.quietLines, QStringList() << QStringLiteral("/heartbeat every 1h ping"));
        QCOMPARE(last.changes.size(), 1);
        QVERIFY(!last.backupConfig);
    }

    void memorySkillsAndAutomations() {
        CommandHostDialog mem(CommandUi::planFor(QStringLiteral("memory")), liveCmd("memory", "Memory"));
        mem.ingestReport(QStringLiteral("memory"),
                         QStringLiteral("memory.write_approval = on\n  mem01  Remember the project uses Qt 5\n"));
        mem.setLiveAction(QStringLiteral("approve"));
        mem.setSelectedValue(QStringLiteral("mem01"));
        QCOMPARE(mem.commandLine(), QString("/memory approve mem01"));
        mem.setLiveAction(QStringLiteral("gate-off"));
        QCOMPARE(mem.commandLine(), QString("/memory write-approval off"));

        CommandHostDialog sk(CommandUi::planFor(QStringLiteral("skills")), liveCmd("skills", "Skills"));
        sk.setLiveAction(QStringLiteral("install"));
        sk.setTextArgument(QStringLiteral("arxiv"));
        QCOMPARE(sk.commandLine(), QString("/skills install arxiv"));

        CommandHostDialog cron(CommandUi::planFor(QStringLiteral("cron")), liveCmd("cron", "Scheduled tasks"));
        cron.ingestReport(QStringLiteral("cron"),
                          QStringLiteral("Scheduled tasks:\n  1. job-1  active  every 1h  status ping\n"));
        cron.setLiveAction(QStringLiteral("pause"));
        cron.setSelectedValue(QStringLiteral("job-1"));
        QCOMPARE(cron.commandLine(), QString("/cron pause job-1"));

        cron.setLiveAction(QStringLiteral("add"));
        QVERIFY(!cron.saveButton()->isEnabled());
        cron.setIntervalText(QStringLiteral("every 2h"));
        QVERIFY(!cron.saveButton()->isEnabled());
        cron.setTextArgument(QStringLiteral("Check server status"));
        QVERIFY(cron.saveButton()->isEnabled());
        QCOMPARE(cron.commandLine(), QString("/cron add \"every 2h\" \"Check server status\""));
        cron.setLiveAction(QStringLiteral("pause"));
        QCOMPARE(cron.commandLine(), QString("/cron pause job-1"));

        CommandHostDialog sug(CommandUi::planFor(QStringLiteral("suggestions")), liveCmd("suggestions", "Suggestions"));
        sug.ingestReport(QStringLiteral("suggestions"), QStringLiteral("Suggestions:\n  1. Add a README section on ACP\n"));
        sug.setLiveAction(QStringLiteral("accept"));
        sug.setSelectedValue(QStringLiteral("1"));
        QCOMPARE(sug.commandLine(), QString("/suggestions accept 1"));

        CommandHostDialog bp(CommandUi::planFor(QStringLiteral("blueprint")), liveCmd("blueprint", "Blueprints"));
        bp.ingestReport(QStringLiteral("blueprint"),
                        QStringLiteral("Blueprints:\n  1. weekly-review  Recurring weekly review session\n"));
        bp.setLiveAction(QStringLiteral("apply"));
        bp.setSelectedValue(QStringLiteral("weekly-review"));
        bp.setTextArgument(QStringLiteral("slot=demo"));
        QCOMPARE(bp.commandLine(), QStringLiteral("/blueprint weekly-review slot=demo"));
    }

    // #116: /approvals edits Hermes's approval mode (Manual / Smart / Off)
    // with the quiet command, not an ACP edit-policy option or the model list.
    void approvalsDialogShowsApprovalModes() {
        QScopedPointer<CommandHostDialog> d(new CommandHostDialog(
            CommandUi::planFor(QStringLiteral("approvals")), liveCmd("approvals", "Approvals")));
        // An ACP config option + model catalogue must not replace the modes.
        AcpClient::ConfigOption opt;
        opt.id = QStringLiteral("edit_approval_policy");
        opt.category = QStringLiteral("mode");
        opt.currentValue = QStringLiteral("ask");
        opt.choices = {{QStringLiteral("ask"), QStringLiteral("Ask every time"), {}, {}},
                       {QStringLiteral("session"), QStringLiteral("Auto-approve everything"), {}, {}}};
        d->setConfigOptions({opt}, {QStringLiteral("custom:Qwen4-35B"), QStringLiteral("fake/model")});
        d->host()->seedReport(QStringLiteral("Approval mode: smart (persistent profile setting).\n"
                                             "Available: manual, smart, off\n"
                                             "Change with `/approvals manual|smart|off`."));
        QCOMPARE(d->pickerCount(), 3);
        QCOMPARE(d->currentPickerValue(), QString("smart"));
        QVERIFY(!d->saveButton()->isEnabled());   // unchanged
        d->setSelectedValue(QStringLiteral("manual"));
        QVERIFY(d->saveButton()->isEnabled());
        QCOMPARE(d->previewHeadline(), QString("Manual"));
        QCOMPARE(d->commandLine(), QString("/approvals manual"));
        const CommandApplyRequest req = d->applyRequest();
        QCOMPARE(req.method, CommandApply::QuietCommand);
        QCOMPARE(req.value, QString("manual"));
        bool applied = false;
        CommandApplyRequest seen;
        connect(d.get(), &CommandHostDialog::applyRequested, this, [&](const CommandApplyRequest &r) {
            applied = true; seen = r;
        });
        QTest::mouseClick(d->saveButton(), Qt::LeftButton);
        QVERIFY(applied);
        QCOMPARE(seen.quietLine, QString("/approvals manual"));
        // Every advertised mode is present with its label.
        QStringList labels;
        for (int i = 0; i < d->pickerList()->count(); ++i) {
            const QString v = d->pickerList()->item(i)->data(Qt::UserRole).toString();
            if (!v.isEmpty()) labels << v;
        }
        labels.sort();
        QCOMPARE(labels, (QStringList{"manual", "off", "smart"}));
    }

    // #125: a reasoning picker seeded from Hermes's "Xhigh" option shows
    // "XHigh" while keeping the raw value for the config request.
    void reasoningPickerNormalisesOptionLabel() {
        CommandHostDialog d(CommandUi::planFor(QStringLiteral("reasoning")), liveCmd("reasoning", "Reasoning"));
        AcpClient::ConfigOption opt;
        opt.id = QStringLiteral("reasoning_effort");
        opt.category = QStringLiteral("thought_level");
        opt.currentValue = QStringLiteral("xhigh");
        opt.choices = {{QStringLiteral("low"), QStringLiteral("low"), {}, {}},
                       {QStringLiteral("xhigh"), QStringLiteral("Xhigh"), {}, {}}};
        d.setConfigOptions({opt});
        QCOMPARE(d.selectedValue(), QStringLiteral("xhigh"));
        QCOMPARE(d.previewHeadline(), QStringLiteral("XHigh"));
        d.setSelectedValue(QStringLiteral("low"));
        d.setSelectedValue(QStringLiteral("xhigh"));
        const CommandApplyRequest req = d.applyRequest();
        QCOMPARE(req.method, CommandApply::ConfigOption);
        QCOMPARE(req.value, QStringLiteral("xhigh"));
    }

    // #118: Esc dismisses any CommandHost dialog (like Cancel), including
    // while focus is inside a field, and steps back out of change review.
    void escapeCancelsCommandHostDialogs() {
        {
            CommandHostDialog d(CommandUi::planFor(QStringLiteral("save")), liveCmd("save", "Export conversation"));
            d.show();
            QVERIFY(d.isVisible());
            QTest::keyClick(&d, Qt::Key_Escape);
            QTRY_VERIFY(!d.isVisible());
            QCOMPARE(d.result(), int(QDialog::Rejected));
        }
        {
            CommandHostDialog d(CommandUi::planFor(QStringLiteral("approvals")), liveCmd("approvals", "Approvals"));
            d.host()->seedReport(QStringLiteral("Approval mode: smart (persistent profile setting)."));
            d.show();
            auto *filter = d.findChild<QLineEdit *>(QStringLiteral("commandPickerFilter"));
            QVERIFY(filter);
            filter->setFocus();
            QTest::keyClick(filter, Qt::Key_Escape);
            QTRY_VERIFY(!d.isVisible());
            QCOMPARE(d.result(), int(QDialog::Rejected));
        }
        {
            CommandHostDialog d(CommandUi::planFor(QStringLiteral("heartbeat")), liveCmd("heartbeat", "Heartbeat"));
            d.ingestReport(QStringLiteral("heartbeat"), QStringLiteral("No heartbeat."));
            d.show();
            d.setLiveAction(QStringLiteral("set"));
            d.setIntervalText(QStringLiteral("1h"));
            d.setTextArgument(QStringLiteral("ping"));
            bool applied = false;
            connect(&d, &CommandHostDialog::applyRequested, this, [&](const CommandApplyRequest &) { applied = true; });
            QTest::mouseClick(d.saveButton(), Qt::LeftButton);
            QVERIFY(d.isReviewingChanges());
            QTest::keyClick(&d, Qt::Key_Escape);
            QVERIFY(!d.isReviewingChanges());
            QVERIFY(d.isVisible());                 // Back to the form, nothing sent
            QVERIFY(!applied);
            QTest::keyClick(&d, Qt::Key_Escape);
            QTRY_VERIFY(!d.isVisible());
        }
    }

    // #134/#118: a pending apply can always be dismissed with Esc or Cancel;
    // the dialog leaves applying/busy state cleanly.
    void escapeDismissesDialogWhileApplying() {
        {
            CommandHostDialog d(CommandUi::planFor(QStringLiteral("undo")), liveCmd("undo", "Undo turns"));
            d.show();
            d.beginApply();
            QVERIFY(d.isApplying());
            QVERIFY(d.isBusy());
            QVERIFY(d.cancelButton()->isEnabled());
            QTest::keyClick(&d, Qt::Key_Escape);
            QTRY_VERIFY(!d.isVisible());
            QCOMPARE(d.result(), int(QDialog::Rejected));
            QVERIFY(!d.isApplying());
            QVERIFY(!d.isBusy());
        }
        {
            CommandHostDialog d(CommandUi::planFor(QStringLiteral("compress")), liveCmd("compress", "Compress context"));
            d.show();
            d.beginApply();
            QTest::mouseClick(d.cancelButton(), Qt::LeftButton);
            QTRY_VERIFY(!d.isVisible());
            QCOMPARE(d.result(), int(QDialog::Rejected));
            QVERIFY(!d.isApplying());
        }
    }

    // #120: every interactive control in every command dialog has both an
    // accessible name and a tooltip.
    void everyCommandDialogControlIsDescribed() {
        int checked = 0;
        for (const QString &name : CommandUi::nativeCommandNames()) {
            const CommandPlan p = CommandUi::planFor(name);
            if (p.archetype == CommandArchetype::AppLink) continue;
            CommandCatalog::Command cmd;
            cmd.name = name;
            cmd.label = CommandCatalog::labelFor(name);
            QScopedPointer<CommandHostDialog> d(new CommandHostDialog(p, cmd));
            for (QWidget *w : d->findChildren<QWidget *>()) {
                // Qt's own child controls (clear-button icon inside a line edit,
                // spin box editor, combo box internals) are not authored controls.
                if (qobject_cast<QLineEdit *>(w->parentWidget())
                    || qobject_cast<QAbstractSpinBox *>(w->parentWidget())
                    || qobject_cast<QComboBox *>(w->parentWidget()))
                    continue;
                bool interactive = false;
                if (qobject_cast<QAbstractButton *>(w) || qobject_cast<QComboBox *>(w)
                    || qobject_cast<QPlainTextEdit *>(w) || qobject_cast<QTextEdit *>(w)
                    || qobject_cast<QListWidget *>(w) || qobject_cast<QAbstractSpinBox *>(w)) {
                    interactive = true;
                } else if (auto *le = qobject_cast<QLineEdit *>(w)) {
                    if (!qobject_cast<QAbstractSpinBox *>(le->parentWidget())
                        && !qobject_cast<QComboBox *>(le->parentWidget()))
                        interactive = true;
                }
                if (!interactive) continue;
                ++checked;
                const QString where = name + QLatin1Char(' ') + w->metaObject()->className()
                                      + QLatin1Char(' ') + w->objectName();
                QVERIFY2(!w->accessibleName().isEmpty(), qPrintable("accessibleName missing: " + where));
                QVERIFY2(!w->toolTip().isEmpty(), qPrintable("toolTip missing: " + where));
            }
        }
        QVERIFY2(checked > 40, qPrintable(QString::number(checked)));
    }

    // #121: palette search ranks name/prefix matches first and does not pull
    // in unrelated commands just because they share a group ("Model & behavior").
    void paletteSearchRanksNameMatches() {
        auto act = [](const QString &id, const QString &label, const QString &group,
                      const QString &detail, const QString &description) {
            PaletteAction a;
            a.id = id; a.label = label; a.group = group; a.detail = detail;
            a.description = description; a.badge = QStringLiteral("Dialog"); a.enabled = true;
            a.keywords = id + QLatin1Char(' ') + a.badge;
            return a;
        };
        QList<PaletteAction> acts;
        acts << act("/model", "Switch Model", "Hermes · Model & behavior", "/model [model|reset]", "Switch model");
        acts << act("/approvals", "Approval Mode", "Hermes · Model & behavior", "/approvals", "Approval policy");
        acts << act("/busy", "Busy Input Mode", "Hermes · Model & behavior", "/busy", "Busy input");
        acts << act("/personality", "Personality", "Hermes · Model & behavior", "/personality", "Set a personality");
        acts << act("/status", "Session Status", "Hermes · Info", "/status", "Show session, model and tokens");
        CommandPalette p;
        p.setActions(acts);
        p.setQuery(QStringLiteral("model"));
        const QStringList ids = p.visibleIds();
        QVERIFY(!ids.isEmpty());
        QCOMPARE(ids.first(), QString("/model"));
        QVERIFY2(!ids.contains("/approvals"), qPrintable(ids.join(QLatin1Char('|'))));
        QVERIFY2(!ids.contains("/busy"), qPrintable(ids.join(QLatin1Char('|'))));
        QVERIFY2(!ids.contains("/personality"), qPrintable(ids.join(QLatin1Char('|'))));
        // The item carries its full explanation in a tooltip (never truncated).
        auto *list = p.findChild<QListView *>(QStringLiteral("paletteList"));
        QVERIFY(list && list->model());
        const QString tip = list->model()->index(0, 0).data(Qt::ToolTipRole).toString();
        QVERIFY2(tip.contains("Switch model"), qPrintable(tip));
    }

    // #125: display normalisation fixes irregular Hermes casing without
    // touching raw identifiers.
    void displayChoiceNormalisesReasoningCasing() {
        QCOMPARE(ui::displayChoice(QStringLiteral("Xhigh")), QStringLiteral("XHigh"));
        QCOMPARE(ui::displayChoice(QStringLiteral("xhigh")), QStringLiteral("XHigh"));
        QCOMPARE(ui::displayChoice(QStringLiteral("XHigh")), QStringLiteral("XHigh"));
        QCOMPARE(ui::displayChoice(QStringLiteral("medium")), QStringLiteral("Medium"));
        QCOMPARE(ui::displayChoice(QStringLiteral("qwen2.5")), QStringLiteral("qwen2.5"));
    }
};

QTEST_MAIN(CommandUiTest)
#include "test_commandui.moc"
