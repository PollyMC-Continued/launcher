// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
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

#include "LauncherPartLaunch.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QThreadPool>
#include <QRegularExpression>
#include <QStandardPaths>

#include "Application.h"
#include "Commandline.h"
#include "FileSystem.h"
#include "launch/LaunchTask.h"
#include "logs/AnonymizeLog.h"
#include "minecraft/auth/MinecraftAccount.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/PackProfile.h"

#ifdef Q_OS_LINUX
#include "gamemode_client.h"
#endif

// NOTE: keep this include last. JavaUtils.h pulls in <windows.h> on Windows,
// whose OPTIONAL/IN/OUT SAL macros break ModIndex.h's DependencyType enum
// if they are defined before the project headers above are parsed.
#include "java/JavaUtils.h"

LauncherPartLaunch::LauncherPartLaunch(LaunchTask* parent)
    : LaunchStep(parent)
    , m_process(parent->instance()->getJavaVersion().defaultsToUtf8() ? QStringConverter::Utf8 : QStringConverter::System)
{
    if (parent->instance()->settings()->get("CloseAfterLaunch").toBool()) {
        static const QRegularExpression s_settingUser(".*Setting user.+", QRegularExpression::CaseInsensitiveOption);
        std::shared_ptr<QMetaObject::Connection> connection{ new QMetaObject::Connection };
        *connection =
            connect(&m_process, &LoggedProcess::log, this, [connection](const QStringList& lines, [[maybe_unused]] MessageLevel level) {
                qDebug() << lines;
                if (lines.filter(s_settingUser).length() != 0) {
                    APPLICATION->closeAllWindows();
                    disconnect(*connection);
                }
            });
    }

    connect(&m_process, &LoggedProcess::log, this, &LauncherPartLaunch::logLines);
    connect(&m_process, &LoggedProcess::stateChanged, this, &LauncherPartLaunch::on_state);
}

