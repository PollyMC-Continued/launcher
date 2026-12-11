// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (c) 2022 Jamie Mansfield <jmansfield@cadixdev.org>
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
 *  Copyright (C) 2023 TheKodeToad <TheKodeToad@proton.me>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * This file incorporates work covered by the following copyright and
 * permission notice:
 *
 *      Copyright 2026 PollyMC-Continued Contributors
 *
 *      Licensed under the Apache License, Version 2.0 (the "License");
 *      you may not use this file except in compliance with the License.
 *      You may obtain a copy of the License at
 *
 *          http://www.apache.org/licenses/LICENSE-2.0
 *
 *      Unless required by applicable law or agreed to in writing, software
 *      distributed under the License is distributed on an "AS IS" BASIS,
 *      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *      See the License for the specific language governing permissions and
 *      limitations under the License.
 */

#include "ServersPage.h"
#include "Application.h"
#include "ServerPingTask.h"
#include "ui/dialogs/CustomMessageBox.h"
#include "ui_ServersPage.h"

#include <FileSystem.h>
#include <minecraft/MinecraftInstance.h>
#include <nbt/Nbt.h>

#include <tasks/ConcurrentTask.h>
#include <QFileSystemWatcher>
#include <QMenu>
#include <QTimer>

static const int COLUMN_COUNT = 3;  // 3 , TBD: latency and other nice things.

struct Server {
    // Types
    enum class AcceptsTextures : int { ASK = 0, ALWAYS = 1, NEVER = 2 };

    // Methods
    Server() { m_name = QObject::tr("Minecraft Server"); }
    Server(const QString& name, const QString& address)
    {
        m_name = name;
        m_address = address;
    }
    Server(const MMCNbt::Compound& server, uint32_t origin = 0)
    {
        m_origin = origin;

        m_address = server.string("ip").value_or("");
        m_name = server.string("name").value_or("");

        if (auto icon = server.string("icon")) {
            m_icon = QByteArray::fromBase64(icon->toUtf8());
        }

        if (server.hasKey("acceptTextures", PMC_NBT_BYTE)) {
            // a Byte tag: reading it through intValue() reports "wrong
            // type" and value_or(0) silently flipped ALWAYS to NEVER
            m_acceptsTextures = server.byteValue("acceptTextures").value_or(0) ? AcceptsTextures::ALWAYS : AcceptsTextures::NEVER;
        }
    }

    void serialize(MMCNbt::Compound& server)
    {
        server.putString("name", m_name.trimmed().toUtf8());
        server.putString("ip", m_address.trimmed().toUtf8());
        if (m_icon.size()) {
            server.putString("icon", m_icon.toBase64());
        } else {
            // the entry may carry an icon from a previous save: an
            // empty icon must REMOVE the key, or the old value would
            // come back on the next load
            server.remove("icon");
        }
        if (m_acceptsTextures != AcceptsTextures::ASK) {
            server.putByte("acceptTextures", m_acceptsTextures == AcceptsTextures::ALWAYS);
        } else {
            // same for "ask" again: without the remove, a choice made
            // once could never be undone
            server.remove("acceptTextures");
        }
    }

    // Data - persistent and user changeable
    QString m_name;
    QString m_address;
    AcceptsTextures m_acceptsTextures = AcceptsTextures::ASK;

    // Data - persistent and automatically updated
    QByteArray m_icon;

    // The compound this entry was parsed from (0 for new entries), so
    // the save path can copy the keys the launcher does not know about
    // (it did NOT survive the old rebuild-everything save)
    uint32_t m_origin = 0;

    // Data - temporary
    std::optional<int> m_currentPlayers;  // nullopt if not calculated/calculating
};

static std::unique_ptr<MMCNbt::Tree> parseServersDat(const QString& filename)
{
    try {
        QByteArray input = FS::read(filename);
        return MMCNbt::Tree::parse(input, nullptr);
    } catch (...) {
        return nullptr;
    }
}

