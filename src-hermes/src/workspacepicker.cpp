#include "workspacepicker.h"

#include "locations.h"
#include "localprovider.h"
#include "remotemount.h"
#include "theme.h"
#include "uiutil.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHostInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QProcess>
#include <QPushButton>
#include <QSpinBox>
#include <QStyle>
#include <QVBoxLayout>

namespace {
QString prettyPath(const QString &base, const QString &path) {
    if (base == QDir::homePath() && path.startsWith(base))
        return QStringLiteral("~") + path.mid(base.size());
    return path;
}
}  // namespace

// ─── ConnectDialog ────────────────────────────────────────────────────────

ConnectDialog::ConnectDialog(QWidget *parent) : QDialog(parent) {
    setObjectName(QStringLiteral("connectDialog"));
    setWindowTitle(tr("Connect to server"));
    setMinimumWidth(Theme::instance().px(460));

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(Theme::instance().px(18), Theme::instance().px(16),
                              Theme::instance().px(18), Theme::instance().px(14));
    outer->setSpacing(Theme::instance().px(10));

    auto *title = new QLabel(tr("SSH / SFTP over sshfs"), this);
    title->setProperty("role", "heading");
    outer->addWidget(title);

    auto *form = new QFormLayout();
    form->setSpacing(Theme::instance().px(8));
    m_host = new QLineEdit(this);
    m_host->setObjectName(QStringLiteral("connectHost"));
    m_host->setPlaceholderText(tr("hostname, IP, or SSH alias"));
    m_user = new QLineEdit(this);
    m_user->setObjectName(QStringLiteral("connectUser"));
    m_user->setPlaceholderText(tr("optional user (defaults to yours)"));
    m_port = new QSpinBox(this);
    m_port->setObjectName(QStringLiteral("connectPort"));
    m_port->setRange(1, 65535);
    m_port->setValue(22);
    m_path = new QLineEdit(this);
    m_path->setObjectName(QStringLiteral("connectPath"));
    m_path->setText(QStringLiteral("/"));
    m_save = new QCheckBox(tr("Save to Bookmarks"), this);
    m_save->setObjectName(QStringLiteral("connectSave"));
    m_save->setChecked(true);

    auto *hostRow = new QWidget(this);
    auto *hl = new QHBoxLayout(hostRow);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(Theme::instance().px(6));
    hl->addWidget(m_host, 1);
    hl->addWidget(m_port);
    form->addRow(tr("Host"), hostRow);
    form->addRow(tr("User"), m_user);
    form->addRow(tr("Remote path"), m_path);

    // Optional LAN discovery: only on explicit click, only TCP SSH banners.
    auto *scanRow = new QWidget(this);
    auto *scanLayout = new QVBoxLayout(scanRow);
    scanLayout->setContentsMargins(0, 0, 0, 0);
    scanLayout->setSpacing(Theme::instance().px(4));
    auto *scanLine = new QHBoxLayout();
    scanLine->setContentsMargins(0, 0, 0, 0);
    scanLine->setSpacing(Theme::instance().px(6));
    m_scan = new QPushButton(tr("Scan local network"), scanRow);
    m_scan->setObjectName(QStringLiteral("connectScan"));
    ui::describe(m_scan, tr("Scan local network"),
                 tr("Probe this computer's local network for SSH servers on ports 22 and 2222"));
    scanLine->addWidget(m_scan);
    m_scanStatus = new QLabel(tr("Optional: find SSH servers on your local network."), scanRow);
    m_scanStatus->setObjectName(QStringLiteral("connectScanStatus"));
    m_scanStatus->setProperty("role", "faint");
    m_scanStatus->setWordWrap(true);
    scanLine->addWidget(m_scanStatus, 1);
    scanLayout->addLayout(scanLine);
    m_foundHosts = new QComboBox(scanRow);
    m_foundHosts->setObjectName(QStringLiteral("connectFoundHosts"));
    ui::describe(m_foundHosts, tr("Found SSH servers"),
                 tr("SSH servers found on the local network; choose one to fill Host and Port"));
    m_foundHosts->setVisible(false);
    scanLayout->addWidget(m_foundHosts);
    form->addRow(QString(), scanRow);

    form->addRow(QString(), m_save);
    outer->addLayout(form);
    connect(m_scan, &QPushButton::clicked, this, &ConnectDialog::scanLocalNetwork);
    connect(m_foundHosts, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
        const QString endpoint = m_foundHosts->itemData(idx).toString();
        if (endpoint.isEmpty()) return;
        QString host = endpoint;
        int port = 22;
        const int colon = endpoint.lastIndexOf(QLatin1Char(':'));
        if (colon > 0) {
            bool ok = false;
            const int parsed = endpoint.mid(colon + 1).toInt(&ok);
            if (ok && parsed > 0 && parsed <= 65535) {
                port = parsed;
                host = endpoint.left(colon);
            }
        }
        m_host->setText(host);
        m_port->setValue(port);
        m_scanStatus->setText(tr("Selected %1 on port %2.").arg(host).arg(port));
    });

    auto *hint = new QLabel(tr("sshfs connects in batch mode, so it needs a key: run `ssh-copy-id host` once. "
                               "Mounts are user-space and live under Consiglio’s own data directory."),
                           this);
    hint->setProperty("role", "faint");
    hint->setWordWrap(true);
    outer->addWidget(hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Connect"));
    connect(buttons, &QDialogButtonBox::accepted, this, &ConnectDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &ConnectDialog::reject);
    outer->addWidget(buttons);

    ui::describe(m_host, tr("Server host"), tr("SSH host name, address, or alias from ~/.ssh/config"));
    ui::describe(m_user, tr("SSH user"), tr("Optional user name; leave blank to use your own"));
    ui::describe(m_port, tr("SSH port"), tr("SSH port, 22 by default"));
    ui::describe(m_path, tr("Remote path"), tr("Folder to mount from the server"));
}