void LauncherPartLaunch::executeTask()
{
    m_launchedAt = QDateTime::currentDateTime().addSecs(-5);  // only logs written by this run are redacted afterwards
    QString jarPath = APPLICATION->getJarPath("NewLaunch.jar");
    if (jarPath.isEmpty()) {
        const char* reason = QT_TR_NOOP("Launcher library could not be found. Please check your installation.");
        emit logLine(tr(reason), MessageLevel::Fatal);
        emitFailed(tr(reason));
        return;
    }

    auto instance = m_parent->instance();

    QString legacyJarPath;
    if (instance->getLauncher() == "legacy" || instance->shouldApplyOnlineFixes()) {
        legacyJarPath = APPLICATION->getJarPath("NewLaunchLegacy.jar");
        if (legacyJarPath.isEmpty()) {
            const char* reason = QT_TR_NOOP("Legacy launcher library could not be found. Please check your installation.");
            emit logLine(tr(reason), MessageLevel::Fatal);
            emitFailed(tr(reason));
            return;
        }
    }

    m_launchScript = instance->createLaunchScript(m_session, m_targetToJoin);
    QStringList args = instance->javaArguments();
    QString allArgs = args.join(" ");
    emit logLine("Java arguments:\n  " + m_parent->censorPrivateInfo(allArgs) + "\n", MessageLevel::Launcher);

    auto javaPath = FS::ResolveExecutable(instance->settings()->get("JavaPath").toString());

#ifdef Q_OS_WIN
    // Extend the "Use discrete GPU" toggle to Windows: record a High
    // performance GPU preference for the exact binary about to be spawned.
    // Fail-open — a registry failure must never abort the launch. The else
    // branch matters: it removes stale preferences written for a previous
    // binary when the user unticks the checkbox or AutoInstallJava switches
    // the runtime between launches.
    if (instance->settings()->get("UseDiscreteGpu").toBool()) {
        if (!WinGpuPreference::setHighPerformance(javaPath))
            emit logLine(tr("Could not set the Windows GPU preference for this Java installation; launching anyway."),
                         MessageLevel::Warning);
    } else {
        if (!WinGpuPreference::clearPreference(javaPath))
            emit logLine(tr("Could not clear the Windows GPU preference for this Java installation; launching anyway."),
                         MessageLevel::Warning);
    }
#endif

    m_process.setProcessEnvironment(instance->createLaunchEnvironment());

    // make detachable - this will keep the process running even if the object is destroyed
    m_process.setDetachable(true);

    auto classPath = instance->getClassPath();
    classPath.prepend(jarPath);

    if (!legacyJarPath.isEmpty())
        classPath.prepend(legacyJarPath);

    auto natPath = instance->getNativePath();
#ifdef Q_OS_WIN
    natPath = FS::getPathNameInLocal8bit(natPath);
#endif
    args << "-Djava.library.path=" + natPath;

    // Inject skin agent for offline accounts
    // Quilt's Knot classloader owns its own URL/JAR handling and does not tolerate the
    // JVM-wide HTTPS handler replacement the agent installs, so skip it for Quilt.
    bool isQuilt = false;
    if (auto profile = instance->getPackProfile(); profile)
        isQuilt = profile->getComponent("org.quiltmc.quilt-loader") != nullptr;
    if (m_session && m_session->user_type == "offline" && !isQuilt) {
        QString skinAgentPath = APPLICATION->getJarPath("SkinAgent.jar");
        if (!skinAgentPath.isEmpty()) {
            args << ("-javaagent:" + skinAgentPath);
            args << ("-Dpollymc.datadir=" + QDir::toNativeSeparators(APPLICATION->dataRoot()));
            // The skin is filed under the account's UUID, but a localhost/LAN server in offline mode gives the
            // game a UUID derived from the player name instead. Hand the agent both so either one finds the skin.
            args << ("-Dpollymc.skinuuid=" + m_session->uuid);
            args << ("-Dpollymc.aliasuuid=" + MinecraftAccount::uuidFromUsername(m_session->player_name).toString(QUuid::Id128));
            // --add-opens is a Java 9+ option; Java 8 (e.g. 1.8.9) exits on it, so only pass it to modular JVMs
            if (instance->getJavaVersion().isModular()) {
                args << "--add-opens=java.base/java.net=ALL-UNNAMED";
                args << "--add-opens=java.base/sun.net.www.protocol.https=ALL-UNNAMED";
            }
            emit logLine("Offline skin agent injected.\n", MessageLevel::Launcher);
            if (QFile::exists(FS::PathCombine(APPLICATION->dataRoot(), "skins", m_session->uuid, "skin.png"))) {
                emit logLine(tr("Skin: the skin you picked in Manage Skins is used on this client, in singleplayer and on servers that run in "
                                "offline mode (including localhost and LAN servers).\n"
                                "Other players cannot see it. They get the default skin unless they use a skin mod such as CustomSkinLoader "
                                "that has your skin file, or a skin server.\n"),
                             MessageLevel::Launcher);
            } else {
                emit logLine(tr("Skin: no skin is selected for this offline account, so the game will show the default skin. "
                                "Pick one in Accounts > Manage Skins.\n"),
                             MessageLevel::Warning);
            }
        }
    } else if (m_session && m_session->user_type == "offline" && isQuilt) {
        emit logLine("Offline skin agent skipped: incompatible with Quilt loader.\n", MessageLevel::Launcher);
    }

    // Inject authlib-injector for Yggdrasil accounts
    if (m_session && m_session->user_type == "authlib-injector") {
        QString agentPath = APPLICATION->getJarPath("authlib-injector.jar");
        if (!agentPath.isEmpty()) {
            args << ("-javaagent:" + agentPath + "=" + m_session->authServerUrl);
            emit logLine("authlib-injector agent injected.\n", MessageLevel::Launcher);
        } else {
            emit logLine("authlib-injector.jar not found. Download it from https://github.com/yushijinhun/authlib-injector/releases\n", MessageLevel::Warning);
        }
    }

    args << "-cp";
#ifdef Q_OS_WIN
    QStringList processed;
    for (auto& item : classPath) {
        processed << FS::getPathNameInLocal8bit(item);
    }
    args << processed.join(';');
#else
    args << classPath.join(':');
#endif
    args << "org.pollymc.EntryPoint";

    qDebug() << args.join(' ');

    QString wrapperCommandStr = instance->getWrapperCommand().trimmed();
    if (!wrapperCommandStr.isEmpty()) {
        wrapperCommandStr = m_parent->substituteVariables(wrapperCommandStr);
        auto wrapperArgs = Commandline::splitArgs(wrapperCommandStr);
        auto wrapperCommand = wrapperArgs.takeFirst();
        auto realWrapperCommand = QStandardPaths::findExecutable(wrapperCommand);
        if (realWrapperCommand.isEmpty()) {
            const char* reason = QT_TR_NOOP("The wrapper command \"%1\" couldn't be found.");
            emit logLine(QString(reason).arg(wrapperCommand), MessageLevel::Fatal);
            emitFailed(tr(reason).arg(wrapperCommand));
            return;
        }
        emit logLine("Wrapper command is:\n" + wrapperCommandStr + "\n\n", MessageLevel::Launcher);
        args.prepend(javaPath);
        m_process.start(wrapperCommand, wrapperArgs + args);
    } else {
        m_process.start(javaPath, args);
    }

#ifdef Q_OS_LINUX
    if (instance->settings()->get("EnableFeralGamemode").toBool() && APPLICATION->capabilities() & Application::SupportsGameMode) {
        auto pid = m_process.processId();
        if (pid) {
            gamemode_request_start_for(pid);
        }
    }
#endif
}