static bool serializeServerDat(const QString& filename, MMCNbt::Tree* levelInfo)
{
    try {
        if (!FS::ensureFilePathExists(filename)) {
            return false;
        }
        FS::write(filename, levelInfo->serialize());
        return true;
    } catch (...) {
        return false;
    }
}

class ServersModel : public QAbstractListModel {
    Q_OBJECT
   public:
    enum Roles {
        ServerPtrRole = Qt::UserRole,
    };
    explicit ServersModel(const QString& path, QObject* parent = 0) : QAbstractListModel(parent)
    {
        m_path = path;
        m_watcher = new QFileSystemWatcher(this);
        connect(m_watcher, &QFileSystemWatcher::fileChanged, this, &ServersModel::fileChanged);
        connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, &ServersModel::dirChanged);
        m_saveTimer.setSingleShot(true);
        m_saveTimer.setInterval(5000);
        connect(&m_saveTimer, &QTimer::timeout, this, &ServersModel::save_internal);
    }
    virtual ~ServersModel() = default;

    void observe()
    {
        if (m_observed) {
            return;
        }
        m_observed = true;

        if (!m_loaded) {
            load();
        }

        updateFSObserver();
    }

    void unobserve()
    {
        if (!m_observed) {
            return;
        }
        m_observed = false;

        updateFSObserver();
    }

    void lock()
    {
        if (m_locked) {
            return;
        }
        saveNow();

        m_locked = true;
        updateFSObserver();
    }

    void unlock()
    {
        if (!m_locked) {
            return;
        }
        m_locked = false;

        updateFSObserver();
    }

    int addEmptyRow(int position)
    {
        if (m_locked) {
            return -1;
        }
        if (position < 0 || position >= rowCount()) {
            position = rowCount();
        }
        beginInsertRows(QModelIndex(), position, position);
        m_servers.insert(position, Server());
        endInsertRows();
        scheduleSave();
        return position;
    }

    bool removeRow(int row)
    {
        if (m_locked) {
            return false;
        }
        if (row < 0 || row >= rowCount()) {
            return false;
        }
        beginRemoveRows(QModelIndex(), row, row);
        m_servers.removeAt(row);
        endRemoveRows();  // does absolutely nothing, the selected server stays as the next line...
        scheduleSave();
        return true;
    }

    bool moveUp(int row)
    {
        if (m_locked) {
            return false;
        }
        if (row <= 0) {
            return false;
        }
        beginMoveRows(QModelIndex(), row, row, QModelIndex(), row - 1);
        m_servers.swapItemsAt(row - 1, row);
        endMoveRows();
        scheduleSave();
        return true;
    }

    bool moveDown(int row)
    {
        if (m_locked) {
            return false;
        }
        int count = rowCount();
        if (row + 1 >= count) {
            return false;
        }
        beginMoveRows(QModelIndex(), row, row, QModelIndex(), row + 2);
        m_servers.swapItemsAt(row + 1, row);
        endMoveRows();
        scheduleSave();
        return true;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (section < 0 || section >= COLUMN_COUNT)
            return QVariant();

        if (role == Qt::DisplayRole) {
            switch (section) {
                case 0:
                    return tr("Name");
                case 1:
                    return tr("Address");
                case 2:
                    return tr("Online");
            }
        }

        return QAbstractListModel::headerData(section, orientation, role);
    }

    virtual QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override
    {
        if (!index.isValid())
            return QVariant();

        int row = index.row();
        int column = index.column();
        if (column < 0 || column >= COLUMN_COUNT)
            return QVariant();

        if (row < 0 || row >= m_servers.size())
            return QVariant();

        switch (role) {
            case Qt::DecorationRole: {
                if (column == 0) {
                    auto& bytes = m_servers[row].m_icon;
                    if (bytes.size()) {
                        QPixmap px;
                        if (px.loadFromData(bytes))
                            return QIcon(px);
                    }
                    return QIcon::fromTheme("unknown_server");
                } else {
                    return QVariant();
                }
            }
            case Qt::DisplayRole:
                switch (column) {
                    case 0:
                        if (isAutoJoinTarget(row)) {
                            return m_servers[row].m_name + " [auto-join]";
                        }
                        return m_servers[row].m_name;
                    case 1:
                        return m_servers[row].m_address;
                    case 2:
                        if (m_servers[row].m_currentPlayers) {
                            return *m_servers[row].m_currentPlayers;
                        } else {
                            return "...";
                        }
                    default:
                        return QVariant();
                }
            case Qt::ToolTipRole:
                if (column == 0 && isAutoJoinTarget(row)) {
                    return tr("This server is joined automatically on launch");
                }
                return QVariant();
            case ServerPtrRole:
                if (column == 0)
                    return QVariant::fromValue<void*>((void*)&m_servers[row]);
                else
                    return QVariant();
            default:
                return QVariant();
        }
    }

    virtual int rowCount(const QModelIndex& parent = QModelIndex()) const override { return parent.isValid() ? 0 : m_servers.size(); }
    int columnCount(const QModelIndex& parent) const override { return parent.isValid() ? 0 : COLUMN_COUNT; }

    Server* at(int index)
    {
        if (index < 0 || index >= rowCount()) {
            return nullptr;
        }
        return &m_servers[index];
    }

    // remember which address is the instance's auto-join launch target and refresh the row indicators
    void refreshTarget(const QString& targetAddress)
    {
        if (m_autoJoinTarget == targetAddress) {
            return;
        }
        m_autoJoinTarget = targetAddress;
        if (!m_servers.isEmpty()) {
            emit dataChanged(index(0, 0), index(m_servers.size() - 1, COLUMN_COUNT - 1));
        }
    }

    void setName(int row, const QString& name)
    {
        if (m_locked) {
            return;
        }
        auto server = at(row);
        if (!server || server->m_name == name) {
            return;
        }
        server->m_name = name;
        emit dataChanged(index(row, 0), index(row, COLUMN_COUNT - 1));
        scheduleSave();
    }

    void setAddress(int row, const QString& address)
    {
        if (m_locked) {
            return;
        }
        auto server = at(row);
        if (!server || server->m_address == address) {
            return;
        }
        server->m_address = address;
        emit dataChanged(index(row, 0), index(row, COLUMN_COUNT - 1));
        scheduleSave();
    }

    void setAcceptsTextures(int row, Server::AcceptsTextures textures)
    {
        if (m_locked) {
            return;
        }
        auto server = at(row);
        if (!server || server->m_acceptsTextures == textures) {
            return;
        }
        server->m_acceptsTextures = textures;
        emit dataChanged(index(row, 0), index(row, COLUMN_COUNT - 1));
        scheduleSave();
    }

    void load()
    {
        cancelSave();
        beginResetModel();
        QList<Server> servers;
        auto serversDat = parseServersDat(serversPath());
        if (serversDat) {
            auto serversList = serversDat->root().list("servers");
            for (int i = 0; i < serversList.size(); i++) {
                auto serverTag = serversList.at(i);
                if (!serverTag.isValid()) {
                    continue;  // not a compound: the old as<>() would have thrown
                }
                // remember where this entry came from, so its unknown
                // keys survive the next save
                servers.append(Server(serverTag, serverTag.handle()));
            }
            // the origin handles are only meaningful while this tree
            // lives; keep it until the next load
            m_parsedDat = std::move(serversDat);
        } else {
            m_parsedDat.reset();
        }
        m_servers.swap(servers);
        m_loaded = true;
        endResetModel();
    }

    void saveNow()
    {
        if (saveIsScheduled()) {
            save_internal();
        }
    }

    void queryServersStatus()
    {
        // Abort the currently running task if present
        if (m_currentQueryTask != nullptr) {
            m_currentQueryTask->abort();
            qDebug() << "Aborted previous server query task";
        }

        m_currentQueryTask = ConcurrentTask::Ptr(
            new ConcurrentTask("Query servers status", APPLICATION->settings()->get("NumberOfConcurrentTasks").toInt()));
        int row = 0;
        for (Server& server : m_servers) {
            // reset current players
            server.m_currentPlayers = {};
            emit dataChanged(index(row, 0), index(row, COLUMN_COUNT - 1));

            // Start task to query server status
            auto target = MinecraftTarget::parse(server.m_address, false);
            auto* task = new ServerPingTask(target.address, target.port);
            m_currentQueryTask->addTask(Task::Ptr(task));

            // Update the model when the task is done
            connect(task, &Task::finished, this, [this, task, row]() {
                if (m_servers.size() < row)
                    return;
                m_servers[row].m_currentPlayers = task->m_outputOnlinePlayers;
                emit dataChanged(index(row, 0), index(row, COLUMN_COUNT - 1));
            });
            row++;
        }

        m_currentQueryTask->start();
    }

   public slots:
    void dirChanged(const QString& path)
    {
        qDebug() << "Changed:" << path;
        load();
    }
    void fileChanged(const QString& path) { qDebug() << "Changed:" << path; }

   private slots:
    void save_internal()
    {
        cancelSave();
        QString path = serversPath();
        qDebug() << "Server list about to be saved to" << path;

        auto out = MMCNbt::Tree::makeEmpty();
        if (!out) {
            qDebug() << "Failed to save server list:" << path << "Will try again.";
            scheduleSave();
            return;
        }
        auto list = out->root().putList("servers");
        for (auto& server : m_servers) {
            // entries that came from the loaded file keep the keys the
            // launcher does not know about (the old code dropped them)
            auto serverNbt = (m_parsedDat && server.m_origin)
                                 ? list.appendCompoundCopy(MMCNbt::Compound(m_parsedDat->handle(), server.m_origin))
                                 : list.appendCompound();
            if (!list.isValid() || !serverNbt.isValid()) {
                // a failed append must fail the save (and trigger the
                // retry below), not silently produce an empty entry
                qDebug() << "Failed to save server list:" << path << "Will try again.";
                scheduleSave();
                return;
            }
            server.serialize(serverNbt);
        }

        if (!serializeServerDat(path, out.get())) {
            qDebug() << "Failed to save server list:" << path << "Will try again.";
            scheduleSave();
        }
    }

   private:
    // the parsed servers.dat tree - kept alive because origin handles
    // of loaded entries point into it
    std::unique_ptr<MMCNbt::Tree> m_parsedDat;

    bool isAutoJoinTarget(int row) const
    {
        return !m_autoJoinTarget.isEmpty() && row >= 0 && row < m_servers.size() &&
               m_servers[row].m_address == m_autoJoinTarget;
    }

    void scheduleSave()
    {
        if (!m_loaded) {
            qDebug() << "Server list should never save if it didn't successfully load, path:" << m_path;
            return;
        }
        if (!m_dirty) {
            m_dirty = true;
            qDebug() << "Server list save is scheduled for" << m_path;
        }
        m_saveTimer.start();
    }

    void cancelSave()
    {
        m_dirty = false;
        m_saveTimer.stop();
    }

    bool saveIsScheduled() const { return m_dirty; }

    void updateFSObserver()
    {
        bool observingFS = m_watcher->directories().contains(m_path);
        if (m_observed && m_locked) {
            if (!observingFS) {
                qWarning() << "Will watch" << m_path;
                if (!m_watcher->addPath(m_path)) {
                    qWarning() << "Failed to start watching" << m_path;
                }
            }
        } else {
            if (observingFS) {
                qWarning() << "Will stop watching" << m_path;
                if (!m_watcher->removePath(m_path)) {
                    qWarning() << "Failed to stop watching" << m_path;
                }
            }
        }
    }

    QString serversPath()
    {
        QFileInfo foo(FS::PathCombine(m_path, "servers.dat"));
        return foo.filePath();
    }

   private:
    bool m_loaded = false;
    bool m_locked = false;
    bool m_observed = false;
    bool m_dirty = false;
    QString m_path;
    QString m_autoJoinTarget;
    QList<Server> m_servers;
    QFileSystemWatcher* m_watcher = nullptr;
    QTimer m_saveTimer;
    ConcurrentTask::Ptr m_currentQueryTask = nullptr;
};