void ConnectDialog::setScanTargetsForTests(const QStringList &hosts, const QList<quint16> &ports) {
    m_scanHostsOverride = hosts;
    m_scanPortsOverride = ports;
}

void ConnectDialog::scanLocalNetwork() {
    if (m_scanning) return;
    m_scanning = true;
    m_scan->setEnabled(false);
    m_scanStatus->setText(tr("Scanning local network for SSH servers…"));
    m_foundHosts->clear();
    m_foundHosts->setVisible(false);
    const QStringList hosts = m_scanHostsOverride.isEmpty() ? LocalProvider::lanHosts()
                                                             : m_scanHostsOverride;
    const QList<quint16> ports = m_scanPortsOverride.isEmpty()
                                     ? QList<quint16>{22, 2222}
                                     : m_scanPortsOverride;
    Locations::scanSshHosts(hosts, ports, this, [this](const QStringList &found) {
        m_scanning = false;
        m_scan->setEnabled(true);
        m_scan->setText(tr("Scan again"));
        if (found.isEmpty()) {
            m_scanStatus->setText(tr("No SSH servers found on the local network."));
            return;
        }
        m_scanStatus->setText(tr("Found %1 SSH server(s). Choose one or type a host.").arg(found.size()));
        for (const QString &endpoint : found) m_foundHosts->addItem(endpoint, endpoint);
        m_foundHosts->setVisible(true);
    });
}

void ConnectDialog::accept() {
    const QString host = m_host->text().trimmed();
    if (host.isEmpty()) {
        m_host->setFocus();
        return;
    }
    const QString user = m_user->text().trimmed();
    QString dest = host;
    if (!user.isEmpty() && !host.contains(QLatin1Char('@'))) dest = user + QLatin1Char('@') + host;
    Spec s;
    s.destination = dest;
    s.remotePath = m_path->text().trimmed().isEmpty() ? QStringLiteral("/") : m_path->text().trimmed();
    if (m_port->value() != 22) s.options = QStringLiteral("-p %1").arg(m_port->value());
    s.saveBookmark = m_save->isChecked();
    s.label = dest + QLatin1Char(':') + s.remotePath;
    m_spec = s;
    QDialog::accept();
}

// ─── WorkspacePicker ──────────────────────────────────────────────────────

