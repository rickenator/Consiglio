# Consiglio · Hermes (`src-hermes`)

A native Qt 5 desktop client for [Hermes Agent](https://github.com/NousResearch/hermes-agent),
driven over the Agent Client Protocol (`hermes acp`: newline-delimited JSON-RPC on stdio).
It streams answers, reasoning, tool calls, context usage and slash commands, lists and
resumes saved Hermes sessions, and shows Hermes's permission prompts as approval dialogs.

This is Consiglio's primary client. The Electron app in `src/` and the earlier Qt client in
`src-qt/` are optional, legacy backends; see the top-level [README](../README.md#optional-and-legacy-backends).

## Download

Prebuilt packages are on the [releases page](https://github.com/rickenator/Consiglio/releases/latest)
as `Consiglio-Hermes-<version>-*`: `.deb` and `.AppImage` for Linux x64, `.dmg` for macOS
(Apple Silicon and Intel) and a portable `.zip` for Windows x64. See the top-level
[README](../README.md#1-download-consiglio--hermes) for which to pick.

## First-run setup (an existing Hermes is preserved)

`HermesSetupDialog` runs before the main window on first launch (and from
**Settings → Hermes Agent → Detect Hermes again…**). `HermesSetup::detect()` is read-only: it
checks `$HERMES_BIN`, `PATH` and the standard folders, runs `hermes --version`, and looks at the
data folder (`$HERMES_HOME`, `%LOCALAPPDATA%\hermes`, `~/.hermes`) for `config.yaml`, `.env`
(presence only; never read), sessions, skills and the `hermes-agent` checkout.

| Found | Default | Other choices |
| --- | --- | --- |
| an executable | **Use this Hermes as it is**: nothing stored, pinned or changed | a different executable; a separate copy |
| data but no executable | a different executable | a separate copy (never the installer over that data) |
| nothing, or only leftovers of an unfinished install | the official installer, after a confirm: in a terminal when there is one, else in-app (`--non-interactive`, live output, Cancel) | a different executable; **Skip for now** (asks again next launch) |

"Data" means `config.yaml`, `.env`, `state.db`, `sessions/`, `skills/` or `auth.json`. The install
scripts check for `curl` and `git` first and refuse to run if any Hermes is already there (exit 3).
A terminal run writes its exit status to a file the dialog watches, so a failure shows its reason
and **Try again**, and Hermes is only taken once the installer has finished.

A separate copy (Linux and macOS) runs the official `install.sh` with `HOME` and
`HERMES_HOME` pointed into its own folder, so it can't touch `~/.hermes`, `~/.local/bin/hermes`
or shell profiles; the client then launches it with that `HERMES_HOME`. Windows doesn't offer
it because `install.ps1` always edits the user `PATH`. Choices are stored in `QSettings`
(`hermes/setupChoice`, `hermes/separateRoot`, and `hermes/executable` only when you pick a path).
The packages themselves (the `.deb` has no maintainer scripts) never install or change Hermes.

`setuptour` renders the dialog offscreen:
`QT_QPA_PLATFORM=offscreen ./setuptour --out DIR [--theme light|dark] [--real]`
(`--real` adds the two screens for the Hermes really installed on this machine, detected read-only).

### Updating Hermes (an existing environment is protected)

**Settings → Hermes Agent → Update Hermes…** first detects the existing environment read-only
and shows what it will modify: the executable path, its reported version, the data folder and
whether `config.yaml`, `.env` (API keys) and `state.db` (sessions) exist. The dialog warns that
`hermes update` may replace the checkout, virtual environment and installed dependencies (and
that custom changes or extra packages may be lost), defaults to **Cancel**, and only runs the
update after an explicit confirmation. Before updating it backs up `config.yaml` and `.env` to
`<HERMES_HOME>/consiglio-backups/` under one timestamp and reports the backup in the output
pane; if that backup fails the update is cancelled. Fresh installs and separate copies keep
their existing guards: `HermesSetupDialog` never offers `InstallIntoExistingData`, the install
scripts refuse to run over an existing Hermes, and a separate copy refuses a folder that already
holds one.

### API keys and provider: shown, then asked about

When an existing environment has API keys or provider settings, the setup dialog shows the
key variable **names** from `.env` and the process environment (values are never read into the
result, shown or logged) together with `model.provider`, `model.default` and `model.base_url`
from `config.yaml`. It then asks whether to include them:

- **Use this Hermes as it is**: its keys and provider stay in place; nothing is copied or changed.
- **Install a separate copy**: off by default; when ticked, `.env` is copied into the copy's
  `HERMES_HOME` (mode 0600) and the three `model.*` keys are written with the copy's own
  `hermes config set` after the install.
- **Fresh install with API-key variables exported**: ticked = inherited; unticked = those
  variable names are removed from every Hermes process Consiglio starts.

### Connecting a model: the probe runs by itself and scans the LAN

After an install the connect-a-model dialog opens by itself (and the "Hermes has no model
yet" banner opens it too). The probe runs on open with no click: it checks Ollama, LM Studio,
llama.cpp and the common 8000/8081/8084 ports on this computer **and sweeps the attached LAN
subnets** (one /24 per interface; a TCP connect sweep first, then `GET /v1/models`), and fills
the model list from the best answer. Probing does not need Hermes installed — only applying
the setting does. When the server is Ollama, `GET /api/ps` supplies the model that is actually
loaded (and the context it runs with): loaded models are listed first and selected by default,
so a fresh session uses the warm model instead of waiting on a cold load.

## Testing safely

`ConsiglioHermes --sandbox` (or `CONSIGLIO_SANDBOX=1`, or `--sandbox=DIR`) runs the client
against a throwaway folder for both Consiglio settings and `HERMES_HOME`. It does not read
or write `~/.hermes`; Hermes child processes get `HOME` inside the sandbox too, so launcher
shims Hermes writes stay there instead of the real `~/.local/bin`. A **Sandbox** badge is
shown in the status bar. `HERMES_BIN` / `HERMES_HOME` and `--hermes` also work for a lighter
override. See the top-level [README](../README.md#testing-safely).

The session sidebar lists **current** Hermes sessions from `$HERMES_HOME/state.db` (and
from `session/list`), newest first, read-only. It is not a separate Consiglio transcript
store.

## Prerequisites (building from source)

- **Hermes Agent**, installed with its official installer
  (`curl -fsSL https://hermes-agent.nousresearch.com/install.sh | bash` on Linux, macOS and WSL2;
  `iex (irm https://hermes-agent.nousresearch.com/install.ps1)` on Windows). Then configure a
  provider with `hermes setup` or `hermes model`, and check it with `hermes doctor`.
- **CMake 3.16+, a C++17 compiler and Qt 5** (Core, Gui, Widgets, Svg, Network, Test). On Debian/Ubuntu: `sudo apt install build-essential cmake qtbase5-dev libqt5svg5-dev`.
  On macOS: `brew install cmake qt@5`, then pass `-DCMAKE_PREFIX_PATH="$(brew --prefix qt@5)"`
  to CMake. On Windows: Qt 5.15 for MSVC and Visual Studio 2019+. CI builds and tests it on
  Linux, Windows, macOS Intel and Apple Silicon.
- `python3` only for the test suites, which use a scripted fake agent.

Run it with `src-hermes/build/ConsiglioHermes [--hermes /path/to/hermes]`.

## Build and test

```sh
cmake -S src-hermes -B src-hermes/build
cmake --build src-hermes/build -j
cd src-hermes/build && QT_QPA_PLATFORM=offscreen ctest --output-on-failure
```

`build/` is ignored (`src-hermes/.gitignore`). Six suites run under `ctest` (on Windows,
`ctest -LE posix` skips the two that drive the fake agent through a POSIX shell wrapper):

- `test_acpclient` drives a scripted ACP agent
(`tests/fake_hermes_acp.py`, needs `python3`) through request-vs-response handling, the
permission round-trip, error recovery, protocol drift and the update-and-restart path. The
live test against a real `hermes` runs only when one is on `PATH`.
- `test_commandcatalog` parses real `/commands` pages captured from Hermes v0.23.3
  (`tests/data/`), and covers merging, removal after an update, the per-version cache,
  `hermes config show` and secret masking.
- `test_mainwindow` runs the window offscreen against the fake agent. It checks that every
  discovered command is in the menus and palette, that a command added by an update
  appears, that every control has a tooltip and accessible name, that `/goal` is handled
  like any other command, the config pickers, Stop and the disconnected state, and
  multi-session tabs: background streaming, preserved transcripts/drafts, per-tab
  session ids and config pickers, resuming from the rail, busy-close confirmation,
  tab shortcuts and background permission routing, renaming through `/title`,
  tab tooltips/status descriptions, and persisted open tabs across restarts.
- `test_hermessetup` builds a fake `HOME` and checks detection order (`HERMES_BIN`, `PATH`,
  standard folders), that detection is read-only, that an existing Hermes is offered first and
  **Use as it is** leaves every file, `HERMES_HOME` and the stored path untouched, that the
  installer only runs when chosen, the consent box for existing data, the separate copy's
  isolation, and that Windows doesn't offer one.
- `test_sessioncatalog` parses `session/list` under camelCase, snake_case and Unix
  timestamps, sorts newest-first, follows a paged list in the ACP suite, and checks that
  a read-only look at `state.db` adds current Hermes sessions without writing the file.
- `test_appsandbox` checks `--sandbox` / `CONSIGLIO_SANDBOX` parsing and that activation
  never touches a planted real `~/.hermes`.

`packaging/package.sh <linux|mac|win> <arch> <out>` builds the release packages
(CPack `.deb`, linuxdeploy AppImage, macdeployqt `.dmg`, windeployqt `.zip`).

`uitour` is a screenshot tour, not a test:
`QT_QPA_PLATFORM=offscreen ./uitour --out DIR [--theme light|dark] [--real]`. Without
`--real` it uses the fake agent; the tour includes `two-tabs`, `two-tabs-switch`,
`tabs-context-menu` and `tab-rename-dialog` screens. `--size WxH` sets the main
window size (default 1280x820). With `--real` it uses the `hermes` on `PATH`, which
needs a configured model provider.

## The interface

```
 menu bar: File · Session · Hermes · View · Help
 toolbar:  sidebar · new · model ▾ · reasoning ▾ · approvals ▾ ……………  Commands  ⚙
 left rail: workspace, New Session, current and recent sessions (filterable)
 centre:   session tabs (● title ×  …  +) · banner · conversation · empty state · composer ("/" completes commands)
 status:   ● state · Hermes version … model · context bar · turn timer · tokens
```

- **Session tabs.** The strip under the toolbar lists your open Hermes sessions,
  one per tab (with a small "Sessions" caption and a **+** button). Each tab is its
  own Hermes session with its own `hermes acp` process and conversation pane. A
  tab shows its Hermes session title once one is set, or **New session** before
  that. Rename a tab by double-clicking it or right-clicking → **Rename…**; this
  opens the real `/title` command dialog prefilled with the current title and
  updates the tab when Hermes reports the new title. Tab tooltips and accessible
  descriptions say what the tab is (`Open session: <title> · <cwd> — click to
  switch, × to close`), and the status dot names its state (Working / Needs
  approval / Error / Idle, with the failure detail on the tooltip). A turn that
  fails marks its tab's dot and the status bar as an error until the next turn
  starts or the error is dismissed; a failure in a background tab also shows a
  toast and keeps its error dot. Hidden tabs stay mounted: a background tab keeps streaming,
  and switching back preserves its transcript, scroll position, composer draft
  and any turn in flight. **New Session** (Ctrl+N), the tab strip's **+** and
  Ctrl+T open a new tab (a fresh window's first empty tab is reused for the first
  session); resuming a saved session from the rail or File → Recent Sessions opens
  it in a new tab, or switches to its tab if that Hermes session id is already open.
  Open tab session ids (in order) and the active tab are remembered in settings
  (`tabs/open`, `tabs/active`) and restored on the next launch after the client
  connects. Restore is lazy: the whole tab strip (titles, folders, active tab)
  is rebuilt from saved metadata immediately, but only the active restored tab
  starts a Hermes ACP process at launch; each background restored tab spawns
  and resumes its session when first selected (closing it before that spawns
  nothing). Ids Hermes no longer knows are dropped when their tab is restored,
  an empty "New session" tab is never saved, and a restore never fights a
  session the user already started. When more tabs are open than fit, the strip
  scrolls to keep the active tab in view (the mouse wheel scrolls it too).
  Closing the last tab closes the window. A busy tab asks before closing/stopping.
  Right-clicking a tab offers Rename… / Close / Close Other Tabs / Close All Tabs;
  the active tab has an accent border. The toolbar's config
  pickers and the status bar follow the active tab; approval prompts from a
  background tab are routed to that tab's agent and mark its dot.

- **Every Hermes command is reachable in three ways:** from the menus, from the
  **command palette** (Ctrl+K, fuzzy search over names, aliases and descriptions) and
  from the composer (type `/`).
  - The **Hermes** menu has one submenu per group: Model & Behavior; Tools, Skills &
    Memory; Planning & Automation (`/goal`, `/loop`, `/heartbeat`, `/plan`…); Info &
    Diagnostics; Gateway & Account; Skills; More.
  - Session commands (`/undo`, `/retry`, `/compress`, `/branch`…) are also listed
    in the **Session** menu.
  - No command gets special treatment. `/goal` is handled the same way as the rest.
  - A command with fixed choices (`[on|off|status]`) gets a submenu with those choices.
  - A command that takes text opens a small form that shows the exact command line
    before it runs.
  - Typing `/` in the composer opens the palette with the slash kept, so a full
    command line with arguments (for example `/title Design review`) filters to
    that command and offers a **Run /title Design review** entry on Enter. Esc
    puts the typed line back in the composer.
- **Quote transcript text into a reply:** select any text in the conversation
  (a user bubble, Hermes answer, reasoning or tool output) and a compact action
  bubble appears next to the selection — **Add to chat** and **Copy**. It stays
  on-screen and clear of the selected text, and dismisses on click-away, Esc or
  scrolling. **Add to chat** puts the selection in a removable quote block above
  the composer attributed to its source (`From you`, `From assistant`,
  `From thinking`, `From tool output`); a new quote replaces the old one. The
  block is cleared when its × is clicked or Esc is pressed in an idle composer.
  Sending includes the quote as a Markdown blockquote prefixed with its
  attribution, followed by the user's own text (`> From assistant:\n> quoted
  text\n\nfollow-up`), so the agent receives the real context in the prompt.
  **Copy** copies the selection without dropping the transcript selection or
  focus. Selecting inside the composer itself never opens the bubble. Blockquote
  context is ordinary prompt text: slash commands still work normally, and a
  quote can be sent with or without a follow-up.
- **Clickable links in the transcript:** markdown links (`http`, `https`,
  `mailto`) in Hermes replies and reasoning render accented and underlined.
  Hovering shows a pointing-hand cursor and the URL tooltip; a plain left click
  opens the URL in the system default browser. Dragging to select text never
  opens a link, so selection and the quote bubble keep working. Right-clicking
  a link opens a link menu — **Open Link in Browser**, **Copy Link Address**
  (with a brief "Link copied" confirmation), **Add link to chat** (puts the
  link in the removable quote block, attributed as `Link`, above the composer),
  plus **Copy** for a current text selection. Unsafe schemes (`javascript:`,
  `data:`, `file:`, etc.) are never opened externally; their Open action is
  disabled.
- **Session settings** that Hermes reports as ACP `configOptions` (model, reasoning
  effort, approval policy, plus anything a future Hermes adds) become toolbar pickers.
  They are also listed under Settings → Session. When the window is narrow, the
  secondary pickers step out of the toolbar first.
- **Provider selection: Session vs Hermes default.** Every surface labels its scope:
  - **Session** — the front toolbar model picker and the `/model` dialog default
    change only the active tab's ACP session model (next turn). The surfaces use
    explicit scope labels: **Model for this session (this tab)** vs **Hermes default
    for new sessions**. The picker's accessible name/tooltip says `Model for this
    session (this tab): …` and includes `this session only · Hermes default: …`;
    plain selection never rewrites `config.yaml` or creates a Config Versions
    commit. Each tab keeps its own session model; switching tabs updates the picker
    and status bar without background tabs overwriting the active tab. The toolbar
    dropdown has a separate **Set as Hermes default for new sessions…** action that
    opens the same confirmation/backup path as other global writes. In `/model`,
    tick **Make this the Hermes default for new sessions (updates config.yaml)** to
    persist through Consiglio's confirm + config backup + Config Versions path (the
    dialog switches this tab's session model and applies the global default; it no
    longer relies on a Hermes `/model --global` slash command); leaving it unticked
    is session-only.
  - **Hermes default for new sessions** — `Use This Model` (Model Provider /
    Configure Provider), Settings → Local Model → **Use with Hermes**, Settings →
    Configuration → Set for `model.provider` / `model.base_url` / `model.default` /
    `model.context_length`, and Config Versions restore all change the Hermes
    default in `config.yaml`. They share one consequence: confirm (`Change Hermes
    default model?`, with `Applies to: Hermes default for new sessions.` and
    `Current session: stays on X / will switch to Y` matching whether Hermes is
    busy or connected+idle), back up `config.yaml`, record the change in Config
    Versions history, update every panel's `Hermes default for new sessions:
    <model> at <url>` display and Recent servers live, and start a new session with
    the new model when connected and idle. If a turn is busy, the default is saved
    but applies to the next session; the current session keeps its model until it
    finishes. Canceling any confirm (or a blocked backup) writes nothing and leaves
    the previous default and active session model in place. Configure Provider and
    Settings → Model Provider share the same panel/state and live-sync while both
    are open; Configure Provider and Settings show the Hermes-default line in
    Settings → Hermes Agent.
  - **Config consistency warning** — if `config.yaml` has a `model.default` that
    the configured provider/base_url does not offer — detected from a
    `custom_providers` `models:`/`model:` list, from another provider's model list,
    or from a `model_aliases` entry that resolves to a different endpoint — every
    provider surface and Settings show a clear non-blocking `Hermes config
    mismatch` warning (with `warning only (nothing is blocked)`); applying a
    confirmed global default is still allowed.
  - **Canonical identity** — choices are shown as `Provider · Model @ endpoint` with raw
    `provider:model` / `custom:<name>:<model>` ids and alias resolution in the tooltip.
    Parsing understands Hermes `custom_providers` names (including dotted or colon
    names), `model_aliases`, grouped ACP choices and URL endpoints; equivalent
    provider/model/endpoint entries are de-duplicated.
  - **Discovery agrees with configuration** — Local Model / Model Provider scans list
    live Found servers (labelled `Found by scan` with the scan scope: this computer +
    local network), Recent/Check Current always includes Hermes's default endpoint
    even when unreachable (badged `Hermes default for new sessions`), manual URL
    Check works, and selecting any found/current server fills a canonical ModelRef
    whose Apply uses the same confirm/backup/history path. A manual server URL or
    model choice is preserved when a scan refreshes or finishes; picking a found
    server explicitly still switches to it.
  - **Remote Hermes host** — when Hermes runs on another host, the local config-writing
    provider panels say the provider and configuration live on that host, disable local
    writes, and do not touch this machine's `config.yaml`; the ACP session picker still
    works against the remote model inventory. Switching hosts refreshes scope/state and
    switching back restores the local behavior.
  - **Failures are explicit** — unreachable/401/no-models/invalid URL/below-64K
    context/permission denied or cancelled/blocked backup roll the optimistic UI back,
    keep the previous model/default active, and show one clear message; disabled
    actions explain why (including tooltips). Warnings for a model below Hermes's
    64,000-token minimum are consistent across panels, and applying one is refused
    without writing.
  - API keys and other secrets stay in Hermes's own environment; they are never
    displayed, written by these panels, or included in Config Versions history.
- **Setup and configuration** are under Settings → Hermes Agent and Settings →
  Configuration:
  - executable resolution;
  - health and updates (`hermes doctor`, `hermes status`, `hermes update --check`, `hermes update`);
  - provider setup (`hermes setup`, `hermes model`, run in a terminal);
  - Model Provider (`Connect a Local Model`) scans this computer and one `/24` per
    attached LAN interface over the usual local-LLM ports (`11434`, `1234`, `8080`,
    `8000`, `8081`, `8084`, `8888`, `11435`) with a bounded sweep, streams progress and
    results as they arrive (loopback first), accepts a custom `host:port` or URL, and
    keeps a short list of recent servers plus Hermes's currently configured endpoint so
    it stays selectable even when the scan can't reach it. After Detect, every found
    server is listed in the **Found servers** selector (URL + model count; servers that
    answered with no models loaded say so; `Found by scan` labels state the scan scope).
    Picking one fills the URL, MODEL dropdown,
    context lengths/warning and enables **Use This Model** for that server's models;
    the default prefers Hermes's current endpoint when found, otherwise the first
    server that listed models, and detected servers also join Recent servers. The page
    is the **Hermes default for new sessions** surface: its current line reads
    `Hermes default for new sessions: <model> at <url>`, and Use This Model confirms,
    backs up and records the write in Config Versions before propagating the new default
    everywhere; a config mismatch warning is shown when `model.default` and the
    configured provider/base_url disagree;
  - Local Model: **Use with Hermes** sets the Hermes default (`model.provider`,
    `model.base_url`, `model.default`, `model.context_length`) through the same
    confirm/backup/history/propagation path and shows the live Hermes-default line;
  - Config Versions: Refresh, Snapshot, Open Folder and Restore… are immediate actions
    (Restore asks first, names the commit/date/files, defaults to Cancel and snapshots
    the current state so it can be undone); the action row stays visible/clickable at
    compact sizes and high zoom. Restoring a version restores Hermes's config and
    therefore the Hermes default for new sessions (with the same propagation), not just
    the open tab's session model;
  - Settings uses a staged draft with a **sticky Save/Cancel footer** and scrollable
    pages: the dialog fits 720x480 and 640x480 screens (and high zoom) without clipping
    the footer or overlapping content;
  - updates;
  - `hermes config show` rendered as sections, and `hermes config set` (changing a
    `model.*` key updates the Hermes default for new sessions everywhere).
  API keys are never displayed and never enter Config Versions.
- Light, dark and system themes, Ctrl+= / Ctrl+- zoom, and a shortcut on every common
  action. Every control has a tooltip and an accessible name.

### Keyboard shortcuts

| Action | Shortcut |
| --- | --- |
| New Session (new tab) | Ctrl+N |
| New Tab | Ctrl+T |
| Close Tab | Ctrl+W |
| Rename tab | Double-click the tab, or right-click → Rename… |
| Next / previous tab | Ctrl+Tab / Ctrl+Shift+Tab |
| Jump to tab 1…9 | Ctrl+1 … Ctrl+9 |
| Command palette | Ctrl+K (also Ctrl+Shift+P) |
| Stop response | Ctrl+Period or Esc |
| End session | Ctrl+Shift+W |
| Focus message box | Ctrl+L |
| Toggle sidebar / files | Ctrl+B / Ctrl+Shift+E |
| Settings | Ctrl+, |
| Restart agent | Ctrl+Shift+R |
| Keyboard shortcuts list | Ctrl+/ |
| Zoom in / out / reset | Ctrl+= / Ctrl+- / Ctrl+0 |

### Commands come from Hermes, not from this repo

The command list is discovered from the running agent every time:

1. The ACP `available_commands_update` list.
2. Hermes's own paged registry. `/commands 1…N` is run quietly in the background and
   never shown in the chat; Hermes answers registry commands without a model turn.

The result is cached per Hermes version, so the menus are populated at the next launch
before discovery finishes. A version change, or **Hermes → Refresh Command List**,
re-runs discovery. After a `hermes update`, new commands appear and removed ones
disappear. Only presentation is static: group, icon and friendly label for known
names. An unknown command still appears, under **More**, with a generic icon and a
label derived from its name.

## Hermes updates itself — how the client copes

`hermes update` swaps the install (a git checkout under `~/.hermes/hermes-agent`) behind a
stable launcher on `PATH` (usually `~/.local/bin/hermes`), re-exposes that launcher, and
restarts the gateways it owns. A `hermes acp` process that was already running keeps the old
code until it exits, and work interrupted by a restart is not replayed. Saved sessions live in
`~/.hermes/state.db` and survive restarts. The client is built around that:

- **No pinned path or version.** The executable is resolved on every launch: an explicit
  path, else `$HERMES_BIN`, else `PATH`, else the standard install locations
  (`~/.local/bin`, `~/.hermes/hermes-agent/.hermes/bin`, `/usr/local/bin`, `/opt/homebrew/bin`,
  `~/bin`, and the older `~/.hermes/hermes-agent/venv/bin`). Nothing about a particular version is stored.
- **Negotiated, not assumed.** `initialize` offers ACP v1, `clientInfo` and no client-side
  `fs`/`terminal` methods. The client records whatever `protocolVersion`, `agentInfo` and
  `agentCapabilities` the agent returns. It lists sessions only when
  `sessionCapabilities.list` is advertised, and it resumes with `session/resume` when
  advertised, falling back to `session/load`. Agents that predate `sessionCapabilities` get
  the legacy calls, and a "method not found" reply is treated as "no sessions".
- **Drift-tolerant.** Unknown notifications, `sessionUpdate` kinds, fields and capabilities
  are ignored. Agent→client requests are told apart from responses by their `method`, never
  by the id. Unsupported agent requests get a JSON-RPC `-32601` reply instead of silence.
  Permission options are shown exactly as the agent sends them, and their ids are echoed back
  verbatim.
- **Restart after exit.** If the agent exits on its own (for example during an update), an
  in-flight turn is reported as failed and not replayed. The client then relaunches with
  backoff (re-resolving the executable), renegotiates, reports a version change, and re-opens
  the active session. **Hermes → Restart Agent** (Ctrl+Shift+R) does the same on demand, which is how
  you pick up an update applied while the agent was idle.