ServersPage::ServersPage(BaseInstance* inst, QWidget* parent) : QMainWindow(parent), ui(new Ui::ServersPage)
{
    ui->setupUi(this);
    m_inst = inst;
    m_model = new ServersModel(inst->gameRoot(), this);
    ui->serversView->setIconSize(QSize(64, 64));
    ui->serversView->setModel(m_model);
    ui->serversView->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->serversView, &QTreeView::customContextMenuRequested, this, &ServersPage::ShowContextMenu);

    auto head = ui->serversView->header();
    if (head->count()) {
        head->setSectionResizeMode(0, QHeaderView::Stretch);
        for (int i = 1; i < head->count(); i++) {
            head->setSectionResizeMode(i, QHeaderView::ResizeToContents);
        }
    }

    auto selectionModel = ui->serversView->selectionModel();
    connect(selectionModel, &QItemSelectionModel::currentChanged, this, &ServersPage::currentChanged);
    connect(m_inst, &MinecraftInstance::runningStatusChanged, this, &ServersPage::runningStateChanged);
    connect(ui->nameLine, &QLineEdit::textEdited, this, &ServersPage::nameEdited);
    connect(ui->addressLine, &QLineEdit::textEdited, this, &ServersPage::addressEdited);
    connect(ui->resourceComboBox, &QComboBox::currentIndexChanged, this, &ServersPage::resourceIndexChanged);
    connect(m_model, &QAbstractItemModel::rowsRemoved, this, &ServersPage::rowsRemoved);

    m_locked = m_inst->isRunning();
    if (m_locked) {
        m_model->lock();
    }

    updateState();
}

