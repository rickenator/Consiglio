<div align="center">
  <img src="build/icons/128x128.png" width="96" height="96" alt="Consiglio icon">
  <h1>Consiglio</h1>
  <p><strong>The desktop workspace for agent sessions that outlive the terminal, built for agents such as Hermes.</strong></p>
  <p>A native client for <a href="https://github.com/NousResearch/hermes-agent">Hermes Agent</a>: every Hermes command in menus and a palette, streamed answers and tool calls, approvals you can see, and saved sessions you can pick up again after restarts and Hermes updates.</p>
  <p>
    <img alt="License: Apache 2.0" src="https://img.shields.io/badge/license-Apache--2.0-5ca8ff?style=flat-square">
    <img alt="Agent: Hermes" src="https://img.shields.io/badge/agent-Hermes-8b5cf6?style=flat-square">
    <img alt="Protocol: ACP" src="https://img.shields.io/badge/protocol-ACP-9de4f2?style=flat-square">
    <img alt="Native client: Qt 5" src="https://img.shields.io/badge/client-Qt%205-41cd52?style=flat-square">
    <a href="https://github.com/rickenator/Consiglio/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/rickenator/Consiglio?style=flat-square&color=5ca8ff"></a>
  </p>
  <p>
    <a href="#start-here"><strong>Get started</strong></a>
    &nbsp;&middot;&nbsp;
    <a href="src-hermes/README.md">Hermes client guide</a>
    &nbsp;&middot;&nbsp;
    <a href="https://github.com/rickenator/Consiglio/issues">Report an issue</a>
  </p>
</div>


<p align="center">
  <img src="docs/screenshots/hero-chat-dark.png" width="860" alt="Consiglio's native Hermes client in the dark theme, showing a live session answering /status">
  <br>
  <sub>The native Hermes client (<a href="src-hermes/README.md"><code>src-hermes</code></a>) talking to a real Hermes agent.</sub>
</p>

<table>
  <tr>
    <td width="33%" align="center"><img src="docs/screenshots/chat-light.png" alt="A hello-world chat in the light theme"><br><sub><b>Chat</b>, light theme</sub></td>
    <td width="33%" align="center"><img src="docs/screenshots/hermes-menu-dark.png" alt="The Hermes menu with Model &amp; Behavior commands open"><br><sub><b>Hermes menu</b>: every slash command, grouped</sub></td>
    <td width="33%" align="center"><img src="docs/screenshots/palette-dark.png" alt="The command palette"><br><sub><b>Command palette</b> (Ctrl+K)</sub></td>
  </tr>
  <tr>
    <td width="33%" align="center"><img src="docs/screenshots/palette-search-light.png" alt="The command palette filtered to model commands, with Dialog vs Chat badges"><br><sub><b>Palette search</b> — Dialog vs Chat</sub></td>
    <td width="33%" align="center"><img src="docs/screenshots/model-dialog-dark.png" alt="The model picker dialog in the dark theme, with a current-model info panel and a selectable list"><br><sub><b>Model</b>: preview, then Save</sub></td>
    <td width="33%" align="center"><img src="docs/screenshots/model-dialog-light.png" alt="The model picker dialog in the light theme"><br><sub><b>Model</b>, light theme</sub></td>
  </tr>
  <tr>
    <td width="33%" align="center"><img src="docs/screenshots/settings-appearance-light.png" alt="Appearance settings: theme, interface size and text sizes"><br><sub><b>Settings</b>: theme and text sizes</sub></td>
    <td width="33%" align="center"><img src="docs/screenshots/settings-shortcuts-dark.png" alt="Keyboard shortcuts settings page"><br><sub><b>Keyboard shortcuts</b>, dark theme</sub></td>
    <td width="33%" align="center"><img src="docs/screenshots/command-console-dark.png" alt="The Command console, for sending a raw slash command to chat"><br><sub><b>Command console</b> for unmapped / commands</sub></td>
  </tr>
</table>

<details>
<summary>More screenshots</summary>
<br>
<table>
  <tr>
    <td width="50%" align="center"><img src="docs/screenshots/tools-command-dark.png" alt="Hermes listing its tools in reply to /tools"><br><sub><b>/tools</b>: what the agent can use</sub></td>
    <td width="50%" align="center"><img src="docs/screenshots/session-menu-light.png" alt="The Session menu: branch, compress, export, queue, restore"><br><sub><b>Session menu</b>: branch, compress, export, restore</sub></td>
  </tr>
