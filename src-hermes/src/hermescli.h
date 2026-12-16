#pragma once

#include <QObject>
#include <QPair>
#include <QPointer>
#include <QProcess>
#include <QStringList>
#include <functional>

#include "hermessetup.h"

class AcpClient;

// Runs the `hermes` CLI for the parts of setup/config that ACP doesn't cover
// (config show/set, doctor, update, provider setup). The executable is
// resolved on every call — the user's override if set, else $HERMES_BIN /
// PATH — so `hermes update` swapping the install underneath never strands us.
class HermesCli {
public:
    // The user's executable override ("" = automatic).
    static QString executableOverride();
    // Returns false (leaving settings untouched) when blocked.
    static bool setExecutableOverride(const QString &path);
    static QString executable();
    // The hermes this run of Consiglio uses for the agent (--hermes PATH).
    // Every CLI and terminal action uses the same one. Not saved.
    static void setRunExecutable(const QString &path);
    static QString runExecutable();

    // The `hermes …` arguments that open Hermes's provider setup, from what
    // the agent advertised. ACP terminal-auth `args` are extra arguments for
    // the agent command (`hermes acp --setup`), not a CLI subcommand: flags
    // go after "acp". Without an advertisement, `hermes model`.
    static QStringList providerSetupArgs(const QList<QStringList> &terminalAuthArgs);

    // Run `hermes <args>` asynchronously. `done(exitCode, output)` gets
    // stdout+stderr with ANSI codes stripped; exitCode is -1 when the process
    // couldn't start or timed out. `progress` (optional) streams output.
    static QProcess *run(const QStringList &args, QObject *context,
                         std::function<void(int, const QString &)> done,
                         int timeoutMs = 60000,
                         std::function<void(const QString &)> progress = {});
    // Same, on a given hermes executable (the one the window connected with);
    // "" = executable().
    static QProcess *runOn(const QString &executable, const QStringList &args, QObject *context,
                           std::function<void(int, const QString &)> done,
                           int timeoutMs = 60000,
                           std::function<void(const QString &)> progress = {});

    // Open `hermes <args>` in a terminal window (interactive wizards).
    // Returns false (with `error`) when no terminal could be started.
    static bool openInTerminal(const QStringList &args, QString *error = nullptr);
    // Same, but on POSIX the command's exit status is written to statusFile
    // when it ends (129 when the terminal window is closed first), so the
    // caller can report a failure instead of assuming success. Returns the
    // status file, or "" when it can't be tracked (Windows) or failed to open.
    static QString openInTerminalTracked(const QStringList &args, QString *error = nullptr);
    // The terminal command line that openInTerminal would use (for tests/UI).
    static QStringList terminalCommand(const QStringList &args);
    // A terminal running `sh -c <command>` (POSIX), left open at the end.
    static QStringList terminalCommandForScript(const QString &command);
    // Whether openInTerminal / openInstallerInTerminal have a terminal to use
    // (always on macOS and Windows; on Linux, a terminal emulator on PATH).
    static bool terminalAvailable();
    // Run the official Hermes installer where the user can see and answer it.
    static bool openInstallerInTerminal(const HermesSetup::InstallCommand &command, QString *error = nullptr);
    // The script the terminal runs: posixScript, wrapped to write its exit
    // status to command.statusFile when one is set.
    static QString installerTerminalScript(const HermesSetup::InstallCommand &command);

    static QString stripAnsi(const QString &text);

    // `hermes config show` → sections of label/value rows.
    struct ConfigRow { QString key; QString value; bool secret = false; bool set = true; };
    struct ConfigSection { QString title; QList<ConfigRow> rows; };
    static QList<ConfigSection> parseConfigShow(const QString &text);
};