ServersPage::~ServersPage()
{
    m_model->saveNow();
    delete ui;
}

void ServersPage::retranslate()
{
    ui->retranslateUi(this);
}

void ServersPage::ShowContextMenu(const QPoint& pos)
{
    auto menu = ui->toolBar->createContextMenu(this, tr("Context menu"));
    menu->exec(ui->serversView->mapToGlobal(pos));
    delete menu;
}

QMenu* ServersPage::createPopupMenu()
{
    QMenu* filteredMenu = QMainWindow::createPopupMenu();
    filteredMenu->removeAction(ui->toolBar->toggleViewAction());
    return filteredMenu;
}

void ServersPage::runningStateChanged(bool running)
{
    if (m_locked == running) {
        return;
    }
    m_locked = running;
    if (m_locked) {
        m_model->lock();
    } else {
        m_model->unlock();
    }
    updateState();
}

void ServersPage::currentChanged(const QModelIndex& current, [[maybe_unused]] const QModelIndex& previous)
{
    int nextServer = -1;
    if (!current.isValid()) {
        nextServer = -1;
    } else {
        nextServer = current.row();
    }
    currentServer = nextServer;
    updateState();
}

// WARNING: this is here because currentChanged is not accurate when removing rows. the current item needs to be fixed up after removal.
void ServersPage::rowsRemoved([[maybe_unused]] const QModelIndex& parent, int first, int last)
{
    if (currentServer < first) {
        // current was before the removal
        return;
    } else if (currentServer >= first && currentServer <= last) {
        // current got removed...
        return;
    } else {
        // current was past the removal
        int count = last - first + 1;
        currentServer -= count;
    }
}