WorkspacePicker::WorkspacePicker(const HostProfile &host, const QString &currentPath, QWidget *parent)
    : QDialog(parent), m_host(host) {
    setObjectName(QStringLiteral("workspacePicker"));
    setWindowTitle(tr("Choose Workspace"));
    setMinimumSize(Theme::instance().px(760), Theme::instance().px(460));
    auto *t = &Theme::instance();

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(t->px(16), t->px(14), t->px(16), t->px(12));
    outer->setSpacing(t->px(8));

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(tr("Workspace"), this);
    title->setProperty("role", "heading");
    auto *hostBadge = new QLabel(
        host.isLocal() ? tr("Hermes · This machine") : tr("Hermes · %1").arg(host.displayName()), this);
    hostBadge->setProperty("role", "badge");
    hostBadge->setObjectName(QStringLiteral("pickerHostBadge"));
    hostBadge->setAccessibleName(tr("Active Hermes host: %1").arg(host.displayName()));
    header->addWidget(title);
    header->addStretch(1);
    header->addWidget(hostBadge);
    outer->addLayout(header);

    auto *body = new QHBoxLayout();
    body->setSpacing(t->px(10));

    m_locations = new QListWidget(this);
    m_locations->setObjectName(QStringLiteral("pickerLocations"));
    m_locations->setAccessibleName(tr("Locations"));
    m_locations->setIconSize(QSize(t->px(16), t->px(16)));
    m_locations->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_locations->setTextElideMode(Qt::ElideMiddle);
    m_locations->setMinimumWidth(t->px(280));
    m_locations->setMaximumWidth(t->px(330));
    body->addWidget(m_locations, 0);

    auto *right = new QVBoxLayout();
    right->setSpacing(t->px(6));
    m_pathLabel = new QLabel(this);
    m_pathLabel->setProperty("role", "faint");
    m_pathLabel->setObjectName(QStringLiteral("pickerPathLabel"));
    m_pathLabel->setWordWrap(true);
    right->addWidget(m_pathLabel);

    m_pathEdit = new QLineEdit(this);
    m_pathEdit->setObjectName(QStringLiteral("pickerPathEdit"));
    m_pathEdit->setPlaceholderText(tr("Type a path on this location and press Enter"));
    ui::describe(m_pathEdit, tr("Workspace path"), tr("Folder to use as the workspace"));
    right->addWidget(m_pathEdit);

    m_entries = new QListWidget(this);
    m_entries->setObjectName(QStringLiteral("pickerEntries"));
    m_entries->setAccessibleName(tr("Folders"));
    m_entries->setIconSize(QSize(t->px(16), t->px(16)));
    right->addWidget(m_entries, 1);

    m_message = new QLabel(this);
    m_message->setObjectName(QStringLiteral("pickerMessage"));
    m_message->setWordWrap(true);
    m_message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    right->addWidget(m_message);

    auto *rowButtons = new QHBoxLayout();
    m_up = new QPushButton(tr("Up"), this);
    m_up->setObjectName(QStringLiteral("pickerUp"));
    m_up->setIcon(t->icon(QStringLiteral("arrow-up")));
    m_switch = new QPushButton(tr("Switch Hermes connection to This machine"), this);
    m_switch->setObjectName(QStringLiteral("pickerSwitchLocal"));
    m_switch->setVisible(false);
    m_shareFleet = new QPushButton(tr("Share on fleet share"), this);
    m_shareFleet->setObjectName(QStringLiteral("pickerShareFleet"));
    m_shareFleet->setToolTip(tr("Copy this folder to the fleet-wide share (visible to every Hermes host)"));
    m_shareFleet->setVisible(false);
    m_choose = new QPushButton(tr("Use This Folder"), this);
    m_choose->setObjectName(QStringLiteral("pickerChoose"));
    m_choose->setProperty("role", "primary");
    rowButtons->addWidget(m_up);
    rowButtons->addWidget(m_switch);
    rowButtons->addWidget(m_shareFleet);
    rowButtons->addStretch(1);
    rowButtons->addWidget(m_choose);
    right->addLayout(rowButtons);

    auto *cancel = new QPushButton(tr("Cancel"), this);
    cancel->setProperty("role", "ghost");
    rowButtons->addWidget(cancel);

    body->addLayout(right, 1);
    outer->addLayout(body, 1);

    buildLocations();

    connect(m_locations, &QListWidget::currentRowChanged, this, &WorkspacePicker::onLocationChanged);
    connect(m_entries, &QListWidget::itemDoubleClicked, this, &WorkspacePicker::onEntryActivated);
    connect(m_entries, &QListWidget::itemActivated, this, &WorkspacePicker::onEntryActivated);
    connect(m_up, &QPushButton::clicked, this, [this]() {
        if (m_currentRemote) {
            if (!m_remoteCurrent.isEmpty() && m_remoteCurrent != QStringLiteral("/")
                && m_localCurrent != m_localRoot) {
                goToPath(QDir(m_remoteCurrent).filePath(QStringLiteral("..")));
            }
        } else {
            QDir d(m_localCurrent);
            if (d.cdUp()) browseLocal(d.absolutePath());
        }
    });
    connect(m_choose, &QPushButton::clicked, this, &WorkspacePicker::chooseCurrent);
    connect(cancel, &QPushButton::clicked, this, &WorkspacePicker::reject);
    connect(m_switch, &QPushButton::clicked, this, &WorkspacePicker::acceptSwitchToLocal);
    connect(m_shareFleet, &QPushButton::clicked, this, &WorkspacePicker::shareCurrentOnFleet);
    connect(m_pathEdit, &QLineEdit::returnPressed, this, [this]() {
        const QString typed = m_pathEdit->text().trimmed();
        if (!typed.isEmpty()) goToPath(typed);
    });

    // Preselect a local place by default (no network mount just from opening
    // the picker). If the current path is a remote folder on the active host,
    // select that Hermes host so the picker opens where the session works.
    int selectRow = 0;
    for (int i = 0; i < m_locationsData.size(); ++i) {
        if (m_locationsData.at(i).kind == QLatin1String("place")) { selectRow = i; break; }
    }
    if (!m_host.isLocal() && !currentPath.trimmed().isEmpty()
        && !currentPath.startsWith(QLatin1String("/home/"))) {
        for (int i = 0; i < m_locationsData.size(); ++i) {
            const Location &loc = m_locationsData.at(i);
            if (loc.kind == QLatin1String("hermes") && loc.active) { selectRow = i; break; }
        }
    }
    if (m_locationsData.isEmpty()) {
        setMessage(tr("No locations found."), true);
        return;
    }
    m_locations->setCurrentRow(selectRow);
    if (!currentPath.trimmed().isEmpty()) {
        const Location &loc = m_locationsData.at(selectRow);
        if (!loc.remote && QDir(currentPath).exists()) browseLocal(QDir::cleanPath(currentPath));
    }
}