void LauncherPartLaunch::on_state(LoggedProcess::State state)
{
    switch (state) {
        case LoggedProcess::FailedToStart: {
            //: Error message displayed if instace can't start
            const char* reason = QT_TR_NOOP("Could not launch Minecraft: %1");
            emit logLine(QString(reason).arg(m_process.errorString()), MessageLevel::Fatal);
            emitFailed(tr(reason).arg(m_process.errorString()));
            return;
        }
        case LoggedProcess::Aborted:
        case LoggedProcess::Crashed: {
            m_parent->setPid(-1);
            m_parent->instance()->setMinecraftRunning(false);
            emitFailed(tr("Game crashed."));
            return;
        }
        case LoggedProcess::Finished: {
            auto instance = m_parent->instance();
            // The game writes latest.log, crash reports and hs_err files itself, with the real system user name
            // in them. It is done with them now, so redact that name inside the files too.
            {
                const auto gameRoot = instance->gameRoot();
                const auto since = m_launchedAt;
                QThreadPool::globalInstance()->start([gameRoot, since]() { anonymizeInstanceLogs(gameRoot, since); });
            }
            if (instance->settings()->get("CloseAfterLaunch").toBool())
                APPLICATION->showMainWindow();

            m_parent->setPid(-1);
            m_parent->instance()->setMinecraftRunning(false);
            // if the exit code wasn't 0, report this as a crash
            auto exitCode = m_process.exitCode();
            if (exitCode != 0) {
                emitFailed(tr("Game crashed."));
                return;
            }
            // FIXME: make this work again
            //  m_postlaunchprocess.processEnvironment().insert("INST_EXITCODE", QString(exitCode));
            //  run post-exit
            emitSucceeded();
            break;
        }
        case LoggedProcess::Running:
            emit logLine(QString("Minecraft process ID: %1\n\n").arg(m_process.processId()), MessageLevel::Launcher);
            m_parent->setPid(m_process.processId());
            // send the launch script to the launcher part
            m_process.write(m_launchScript.toUtf8());

            mayProceed = true;
            emit readyForLaunch();
            break;
        default:
            break;
    }
}

void LauncherPartLaunch::setWorkingDirectory(const QString& wd)
{
    m_process.setWorkingDirectory(wd);
}

void LauncherPartLaunch::proceed()
{
    if (mayProceed) {
        m_parent->instance()->setMinecraftRunning(true);
        QString launchString("launch\n");
        m_process.write(launchString.toUtf8());
        mayProceed = false;
    }
}

bool LauncherPartLaunch::abort()
{
    if (mayProceed) {
        mayProceed = false;
        QString launchString("abort\n");
        m_process.write(launchString.toUtf8());
    } else {
        auto state = m_process.state();
        if (state == LoggedProcess::Running || state == LoggedProcess::Starting) {
            m_process.kill();
        }
    }
    return true;
}