void ServersPage::nameEdited(const QString& name)
{
    m_model->setName(currentServer, name);
}

void ServersPage::addressEdited(const QString& address)
{
    m_model->setAddress(currentServer, address);
}

void ServersPage::resourceIndexChanged(int index)
{
    auto acceptsTextures = Server::AcceptsTextures(index);
    m_model->setAcceptsTextures(currentServer, acceptsTextures);
}

void ServersPage::updateState()
{
    auto server = m_model->at(currentServer);

    bool serverEditEnabled = server && !m_locked;
    ui->addressLine->setEnabled(serverEditEnabled);
    ui->nameLine->setEnabled(serverEditEnabled);
    ui->resourceComboBox->setEnabled(serverEditEnabled);
    ui->actionMove_Down->setEnabled(serverEditEnabled);
    ui->actionMove_Up->setEnabled(serverEditEnabled);
    ui->actionRemove->setEnabled(serverEditEnabled);
    ui->actionJoin->setEnabled(serverEditEnabled);
    ui->actionJoinOnLaunch->setEnabled(serverEditEnabled);

    // the auto-join launch target is stored in the instance settings, not per selection
    auto settings = m_inst->settings();
    bool joinOnLaunch = settings->get("JoinServerOnLaunch").toBool();
    auto launchTargetAddress = settings->get("JoinServerOnLaunchAddress").toString();
    m_model->refreshTarget(joinOnLaunch ? launchTargetAddress : QString());

    ui->actionJoinOnLaunch->setChecked(server && joinOnLaunch && server->m_address == launchTargetAddress);

    if (server) {
        ui->addressLine->setText(server->m_address);
        ui->nameLine->setText(server->m_name);
        ui->resourceComboBox->setCurrentIndex(int(server->m_acceptsTextures));
    } else {
        ui->addressLine->setText(QString());
        ui->nameLine->setText(QString());
        ui->resourceComboBox->setCurrentIndex(0);
    }

    ui->actionAdd->setDisabled(m_locked);
}