QStringList WorkspacePicker::locationLabels() const {
    QStringList out;
    for (const Location &l : m_locationsData)
        out << l.label + (l.badge.isEmpty() ? QString() : QStringLiteral(" — ") + l.badge);
    return out;
}

void WorkspacePicker::buildLocations() {
    m_locations->clear();
    m_locationsData = Locations::discover(m_host.id);
    auto &t = Theme::instance();
    const auto &tk = t.tokens();
    QString lastSection;
    auto sectionOf = [](const Location &l) {
        if (l.kind == QLatin1String("place") || l.kind == QLatin1String("fleet")) return QStringLiteral("Places");
        if (l.kind == QLatin1String("device")) return QStringLiteral("Devices");
        if (l.kind == QLatin1String("hermes") || l.kind == QLatin1String("ssh")) return QStringLiteral("Hosts");
        if (l.kind == QLatin1String("fstab") || l.kind == QLatin1String("mount")) return QStringLiteral("Mounts & Shares");
        if (l.kind == QLatin1String("connect")) return QStringLiteral("Connect");
        if (l.kind == QLatin1String("bookmark")) return QStringLiteral("Bookmarks");
        return QString();
    };
    for (const Location &loc : m_locationsData) {
        const QString sec = sectionOf(loc);
        if (!sec.isEmpty() && sec != lastSection) {
            auto *header = new QListWidgetItem(sec.toUpper(), m_locations);
            header->setFlags(Qt::NoItemFlags);
            QFont f = header->font();
            f.setBold(true);
            f.setPixelSize(t.px(10));
            header->setFont(f);
            header->setForeground(tk.textFaint);
            header->setSizeHint(QSize(10, t.px(26)));
            lastSection = sec;
        }
        const QString label = loc.badge.isEmpty() ? loc.label
                                                  : loc.label + QStringLiteral(" · ") + loc.badge;
        auto *item = new QListWidgetItem(label, m_locations);
        item->setData(Locations::KindRole, loc.kind);
        item->setData(Locations::PathRole, loc.path);
        item->setData(Locations::DestinationRole, loc.destination);
        item->setData(Locations::HostIdRole, loc.hostId);
        item->setData(Locations::BadgeRole, loc.badge);
        item->setData(Locations::RemoteRole, loc.remote);
        item->setData(Locations::MountedRole, loc.mounted);
        item->setData(Locations::ActiveRole, loc.active);
        item->setData(Locations::LocationIdRole, loc.id);
        item->setData(Locations::DetailRole, loc.detail);
        item->setData(Locations::OptionsRole, loc.options);
        item->setData(Locations::LocalPathRole, loc.localPath);
        item->setToolTip(loc.detail);
        item->setData(Qt::AccessibleTextRole,
                      tr("%1, %2").arg(loc.label, loc.badge.isEmpty() ? tr("location") : loc.badge));
        if (loc.kind == QLatin1String("connect")) item->setIcon(t.icon(QStringLiteral("network")));
        else if (loc.kind == QLatin1String("place") || loc.kind == QLatin1String("bookmark"))
            item->setIcon(t.icon(loc.kind == QLatin1String("bookmark") ? QStringLiteral("network")
                                                                        : QStringLiteral("folder")));
        else if (loc.kind == QLatin1String("hermes") && loc.local)
            item->setIcon(t.icon(QStringLiteral("monitor")));
        else if (loc.kind == QLatin1String("hermes") || loc.kind == QLatin1String("ssh"))
            item->setIcon(t.icon(QStringLiteral("network")));
        else if (loc.kind == QLatin1String("device")) item->setIcon(t.icon(QStringLiteral("plug")));
        else item->setIcon(t.icon(QStringLiteral("folder-open")));
        QFont f = item->font();
        if (loc.active) f.setBold(true);
        item->setFont(f);
    }
}

