#include <QApplication>
#include <QCoreApplication>
#include <QCommandLineParser>
#include <cstdio>
#include <QIcon>

#include "appsandbox.h"
#include "hermessetupdialog.h"
#include "hermescli.h"
#include "localmodel.h"
#include "mainwindow.h"
#include "theme.h"

int main(int argc, char *argv[]) {
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Consiglio"));
    app.setApplicationDisplayName(QStringLiteral("Consiglio · Hermes"));
    app.setOrganizationName(QStringLiteral("Aniviza"));
    app.setApplicationVersion(QStringLiteral(CONSIGLIO_HERMES_VERSION));
    app.setWindowIcon(QIcon(QStringLiteral(":/logo.svg")));

    QString sandboxDir;
    QStringList remaining;
    const bool sandbox = AppSandbox::parse(QCoreApplication::arguments(), &sandboxDir, &remaining);
    if (sandbox) {
        QString err;
        if (!AppSandbox::activate(sandboxDir, &err)) {
            std::fprintf(stderr, "consiglio: sandbox: %s\n", qPrintable(err));
            return 1;
        }
        app.setApplicationDisplayName(QStringLiteral("Consiglio · Hermes — Sandbox"));
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Native desktop client for the Hermes Agent"));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption hermesOpt(QStringLiteral("hermes"),
                                 QStringLiteral("Path to the hermes executable (default: settings, $HERMES_BIN, PATH)."),
                                 QStringLiteral("path"));
    parser.addOption(hermesOpt);
    // Headless helpers for the local model (see the Local Model settings page).
    parser.addOption(QCommandLineOption(QStringLiteral("local-model-status"),
        QStringLiteral("Print the local model's state and exit.")));
    parser.addOption(QCommandLineOption(QStringLiteral("install-local-model"),
        QStringLiteral("Download the pinned llama.cpp build and model, start it, and point Hermes at it.")));
    parser.addOption(QCommandLineOption(QStringLiteral("remove-local-model"),
        QStringLiteral("Delete the downloaded local model and its service.")));
    parser.addOption(QCommandLineOption(QStringLiteral("sandbox"),
        QStringLiteral("Isolated test mode: Consiglio settings and HERMES_HOME go under a throwaway folder "
                       "(default: the user cache). Does not read or write ~/.hermes. Optional directory: "
                       "--sandbox=DIR or --sandbox DIR.")));
    parser.process(remaining);

    // Headless helpers for the local model, so the chain can be set up (or
    // torn down) without a GUI and verified from a script. Not advertised in
    // the UI; the Local Model page is the normal path.
    if (parser.isSet(QStringLiteral("local-model-status"))) {
        const LocalModelStatus s = LocalModel::status();
        std::printf("server: %s\nmodel: %s\nrunning: %s\nendpoint: %s\n%s\n",
                    s.serverPath.isEmpty() ? "not installed" : qPrintable(s.serverPath),
                    s.modelInstalled ? qPrintable(LocalModel::modelFile()) : "not downloaded",
                    s.running ? "yes" : "no",
                    qPrintable(LocalModel::baseUrl()), qPrintable(s.detail));
        return s.serverKnown && s.modelInstalled ? 0 : 1;
    }
    if (parser.isSet(QStringLiteral("install-local-model"))) {
        auto say = [](const QString &line) {
            std::printf("%s\n", qPrintable(line));
            std::fflush(stdout);
        };
        QString error;
        if (!LocalModel::installServer(&error, say) || !LocalModel::installModel(&error, say)
            || !LocalModel::start(&error)) {
            std::fprintf(stderr, "error: %s\n", qPrintable(error));
            return 1;
        }
        if (!LocalModel::configureHermes(HermesCli::executable(), &error, say)) {
            std::fprintf(stderr, "error: %s\n", qPrintable(error));
            return 1;
        }
        say(QStringLiteral("local model ready: %1").arg(LocalModel::baseUrl()));
        return 0;
    }
    if (parser.isSet(QStringLiteral("remove-local-model"))) {
        LocalModel::remove();
        std::printf("local model removed\n");
        return 0;
    }

    // Style, palette, stylesheet and font all come from the theme tokens.
    Theme::instance().apply(&app);

    // First run, and any launch where no hermes resolves: find an existing
    // Hermes and ask before anything is installed or changed. Skipped when
    // --hermes names an executable explicitly. In sandbox mode it only appears
    // when no hermes resolves, and an install stays inside the sandbox.
    bool installedNow = false;
    if (!parser.isSet(hermesOpt)) HermesSetupDialog::runIfNeeded(nullptr, &installedNow);

    MainWindow::Options options;
    options.executable = parser.value(hermesOpt);
    options.offerProviderSetup = installedNow;
    MainWindow window(options);
    window.show();
    return app.exec();
}