void ServersPage::openedImpl()
{
    m_model->observe();

    auto const setting_name = QString("WideBarVisibility_%1").arg(id());
    m_wide_bar_setting = APPLICATION->settings()->getOrRegisterSetting(setting_name);

    ui->toolBar->setVisibilityState(QByteArray::fromBase64(m_wide_bar_setting->get().toString().toUtf8()));

    // ping servers
    m_model->queryServersStatus();

    // refresh the auto-join launch target, it may have changed in the instance settings meanwhile
    updateState();
}

void ServersPage::closedImpl()
{
    m_model->unobserve();

    m_wide_bar_setting->set(QString::fromUtf8(ui->toolBar->getVisibilityState().toBase64()));
}

void ServersPage::on_actionAdd_triggered()
{
    int position = m_model->addEmptyRow(currentServer + 1);
    if (position < 0) {
        return;
    }
    // select the new row
    ui->serversView->selectionModel()->setCurrentIndex(
        m_model->index(position), QItemSelectionModel::SelectCurrent | QItemSelectionModel::Clear | QItemSelectionModel::Rows);
    currentServer = position;
}

void ServersPage::on_actionRemove_triggered()
{
    auto response =
        CustomMessageBox::selectable(this, tr("Confirm Removal"),
                                     tr("You are about to remove \"%1\".\n"
                                        "This is permanent and the server will be gone from your list forever (A LONG TIME).\n\n"
                                        "Are you sure?")
                                         .arg(m_model->at(currentServer)->m_name),
                                     QMessageBox::Warning, QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            ->exec();

    if (response != QMessageBox::Yes)
        return;

    m_model->removeRow(currentServer);
}

void ServersPage::on_actionMove_Up_triggered()
{
    if (m_model->moveUp(currentServer)) {
        currentServer--;
    }
}

void ServersPage::on_actionMove_Down_triggered()
{
    if (m_model->moveDown(currentServer)) {
        currentServer++;
    }
}

void ServersPage::on_actionJoin_triggered()
{
    const auto& address = m_model->at(currentServer)->m_address;
    APPLICATION->launch(m_inst, LaunchMode::Normal, std::make_shared<MinecraftTarget>(MinecraftTarget::parse(address, false)));
}

void ServersPage::on_actionJoinOnLaunch_triggered()
{
    auto server = m_model->at(currentServer);
    if (server) {
        auto settings = m_inst->settings();
        if (ui->actionJoinOnLaunch->isChecked()) {
            // target this server when the instance launches
            settings->set("JoinServerOnLaunch", true);
            settings->set("JoinServerOnLaunchAddress", server->m_address);
            settings->reset("JoinWorldOnLaunch");
        } else {
            // forget the launch target entirely
            settings->reset("JoinServerOnLaunch");
            settings->reset("JoinServerOnLaunchAddress");
            settings->reset("JoinWorldOnLaunch");
        }
    }
    updateState();
}

void ServersPage::on_actionRefresh_triggered()
{
    m_model->queryServersStatus();
}

#include "ServersPage.moc"