void WorkspacePicker::selectLocationById(const QString &id) {
    for (int i = 0; i < m_locations->count(); ++i) {
        if (m_locations->item(i)->data(Locations::LocationIdRole).toString() == id) {
            m_locations->setCurrentRow(i);
            return;
        }
    }
}

void WorkspacePicker::onLocationChanged(int row) {
    if (row < 0) return;
    QListWidgetItem *item = m_locations->item(row);
    if (!item || item->flags() == Qt::NoItemFlags) return;
    if (item->data(Locations::KindRole).toString() == QLatin1String("connect")) {
        // Put the selection back on a real entry before opening the dialog.
        openConnectDialog();
        return;
    }
    Location loc;
    loc.id = item->data(Locations::LocationIdRole).toString();
    loc.kind = item->data(Locations::KindRole).toString();
    loc.label = item->text().section(QStringLiteral(" · "), 0, 0);
    loc.path = item->data(Locations::PathRole).toString();
    loc.destination = item->data(Locations::DestinationRole).toString();
    loc.hostId = item->data(Locations::HostIdRole).toString();
    loc.badge = item->data(Locations::BadgeRole).toString();
    loc.remote = item->data(Locations::RemoteRole).toBool();
    loc.mounted = item->data(Locations::MountedRole).toBool();
    loc.options = item->data(Locations::OptionsRole).toString();
    loc.detail = item->data(Locations::DetailRole).toString();
    showLocation(loc);
}

void WorkspacePicker::openConnectDialog() {
    ConnectDialog dlg(this);
    if (dlg.exec() == QDialog::Accepted) {
        const ConnectDialog::Spec s = dlg.spec();
        MountResult m = RemoteMount::mount(s.destination, QProcess::splitCommand(s.options), s.remotePath);
        if (!m.ok) {
            setMessage(m.error, true);
        } else {
            if (s.saveBookmark)
                Locations::addBookmark({s.label, s.destination, s.remotePath, s.options});
        }
    }
    buildLocations();
    for (int i = 0; i < m_locationsData.size(); ++i) {
        if (m_locationsData.at(i).kind == QLatin1String("hermes") && m_locationsData.at(i).active) {
            m_locations->setCurrentRow(i);
            return;
        }
    }
}