</table>
</details>

---

Consiglio is a desktop workspace for agents such as [Hermes Agent](https://github.com/NousResearch/hermes-agent). Its main client, **Consiglio · Hermes** ([`src-hermes`](src-hermes/README.md)), is a native Qt app. It runs `hermes acp` and talks to it over the Agent Client Protocol. It is built for long-running work rather than throwaway chats: sessions are saved by Hermes and can be resumed, the agent's activity stays visible, approvals are explicit, and a Hermes update doesn't strand you.

## Why Consiglio

Hermes is powerful, but serious work rarely fits into one terminal session. Consiglio adds the desktop layer: one place to start and resume sessions, see what Hermes is doing, answer its approval requests, and change its settings, without memorizing slash commands.

- **Every command, discoverable.** The menus, the command palette (Ctrl+K) and composer completion list every slash command the running Hermes reports, including ones added by an update.
- **No mystery waiting.** Answers, reasoning, tool calls, context use, token counts and turn time stream as they happen.
- **No lost thread.** Saved Hermes sessions are listed in the sidebar and resume where they left off.
- **Approvals you can see.** When Hermes asks before running something dangerous, Consiglio shows exactly what it asked and sends back only an option Hermes offered.
- **Survives updates.** Consiglio never pins a Hermes path or version. If the agent exits, it relaunches it and reopens your session.

> Consiglio is an independent open-source client. Hermes Agent is a separate project by Nous Research. You install it, choose its model provider and update it with Hermes's own tools; Consiglio uses your existing Hermes configuration.

## What It Does

| Surface | Behavior |
| --- | --- |
| **Conversation** | Streams answers, collapsible reasoning, tool calls and their output, with Markdown, tables and code. Existing local images render inline in message and tool output, videos get an inline player (QtMultimedia) or an open-externally card, and image content blocks over ACP are shown inline. Every message can be copied. |
| **Sessions** | The sidebar shows the workspace folder, the current session and recent Hermes sessions (filterable). They come from Hermes's own session store. |
| **Commands** | Every Hermes slash command appears in the **Hermes** and **Session** menus, the palette and `/` completion. Commands with fixed choices get submenus; commands that take text open a small form that shows the exact command line. |
| **Session settings** | Model, reasoning effort, approval mode and any other option Hermes reports become toolbar pickers and appear under Settings → Session. |
| **Approvals** | Hermes's permission requests open a dialog. Closing it, stopping, or the agent exiting all answer "cancelled". |
| **Setup and health** | Settings → Hermes Agent finds the executable, runs `hermes doctor`, `hermes status` and `hermes update`, and opens `hermes setup` / `hermes model` in a terminal. Settings → Configuration shows `hermes config show` (API keys are never displayed) and changes a setting with `hermes config set`. |
| **Local models** | Settings → Model Provider (also offered right after an install, and when Hermes has no provider) finds Ollama, LM Studio, a llama.cpp server or any OpenAI-compatible URL, checks that it lists models, and points Hermes at the one you pick: no account, no key. |
| **Config changes you can undo** | Every Hermes setting Consiglio changes is shown first as setting / current value / new value, and nothing is written until you confirm. Before writing, `config.yaml` is copied to `config.yaml.consiglio-bak-YYYYMMDD-HHMMSS`. **Config Backups…** (Hermes menu, Settings → Configuration) lists those copies and restores one byte for byte, after its own confirm, saving the current file first. Hermes's own wizards (`hermes setup`, `hermes model`) are backed up the same way before they open. |
| **Appearance** | Light, dark and system themes, interface zoom, adjustable text sizes, and a keyboard shortcut for every common action. Settings changes are staged: theme, size and text sizes preview live, Save persists them and Cancel reverts the preview. |
| **Settings Save / Cancel** | Settings dialog edits a staged draft across Appearance (theme, interface size, text sizes, Restore Defaults, Check spelling), Hermes Agent (executable override, Reconnect automatically) and Connection (active host and host profiles). Save applies all staged changes in one batch with one config-history backup gate/commit; it is disabled while unchanged. Cancel, Esc and the window close button revert all staged edits and live previews and write nothing, asking first when there are unsaved changes (default: Cancel). Command/action buttons on the pages (Session options, updates/doctor/wizards, Model Provider “Use This Model”, Configuration Set, Config Versions Snapshot/Restore, Local Model actions) keep their own confirmations and run immediately — see [Settings: staged vs immediate](#settings-staged-vs-immediate). |

## Settings: staged vs immediate

Settings uses an explicit **Save / Cancel** footer for settings edits. The content of the dialog is a draft: nothing is written to `QSettings` (`Consiglio.ini`), Hermes config or the config-history repository until **Save**.

**Staged — applied by Save, discarded by Cancel/Esc/X**

- **Appearance:** theme (System/Light/Dark), interface size, conversation/reasoning/tool text sizes, **Restore Defaults**, and the **Check spelling** toggle. Theme, interface scale and text sizes preview live while editing; Cancel/Esc/X restores the previously applied appearance and writes nothing. **Restore Defaults** stages 100% size and 16/15/13 px text defaults; it does not change the theme and only persists on Save.
- **Hermes Agent:** the executable override and **Reconnect automatically**. Changing the override only takes effect after Save and the next agent restart; **Detect Hermes again…** is an immediate action with its own setup dialog.
- **Connection:** the active host and host profile edits (Add Host…, Remove, destination, SSH options, launcher). **Test** is a read-only immediate SSH probe of the typed destination; it never saves. Host profile edits and active-host changes are persisted together on Save, with no extra config-history commits.
- **Dirty state:** Save is disabled when there are no changes. The footer shows “No unsaved changes” / “● Unsaved changes”. Cancel, Esc and closing the window with the X button all ask for confirmation when dirty (buttons **Cancel** / **Discard Changes**, default Cancel); **Discard Changes** reverts staged controls and live previews and writes nothing.
- **Save:** one backup gate (`ConfigHistory::settingsAboutToChange`) covers all changed keys, writes the changed settings, and records **one** grouped config-history commit (for example `Consiglio settings saved: appearance/theme -> dark, fonts/chat -> 21, hosts profiles/active -> host01`). If the backup is blocked, the save is refused, live previews and controls revert to the persisted state, and nothing is written. Saved values survive dialog reopen and app restart.

**Immediate actions — not queued by Save (they keep their own confirm flows)**

- **Session:** Hermes session config options (model, reasoning, approvals, modes) apply immediately to the running session over ACP; they are session state, not persisted settings.
- **Hermes Agent actions:** Restart Agent, Check for Updates, Update Hermes… (confirm + backup first), Run Doctor, Status, Configure Provider… / Choose Default Model… / Setup Wizard… (backup + terminal), Detect Hermes again….
- **Model Provider:** Detect/Check/Recent servers/Check Current are immediate probes; **Use This Model** runs immediately after its current/new-value confirmation and Hermes config backup (remembered endpoints persist as checked/applied). It is not staged by the dialog's Save.
- **Configuration:** Refresh / Open config.yaml / Backups… (restore has its own confirm) and **Set** (`hermes config set`, shown with current→new value and confirmation, config backed up first) execute immediately.
- **Config Versions:** Refresh, Snapshot, Open Folder and **Restore…** execute immediately; Restore names the commit/date/files, defaults to Cancel and snapshots the current state first so it can be undone. Automatic snapshot-on-startup and backup-before-write remain in force; secrets (`.env`, `auth.json`, sessions, `state.db`, etc.) stay excluded from history.
- **Local Model:** Install Model…, Start, Stop, Use with Hermes (probe + confirm) and Remove (confirm) act on the local server immediately.

`--sandbox` isolates all of this: QSettings, the config-history repository and remembered endpoints live under the sandbox config directory and Hermes config under the sandbox `HERMES_HOME`.

## Start Here

### 1. Download Consiglio · Hermes

The [releases page](https://github.com/rickenator/Consiglio/releases/latest) has **two** apps, and their filenames look alike. GitHub lists them alphabetically, so the classic Electron packages appear first.

> [!IMPORTANT]
> **Want the native Hermes client shown in the screenshots at the top of this README?** The filename must contain **`Consiglio-Hermes-`**.
>
> Files named only `Consiglio-<version>-…` (no `Hermes`) are the **classic Electron app**. They wrap Codex and other CLIs and **do not run Hermes**. They are still published so those features stay available; they are not the new Hermes client.

The current Latest release is [v0.2.3](https://github.com/rickenator/Consiglio/releases/tag/v0.2.3).

| Your computer | Native Hermes client (**recommended**) | Classic Electron app (Codex and other CLIs) |
| --- | --- | --- |
| Debian / Ubuntu 24.04+ x64 | `Consiglio-Hermes-0.2.3-linux-amd64.deb` | `Consiglio-0.2.3-linux-amd64.deb` |
| Other Linux x64 | `Consiglio-Hermes-0.2.3-linux-x86_64.AppImage` | `Consiglio-0.2.3-linux-x86_64.AppImage` |
| macOS Apple Silicon | `Consiglio-Hermes-0.2.3-mac-arm64.dmg` | `Consiglio-0.2.3-mac-arm64.dmg` |
| macOS Intel | `Consiglio-Hermes-0.2.3-mac-x64.dmg` | `Consiglio-0.2.3-mac-x64.dmg` |
| Windows x64 | `Consiglio-Hermes-0.2.3-win-x64.zip` (run `ConsiglioHermes.exe`) | `Consiglio-0.2.3-windows-x64-setup.exe` or the portable `.exe` |

On Debian or Ubuntu, install the Hermes client with `sudo apt install ./Consiglio-Hermes-*.deb`. The AppImage is `chmod +x` and run (Qt is bundled; the `.deb` uses the system Qt 5).

The macOS and Windows builds are not code-signed yet. On macOS, right-click the app and choose **Open** the first time (or run `xattr -dr com.apple.quarantine "/Applications/Consiglio Hermes.app"`); on Windows, SmartScreen asks you to confirm.

Every file in a release is listed in `SHA256SUMS.txt`. Releases built by GitHub Actions also include a provenance attestation ([verifying a download](docs/RELEASING.md#verify-a-downloaded-release)).

None of the Hermes-client packages installs, updates or touches Hermes Agent: the `.deb` has no install scripts, and the AppImage, `.dmg` and `.zip` are just the app.

### 2. First launch: your existing Hermes is kept as it is

On first launch Consiglio looks for Hermes without changing anything: `$HERMES_BIN`, then `PATH`, then the standard install folders, and the Hermes data folder (`$HERMES_HOME`, or `~/.hermes`; `%LOCALAPPDATA%\hermes` on Windows). It shows what it found (version, executable, data folder, whether there is a config, API keys, sessions and skills; key files are never read) and asks:

- **Use this Hermes as it is** (the default). Consiglio doesn't modify, update, reinstall or migrate it, and doesn't pin its path or version, so `hermes update` keeps working.
- **Use a different hermes executable.** Only the path you pick is stored.
- **Install a separate, fresh copy** (Linux and macOS). The official installer runs in its own folder with its own home, so your existing Hermes, its launcher in `~/.local/bin` and your shell profile are left alone. Consiglio then runs that copy with its own `HERMES_HOME`. (Not offered on Windows, where the official installer always edits the user `PATH`.)

If no Hermes is found, Consiglio offers to install it with the official installer, or to skip for now (it asks again on the next launch while no Hermes is found). Before anything runs it shows the command and asks you to confirm. It checks for `curl` and `git` first and, if one is missing, says which command installs it on your system. With a terminal emulator available, the installer opens in it so you can answer its setup questions, and Consiglio continues once the installer has finished successfully. Without one, it runs inside Consiglio with its output shown live, `--non-interactive`, with a Cancel button. A failed install is reported with the reason and a **Try again** button.

Consiglio never installs over an existing Hermes. If it finds your Hermes data (config, keys, sessions, skills or login) but no executable, it offers to point at an executable or to install a separate copy, never to rerun the installer on that data. Leftovers of an unfinished install (a `~/.hermes` folder with none of those in it) don't count, so a retry can finish the job. **Settings → Hermes Agent → Detect Hermes again…** brings the dialog back.

### 3. Install Hermes Agent yourself (optional)

If you prefer, use the official installer before launching Consiglio ([Hermes installation docs](https://hermes-agent.nousresearch.com/docs/getting-started/installation)):

```bash
# Linux, macOS, WSL2
curl -fsSL https://hermes-agent.nousresearch.com/install.sh | bash
```

```powershell
# Windows (PowerShell)
iex (irm https://hermes-agent.nousresearch.com/install.ps1)
```

Then choose a model provider and check the install:

```bash
hermes setup      # full setup wizard (or: hermes model)
hermes doctor
```

Consiglio uses whatever provider and model Hermes is configured with. It doesn't pin a Hermes version: it was developed against Hermes v0.23.3, is tested with v1.0.4 (what the official installer shipped in December 2026), and works out what each version supports when it connects.

#### Build from source

The native client needs CMake 3.16+, a C++17 compiler and Qt 5 (Core, Gui, Widgets, Svg, Test). On Debian or Ubuntu:

```bash
sudo apt install build-essential cmake qtbase5-dev libqt5svg5-dev
git clone https://github.com/rickenator/Consiglio.git
cd Consiglio
cmake -S src-hermes -B src-hermes/build
cmake --build src-hermes/build -j
src-hermes/build/ConsiglioHermes
```

On macOS, install `cmake` and `qt@5` with Homebrew and add `-DCMAKE_PREFIX_PATH="$(brew --prefix qt@5)"` to the first `cmake` command. On Windows, use Qt 5.15 for MSVC and Visual Studio 2019 or newer. `src-hermes/packaging/package.sh` builds the same packages as a release. Tests and the screenshot tours are described in [`src-hermes/README.md`](src-hermes/README.md).

### How Consiglio finds Hermes

The executable is looked up every time the agent starts, in this order:

1. a path set in Settings → Hermes Agent (or in first-run setup), or passed as `--hermes <path>`;
2. a separate copy you installed from first-run setup;
3. `$HERMES_BIN`;
4. `PATH`;
5. the standard install locations: `~/.local/bin`, the official installer's own launcher in `~/.hermes/hermes-agent/.hermes/bin` (or under `$HERMES_HOME`), `/usr/local/bin`, `/opt/homebrew/bin`, `~/bin`, and the older `~/.hermes/hermes-agent/venv/bin` (on Windows, `%LOCALAPPDATA%\hermes\bin`).

So an app opened from a desktop launcher still finds a Hermes installed in `~/.local/bin`, even when its `PATH` is shorter than a terminal's.

### Hermes updates itself

Hermes updates with `hermes update`, or from **Hermes → Check for Updates** in Consiglio. Consiglio never pins a Hermes path or version:

- it negotiates capabilities from each agent's `initialize` response and ignores protocol fields and methods it doesn't know;
- the command list is fetched again from the running Hermes and cached per Hermes version, so new commands appear and removed ones disappear;
- if the agent exits (for example during an update), an in-flight turn is reported as failed rather than replayed, and Consiglio relaunches the agent and reopens the active session. **Hermes → Restart Agent** (Ctrl+Shift+R) does the same on demand, which is how you pick up an update applied while the agent was idle.

Saved sessions live in Hermes's own store (`~/.hermes/state.db`) and survive updates and restarts.

## Testing safely

Consiglio's session list comes from Hermes's own store (`$HERMES_HOME/state.db`, usually `~/.hermes/state.db`). If you have been using Hermes for a while, those conversations will appear when you open the native client — Consiglio does not keep a second copy, and it does not write to that database.

To try the client without touching your real Hermes environment or Consiglio settings:

```bash
ConsiglioHermes --sandbox
# or a specific folder:
ConsiglioHermes --sandbox=$HOME/tmp/consiglio-sandbox
# same thing via the environment:
CONSIGLIO_SANDBOX=1 ConsiglioHermes
```

Sandbox mode points Consiglio's settings and `HERMES_HOME` at a throwaway folder (by default under your user cache: `consiglio-sandbox`). It never reads or writes `~/.hermes`, your usual config, or your shell profile. A **Sandbox** badge in the status bar shows that it is on.

You can also point at a copy of Hermes, or a disposable data dir, without the full sandbox:

```bash
HERMES_BIN=/path/to/hermes HERMES_HOME=/tmp/hermes-test ConsiglioHermes
# or:
ConsiglioHermes --hermes /path/to/hermes
```

For a complete wall around the app, run it in a container or VM with the official Linux packages (the `.deb` or the AppImage) and do not mount your real `~/.hermes`.

## Everyday Workflow

1. Launch `ConsiglioHermes` and pick a workspace folder (File → Choose Workspace Folder, Ctrl+O).
2. Type a request and press Enter. Shift+Enter adds a newline; `/` completes commands.
3. Watch reasoning, tool calls and the status bar (model, context, timer, tokens) while Hermes works. Stop with Ctrl+.
4. Answer approval dialogs when Hermes asks before running something.
5. Change the model, reasoning or approval mode from the toolbar, or run any command from the Hermes menu or the palette (Ctrl+K).
6. Resume any earlier session from **Recent Sessions**.

| Action | Shortcut |
| --- | --- |
| New session | Ctrl+N |
| Command palette | Ctrl+K |
| Stop response | Ctrl+. |
| End session | Ctrl+Shift+W |
| Choose workspace folder | Ctrl+O |
| Toggle sidebar | Ctrl+B |
| Focus message box | Ctrl+L |
| Settings | Ctrl+, |
| Restart Hermes Agent | Ctrl+Shift+R |
| Zoom in / out / reset | Ctrl+= / Ctrl+- / Ctrl+0 |
| Keyboard shortcuts | Ctrl+/ |

## Architecture

```text
Consiglio
├── src-hermes/                     Consiglio · Hermes: native Qt 5 client for Hermes Agent (primary)
│   ├── src/acpclient.*             ACP client for `hermes acp` (JSON-RPC over stdio)
│   ├── src/commandcatalog.*        slash-command discovery, cached per Hermes version
│   ├── src/hermescli.*             executable resolution, doctor/status/update/config
│   ├── src/mainwindow.* …          menus, palette, chat, sidebar, settings, themes
│   └── tests/                      fake ACP agent, real /commands fixtures, offscreen UI tests
├── src-qt/                         earlier Qt client: one-shot Hermes and other agent sessions
├── src/ (+ bin/consiglio)          Electron app for other CLI agents (legacy, see below)
└── mobile/                         Android/iOS companion for the Electron app
```

Consiglio · Hermes starts `hermes acp` as a child process with an argument list, never through a shell. It talks newline-delimited JSON-RPC over that process's stdin and stdout. It advertises no file-system or terminal capabilities to the agent and answers any agent request it doesn't implement with a JSON-RPC "method not found" error. Hermes runs the tools; Consiglio displays them and relays approvals.

## FAQ

**Do I need Node.js, Python or another agent CLI?** Not for Consiglio · Hermes. You need Hermes Agent, which brings its own runtime, and Qt 5 to build the client. The other agent CLIs are only used by the legacy Electron app.

**Which model does it use?** Whichever one Hermes is configured with (`hermes model`, or the toolbar model picker). Consiglio doesn't store provider keys for Hermes; they stay in Hermes's own `~/.hermes/.env`.

**Does it work after `hermes update`?** Yes. See [Hermes updates itself](#hermes-updates-itself).

**A command I just got from an update is missing.** Use **Hermes → Refresh Command List**. If the agent was running during the update, restart it first (Ctrl+Shift+R).

**Nothing happens when I send a prompt.** Check the status bar, then run `hermes doctor` and `hermes status` (both are also under Settings → Hermes Agent). A missing or misconfigured provider is the usual cause: run `hermes setup`.

**Where are the downloads?** On the [releases page](https://github.com/rickenator/Consiglio/releases/latest). The filename must contain **`Consiglio-Hermes-`** for the native Hermes client shown in the screenshots (see [Download](#1-download-consiglio--hermes)). Files named only `Consiglio-<version>-…` (no `Hermes`) are the [classic Electron app](#optional-and-legacy-backends); they do not run Hermes.

**Will Consiglio change my existing Hermes setup?** No. It detects Hermes read-only and, by default, uses it as it is. It only runs an installer when you choose one in first-run setup, and writing into an existing Hermes data folder needs an explicit tick-box. **Settings → Hermes Agent → Update Hermes…** identifies the existing executable, version, data folder and config/keys/sessions first, defaults to Cancel, and backs up `config.yaml` and `.env` before running `hermes update` only after you explicitly confirm.

## Optional And Legacy Backends

> [!NOTE]
> Everything in this section is about the **Electron app** (`src/`, the `Consiglio-<version>-*` packages on the releases page) and the earlier **Qt client** (`src-qt/`). These are still in the repository and still work, but they are no longer the primary way to use Consiglio. The Electron app does not run Hermes; it runs the Codex CLI, plus preview adapters for other coding-agent CLIs.

### Qt client with one-shot Hermes (`src-qt`)

`src-qt` (Qt 5 with Network, Concurrent and Sql, plus Python 3) can run Hermes sessions with `hermes chat -q` / `hermes chat --resume <id> -q`, along with Codex, Ollama and remote llama.cpp sessions. One-shot Hermes turns have no approval channel back to Consiglio. Hermes applies its own `approvals.*` policy, which denies dangerous commands in one-shot mode by default. For interactive approvals, use Consiglio · Hermes.

```bash
cmake -S src-qt -B src-qt/build && cmake --build src-qt/build -j && src-qt/build/Consiglio
```

### Electron app (Codex CLI)

The Electron app wraps the Codex CLI: persistent tasks that reconnect at startup, a workspace file browser, encrypted secrets for providers and MCP servers, and a mobile companion.

#### Download

These are the **classic Electron** packages. Their filenames start with `Consiglio-<version>-` and do **not** contain `Hermes`. They are not the native Hermes client (that one is `Consiglio-Hermes-*`; see [Download Consiglio · Hermes](#1-download-consiglio--hermes)).

| Platform | Recommended package | Alternative |
| --- | --- | --- |
| Linux x64 | `Consiglio-<version>-linux-amd64.deb` | `Consiglio-<version>-linux-x86_64.AppImage` |
| Windows x64 | `Consiglio-<version>-windows-x64-setup.exe` | `Consiglio-<version>-windows-x64-portable.exe` |
| macOS Apple Silicon or Intel | `Consiglio-<version>-mac-arm64.dmg` or `…-mac-x64.dmg` | the matching `.zip` |

From the [releases page](https://github.com/rickenator/Consiglio/releases/latest). Every change is type-checked, tested, built and packaged on Linux, Windows and macOS.

Supported platforms: Linux x64 (Debian/Ubuntu `.deb`, or the AppImage elsewhere), Windows 10 or 11 x64, and macOS 12 Monterey or newer on Intel or Apple Silicon.

#### From source

Requires Node.js 22+ and npm:

```bash
npm install
npm run dev:all        # run the app
npm run verify         # typecheck, tests, build
```

`bin/consiglio` is a Linux/macOS launcher that builds the checkout and opens the Electron app (`ln -sf "$PWD/bin/consiglio" ~/bin/consiglio`). A packaged clean install creates a writable `Consiglio Workspace` folder in Documents, or in application data if Documents is protected.

#### Codex and Open Interpreter front ends

- **Finding Codex.** The app searches `CODEX_BIN`, `PATH`, npm's Windows shim directory and common macOS/Linux CLI locations, so it still finds Codex when launched from Finder, Launchpad or the Start menu.
- **Installing missing front ends.** If Codex or Open Interpreter is missing at startup, the app installs it into its own application-data folder on Linux, macOS and Windows. Codex comes from npm (`npm install --prefix …`); Open Interpreter goes into an isolated Python venv. This needs npm, or Python 3.10–3.12, respectively. A valid `CODEX_BIN` or `OI_BIN` you set yourself is kept.
- **Preview adapters.** Aider, Claude Code, Gemini, Copilot and Amazon Q adapters exist in `src/main/adapters/` as preview integrations. See [Release Readiness](docs/RELEASE_READINESS.md).

#### Provider setup

On a clean install, the Electron app checks providers before creating the first task:

1. It prefers running llama.cpp or Ollama servers, including compatible endpoints found on the computer's local IPv4 networks. You confirm a discovered endpoint before any prompt is sent to it.
2. A signed-in Codex CLI can be used for the Codex account route (Codex, GPT-5.6).
3. If nothing usable responds, it shows a first-run setup screen instead of creating a broken conversation.

The conversation header and sidebar always show where prompts are going: provider, model, and endpoint or Codex account route. For remote llama.cpp, give the endpoint (for example `http://192.168.1.50:8081`) and model under **Providers**. The server must support the Responses API shape Codex expects; the placeholder API key `llama.cpp` can be replaced if the server needs authentication.

#### Recovery

Task state is written to the user-data directory as work happens. Conversation and activity history, the Codex thread ID, repository and branch, provider/model/endpoint, creation time and the unsent draft all survive a restart. If shutdown interrupts a response, **Continue task** resumes the same Codex thread. Reconnecting a task reuses its session id, so history, subscriptions and the mobile view stay attached.

#### API keys and MCP

Open **Secrets** to add credentials. Values are encrypted with Electron `safeStorage`, the secrets file is readable only by the current OS user, and saved values are never sent back to the renderer. Provider keys under **Providers** use the same encryption. Storage is refused when Linux offers only the insecure `basic_text` fallback. Each credential can be scoped to all providers, Codex/OpenAI tasks, or local and LAN tasks, and it applies to the next turn.

Reference a saved variable from `~/.codex/config.toml`. The **MCP config** button copies these patterns with the right variable name:

```toml
[mcp_servers.example]            # STDIO
command = "example-mcp"
env_vars = ["EXAMPLE_API_KEY"]

[mcp_servers.example_http]       # Streamable HTTP
url = "https://example.com/mcp"
bearer_token_env_var = "EXAMPLE_API_KEY"
```

Local llama.cpp and LAN sessions use isolated Codex profiles by default, so the normal MCP server list stays out of them. If MCP can't see a key, check three things: the credential is enabled, the server references the exact variable, and the task uses a profile that includes that server. Then reconnect the task.

#### Approvals

Command approval requests show the command and affected paths and route desktop and mobile decisions back to the waiting agent. Codex `exec --json` turns don't emit approval requests.

#### Android and iOS companion

The Capacitor client in [`mobile/`](mobile/) connects to a deliberately narrow bridge hosted by the Electron app. It can view sessions and timelines, send prompts, reconnect or stop tasks, and approve or reject pending commands. It cannot read secrets, change providers, browse arbitrary files or run arbitrary bridge commands. The bridge is off by default and binds only to loopback; put it behind an authenticated HTTPS tunnel or reverse proxy. See [Mobile Companion](docs/MOBILE.md).

#### Packaging and releases

`npm run package:host` builds native packages for the current OS (`package:linux`, `package:win`, `package:mac`). Pushing a version tag that matches `package.json`, or running the **Release Consiglio** workflow, publishes a release only after every platform package passes validation. Each release includes `SHA256SUMS.txt`, an SPDX SBOM and a Sigstore-backed attestation. Signed releases need macOS Developer ID signing and notarization and Windows Authenticode signing. A tag push fails closed without them; a manual run can explicitly opt in to unsigned macOS and Windows packages. See [Releasing Consiglio](docs/RELEASING.md).

#### Electron architecture

```text
src/main.ts                     Electron main process: agent runner, persistence
src/main/adapters/              Codex adapter (used) and preview adapters
src/main/startup-bootstrap.ts   Codex / Open Interpreter installation into user data
src/main/app-protocol.ts        bounded renderer protocol and path validation
src/preload.ts                  narrow contextBridge API
src/App.tsx, src/features/      React UI: task rail, timeline, files, secrets, mobile pairing
```

The renderer never launches commands or reads credentials. The main process owns subprocesses, file access, persistence, provider setup and encryption. Packaged builds serve the UI through a private secure protocol, and Electron fuses disable Run-as-Node, Node option injection, command-line inspection and loading code from outside the ASAR bundle. macOS and Windows also enforce ASAR integrity.

## Design Rule

Consiglio must not become a toy abstraction over the agent. Every visual action should map to something you can inspect: an agent command, a protocol message, a file operation or a setting. Errors stay selectable and copyable, so failures can be debugged from evidence rather than hidden behind generic UI states.

## License

Copyright 2026 Rick Goldberg, Aniviza LLC Productions.

Licensed under the [Apache License 2.0](LICENSE). See [NOTICE](NOTICE) for attribution information.