void WorkspacePicker::showLocation(const Location &loc) {
    m_current = loc;
    m_mountFailed = false;
    m_failMessage.clear();
    m_message->clear();
    m_switch->setVisible(false);
    m_shareFleet->setVisible(false);
    m_choose->setEnabled(true);
    m_entries->clear();

    if (loc.kind == QLatin1String("hermes") && loc.local) {
        m_currentRemote = false;
        browseLocal(loc.path.isEmpty() ? QDir::homePath() : loc.path);
        return;
    }
    if (loc.kind == QLatin1String("place") || loc.kind == QLatin1String("device")
        || loc.kind == QLatin1String("fleet") || loc.kind == QLatin1String("mount")
        || loc.kind == QLatin1String("fstab")) {
        if (loc.kind == QLatin1String("fstab") && !loc.mounted && !loc.remote) {
            m_currentRemote = false;
            m_localRoot.clear();
            m_remoteRoot.clear();
            m_localCurrent = loc.path;
            m_pathLabel->setText(loc.path);
            m_pathEdit->setText(loc.path);
            m_message->setProperty("role", "warning");
            m_message->setText(tr("%1 is not mounted. Mount it from your system (fstab entry) to browse it here. %2")
                                   .arg(loc.path, loc.detail));
            return;
        }
        if (loc.remote && loc.kind != QLatin1String("mount")) {
            // sshfs fstab entry: mount via the sshfs anchor. Already-mounted
            // sshfs mount rows are local mount points and browse directly.
            const QString dest = loc.destination;
            const QString remote = loc.path;
            const QStringList opts = QProcess::splitCommand(loc.options);
            MountResult m = RemoteMount::mount(dest, opts, remote);
            if (!m.ok) {
                m_currentRemote = true;
                m_mountFailed = true;
                m_failMessage = m.error;
                m_remoteCurrent = remote;
                m_remoteRoot = remote;
                m_localRoot.clear();
                m_localCurrent.clear();
                m_pathLabel->setText(QStringLiteral("%1:%2").arg(dest, remote));
                setMessage(m.error, true);
                m_choose->setEnabled(false);
                return;
            }
            m_currentRemote = true;
            m_localRoot = m.localPath;
            m_remoteRoot = remote;
            m_localCurrent = m.localPath;
            m_remoteCurrent = remote;
            browseLocal(m.localPath);
            return;
        }
        m_currentRemote = false;
        m_localRoot.clear();
        m_remoteRoot.clear();
        browseLocal(loc.path);
        return;
    }
    // Remote host / SSH alias / bookmark: browse it over sshfs.
    const QString dest = loc.destination.trimmed();
    const QString remote = loc.path.isEmpty() ? QStringLiteral("/") : loc.path;
    if (dest.isEmpty()) {
        m_currentRemote = true;
        m_mountFailed = true;
        m_failMessage = tr("That host has no SSH destination.");
        m_entries->clear();
        setMessage(m_failMessage, true);
        m_choose->setEnabled(false);
        return;
    }
    const QStringList opts = QProcess::splitCommand(loc.options);
    m_currentRemote = true;
    m_remoteRoot = remote;
    m_remoteCurrent = remote;
    m_pathLabel->setText(QStringLiteral("%1:%2").arg(dest, remote));
    MountResult m = RemoteMount::mount(dest, opts, remote);
    if (!m.ok) {
        m_mountFailed = true;
        m_failMessage = m.error;
        m_localRoot.clear();
        m_localCurrent.clear();
        m_entries->clear();
        setMessage(m.error, true);
        m_choose->setEnabled(false);
        return;
    }
    m_localRoot = m.localPath;
    m_localCurrent = m.localPath;
    browseLocal(m.localPath);
}

void WorkspacePicker::browseLocal(const QString &dir) {
    if (m_mountFailed) {
        setMessage(m_failMessage, true);
        return;
    }
    const QString clean = QDir::cleanPath(dir);
    if (!QDir(clean).exists()) {
        setMessage(tr("%1 doesn’t exist.").arg(clean), true);
        m_entries->clear();
        return;
    }
    m_localCurrent = clean;
    m_entries->clear();
    if (m_currentRemote && !m_localRoot.isEmpty()) {
        const QString rel = QDir(m_localRoot).relativeFilePath(clean);
        m_remoteCurrent = rel.isEmpty() || rel == QLatin1String(".")
                              ? m_remoteRoot
                              : QDir(m_remoteRoot).filePath(rel);
    }
    const QString shown = m_currentRemote ? m_remoteCurrent : clean;
    m_pathLabel->setText(m_currentRemote
                             ? tr("Remote folder on %1 — %2 (mounted over sshfs)")
                                   .arg(m_current.destination, shown)
                             : (m_current.label.isEmpty()
                                    ? shown
                                    : tr("%1 — %2").arg(m_current.label, shown)));
    m_pathEdit->setText(shown);

    // ".." unless clamped at the location root (a remote mount never escapes
    // above its mount point into local app data).
    const bool atRoot = m_currentRemote ? clean == QDir::cleanPath(m_localRoot)
                                        : (m_current.kind == QLatin1String("place")
                                           && m_current.path == QLatin1String("/"));
    if (!atRoot) {
        auto *up = new QListWidgetItem(QStringLiteral(".."), m_entries);
        up->setData(Qt::UserRole, QStringLiteral(".."));
        up->setIcon(Theme::instance().icon(QStringLiteral("arrow-up")));
        up->setToolTip(tr("Parent folder"));
    }
    const auto entries = QDir(clean).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &info : entries) {
        if (info.fileName().startsWith(QLatin1Char('.'))) continue;
        auto *item = new QListWidgetItem(info.fileName() + QLatin1Char('/'), m_entries);
        item->setData(Qt::UserRole, info.absoluteFilePath());
        item->setIcon(Theme::instance().icon(QStringLiteral("folder"), Theme::instance().tokens().accent));
        item->setToolTip(m_currentRemote ? info.fileName() : info.absoluteFilePath());
    }
    if (m_entries->count() > 0 && !m_entries->currentItem()) m_entries->setCurrentRow(0);
    updateAffinityHint();
}

void WorkspacePicker::onEntryActivated(QListWidgetItem *item) {
    if (!item) return;
    if (item->data(Qt::UserRole).toString() == QLatin1String("..")) {
        if (m_currentRemote) {
            if (m_localCurrent == QDir::cleanPath(m_localRoot)) return;
            QDir d(m_localCurrent);
            if (d.cdUp() && QDir::cleanPath(d.absolutePath()).startsWith(QDir::cleanPath(m_localRoot)))
                browseLocal(d.absolutePath());
        } else {
            QDir d(m_localCurrent);
            if (d.cdUp()) browseLocal(d.absolutePath());
        }
        return;
    }
    const QString local = item->data(Qt::UserRole).toString();
    if (QFileInfo(local).isDir()) browseLocal(local);
}

QString WorkspacePicker::currentPath() const {
    return m_currentRemote ? m_remoteCurrent : m_localCurrent;
}

bool WorkspacePicker::goToPath(const QString &path) {
    if (m_mountFailed) return false;
    if (!m_currentRemote) {
        const QString clean = QDir::cleanPath(path);
        if (!QDir(clean).exists()) {
            setMessage(tr("%1 doesn’t exist.").arg(clean), true);
            return false;
        }
        browseLocal(clean);
        return true;
    }
    // Remote: map the remote path to the local mount root.
    if (m_localRoot.isEmpty()) return false;
    QString clean = QDir::cleanPath(path.trimmed());
    if (clean.isEmpty() || clean == QLatin1String(".")) clean = QStringLiteral("/");
    const QString root = QDir::cleanPath(m_remoteRoot);
    QString rel;
    if (clean == root) rel = QString();
    else if (root == QLatin1String("/")) rel = clean.mid(1);
    else if (clean.startsWith(root + QLatin1Char('/'))) rel = clean.mid(root.size() + 1);
    else {
        setMessage(tr("%1 is outside the mounted folder %2.").arg(clean, root), true);
        return false;
    }
    const QString local = rel.isEmpty() ? QDir::cleanPath(m_localRoot)
                                        : QDir(m_localRoot).filePath(rel);
    if (!QDir(local).exists()) {
        setMessage(tr("%1 doesn’t exist on %2.").arg(clean, m_current.destination), true);
        return false;
    }
    browseLocal(local);
    return true;
}

void WorkspacePicker::updateAffinityHint() {
    const QString path = currentPath();
    if (path.isEmpty() || m_mountFailed) return;
    if (m_current.kind == QLatin1String("fleet")) {
        setMessage(tr("Fleet share — visible to every Hermes host."), false);
        m_switch->setVisible(false);
        m_shareFleet->setVisible(false);
        return;
    }
    const WorkspacePlan plan = Locations::resolveWorkspace(
        m_host, m_currentRemote, m_current.destination, path);
    if (plan.status == WorkspacePlan::Incompatible) {
        setMessage(plan.message, true);
        m_switch->setVisible(plan.switchToLocalOffered);
        m_shareFleet->setVisible(!m_currentRemote && !m_current.kind.isEmpty()
                                 && Locations::fleetShareAvailable());
    } else if (plan.status == WorkspacePlan::MountRemote) {
        setMessage(plan.message, false);
        m_switch->setVisible(false);
        m_shareFleet->setVisible(false);
    } else {
        setMessage(QString(), false);
        m_switch->setVisible(false);
        m_shareFleet->setVisible(false);
    }
}

void WorkspacePicker::setMessage(const QString &text, bool error) {
    m_message->setProperty("role", error ? "error" : "faint");
    m_message->setText(text);
    m_message->style()->unpolish(m_message);
    m_message->style()->polish(m_message);
}

QString WorkspacePicker::messageText() const { return m_message ? m_message->text() : QString(); }

void WorkspacePicker::chooseCurrent() {
    const QString path = currentPath();
    if (path.isEmpty() || m_mountFailed) {
        if (m_mountFailed) setMessage(m_failMessage, true);
        return;
    }
    if (m_current.kind == QLatin1String("fleet")) {
        m_result = Result();
        m_result.accepted = true;
        m_result.locationId = m_current.id;
        m_result.path = path;
        m_result.remotePath = path;
        m_result.workspacePath = path;
        m_result.label = m_current.label;
        accept();
        return;
    }
    const WorkspacePlan plan = Locations::resolveWorkspace(
        m_host, m_currentRemote, m_current.destination, path);
    m_result = Result();
    m_result.locationId = m_current.id;
    m_result.remote = m_currentRemote;
    m_result.destination = m_current.destination;
    m_result.path = path;
    m_result.remotePath = m_currentRemote ? path : QString();
    m_result.label = m_current.label;

    if (plan.status == WorkspacePlan::Incompatible) {
        setMessage(plan.message, true);
        m_switch->setVisible(plan.switchToLocalOffered);
        return;
    }
    if (plan.status == WorkspacePlan::MountRemote) {
        const QStringList opts = QProcess::splitCommand(m_current.options);
        MountResult m = RemoteMount::mount(plan.destination, opts, plan.remotePath);
        if (!m.ok) {
            setMessage(m.error, true);
            return;
        }
        m_result.workspacePath = m.localPath;
    } else {
        m_result.workspacePath = plan.workspacePath;
    }
    m_result.accepted = true;
    accept();
}

void WorkspacePicker::acceptSwitchToLocal() {
    const QString path = currentPath();
    m_result = Result();
    m_result.accepted = true;
    m_result.switchToLocal = true;
    m_result.locationId = m_current.id;
    m_result.path = path;
    m_result.workspacePath = path;
    m_result.label = m_current.label;
    accept();
}

void WorkspacePicker::shareCurrentOnFleet() {
    const QString source = currentPath();
    if (source.isEmpty() || m_currentRemote) return;
    QString err;
    const QString dest = Locations::stageToFleetShare(source, QHostInfo::localHostName(), &err);
    if (dest.isEmpty()) {
        setMessage(err.isEmpty() ? tr("Could not share that folder on the fleet share.") : err, true);
        m_shareFleet->setVisible(true);
        return;
    }
    m_result = Result();
    m_result.accepted = true;
    m_result.locationId = QStringLiteral("fleet:share");
    m_result.path = dest;
    m_result.remotePath = dest;
    m_result.workspacePath = dest;
    m_result.label = tr("Fleet share");
    accept();
}
