// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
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

#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QStringList>

#include "BedrockInstance.h"
#include "BedrockVersion.h"
#include "LoggedProcess.h"
#include "launch/LaunchStep.h"
#include "tasks/Task.h"

/*
 * Flattens a task tree's status/progress stream into readable launch-log lines,
 * so what happens behind a container task's "Executing task 1 out of 2" is
 * visible while the first launch downloads the backend (about 1 GB in total):
 *
 *  - every status text of the watched task is logged as it changes
 *    ("Downloading the GDK-Proton engine (WineGDK)", "Unpacking ...");
 *  - byte-level progress becomes at most one
 *    "<label>: 34% (120.4 of 354.6 MiB)" line per 5 seconds, and never the
 *    same line twice in a row;
 *  - nested steps (the individual artifact tasks) are followed the same way
 *    through their stepProgress entries, and each step that moved bytes is
 *    confirmed with a "<stage>: done" line.
 *
 * Generic container counters ("Executing task 1 of 6", task counts) never
 * carry a stage of their own and stay off the log: real file sizes are what
 * separates them from byte progress, and a step's own status text is what
 * labels it. Net actions' own statuses ("Requesting <url>") are deliberately
 * never adopted as labels: a full URL repeated on every byte line flooded
 * the log on slow downloads; the enclosing task's status ("Downloading the
 * Bedrock 1.26.65.1 game package") labels those lines instead. The logger is
 * parented to the launch step and dies with it.
 */
class BedrockTaskProgressLogger : public QObject {
    Q_OBJECT
   public:
    explicit BedrockTaskProgressLogger(QObject* parent = nullptr);

    /* Starts following the task's statuses, byte progress and step progress. */
    void watch(const Task::Ptr& task);

   signals:
    void logLine(QString line, MessageLevel level);

   private slots:
    void taskStatus(const QString& status);
    void taskProgress(qint64 current, qint64 total);
    void taskStepProgress(TaskStepProgress const& step);

   private:
    static QString byteSize(qint64 bytes);
    static QString byteLine(const QString& label, qint64 current, qint64 total);

    /* Byte totals below this are task counters ("1 of 6"), not file sizes. */
    static constexpr qint64 kMinByteProgress = 1024;
    /* At most one byte-progress line per this many milliseconds. */
    static constexpr int kProgressLineIntervalMs = 5000;

    /* Per-step state: uid -> the stage text that step itself reported. */
    QHash<QUuid, QString> m_stepStages;
    /* The watched task's most recent status text (labels its byte progress). */
    QString m_taskStatus;
    /* The last status line logged (identical repeats are dropped). */
    QString m_lastStatusLine;
    /* The last byte-progress line logged (identical repeats are dropped). */
    QString m_lastProgressLine;
    /* Shared clock that throttles the byte-progress lines. */
    QElapsedTimer m_sinceLastLine;
};

/*
 * The launch pipeline steps of Bedrock support, appended by
 * BedrockInstance::createLaunchTask() after the pre-flight check:
 *
 *  - BedrockEnsureGameStep: guarantees the chosen version's game is installed
 *    (running the install pipeline when it is not), registers legacy UWP
 *    packages once their folder is at its final location, and deploys the
 *    optional Windows launch helper that pins the exact GDK version.
 *  - BedrockSkinSyncStep: syncs the instance's launcher-chosen skin and cape
 *    (per-instance settings) into the game's data folder as a personal skin
 *    pack under games/com.mojang/skin_packs/, before every start.
 *  - BedrockWindowsLaunchStep: activates the installed game (GDK packages
 *    through their AppUserModelID, legacy UWP packages through the
 *    minecraft: protocol).
 *  - BedrockLinuxLaunchStep: the experimental GDK-Proton backend - the
 *    runtime setup (engine, umu, licensing client), the Vulkan 1.3 check, and
 *    the game process through the licensing client under the engine.
 */
class BedrockEnsureGameStep : public LaunchStep {
    Q_OBJECT
   public:
    explicit BedrockEnsureGameStep(LaunchTask* parent, BedrockInstance* instance);
    void executeTask() override;
    bool abort() override;

   private:
    void resolveVersion();
    void runInstall();
    void installSucceeded();
    void installFailed(const QString& reason);
    void registerLegacyUwpPackage(const BedrockVersion::Ptr& version);
    void deployWindowsLaunchHelper(const BedrockVersion::Ptr& version);

    BedrockInstance* m_bedrockInstance = nullptr;
    Task::Ptr m_installTask;
    bool m_aborted = false;
};

class BedrockWindowsLaunchStep : public LaunchStep {
    Q_OBJECT
   public:
    explicit BedrockWindowsLaunchStep(LaunchTask* parent, BedrockInstance* instance);
    void executeTask() override;

   private:
    /* The blocking part of the launch (package queries, activation); returns an error text, empty on success. */
    QString launchBlocking(const BedrockVersion::Ptr& version);

    /*
     * Links the game's data folder to this instance's own data folder (the
     * BedrockLauncher-proven model): the launched instance's data - worlds,
     * packs, settings - is the active one while it runs. A no-op off Windows
     * and when the instance setting for separate game data is off.
     */
    void redirectGameData(const BedrockVersion::Ptr& version);

    BedrockInstance* m_bedrockInstance = nullptr;
};

class BedrockLinuxLaunchStep : public LaunchStep {
    Q_OBJECT
   public:
    explicit BedrockLinuxLaunchStep(LaunchTask* parent, BedrockInstance* instance);
    void executeTask() override;
    bool abort() override;

   private slots:
    void setupFinished();
    void setupFailed(const QString& reason);
    void gameLogLines(const QStringList& lines, MessageLevel level);
    void gameProcessStateChanged(LoggedProcess::State state);

   private:
    void runSetup();
    void startGameProcess();
    /*
     * Writes the wrapper "xodus-cli run" execs to run the decrypted game (its
     * <WINE> argument) and returns its path; empty (with the reason filled in)
     * on failure.
     */
    QString writeLaunchWrapper(QString* reason);
    bool checkVulkan();
    void writeRegistryToken();
    /* Fails the step with a likely cause when the game process dies right after starting (e.g. loader error 127). */
    void diagnoseEarlyGameExit(int exitCode);

    BedrockInstance* m_bedrockInstance = nullptr;
    Task::Ptr m_setupTask;
    LoggedProcess m_gameProcess;
    /* Started together with the game process: a non-zero exit within kGameEarlyExitWatchMs is a startup failure. */
    QElapsedTimer m_gameElapsed;
    /* The most recent dynamic-loader error line from the game's output, for the early-exit diagnosis. */
    QString m_lastLoaderError;
    bool m_aborted = false;
};

/*
 * Syncs the instance's launcher-chosen skin and cape (per-instance settings:
 * skin PNG + classic/slim arm model, cape PNG) into the game's data folder as
 * a personal skin pack under games/com.mojang/skin_packs/, before every
 * start, so the game launches with the launcher-chosen look. A no-op (and
 * silent) when no skin is configured; a broken configured file fails the
 * launch with a clear message instead of silently shipping a wrong skin.
 */
class BedrockSkinSyncStep : public LaunchStep {
    Q_OBJECT
   public:
    explicit BedrockSkinSyncStep(LaunchTask* parent, BedrockInstance* instance);
    void executeTask() override;

   private:
    /* The game's active data folder + games/com.mojang/skin_packs/<pack id>; empty when it cannot be determined. */
    QString packDestinationDir();
    /* Copies source over destination (the pack is rewritten on every start). */
    static bool copyIfDifferent(const QString& source, const QString& destination);
    /* Writes the pack's skins.json and texts/ files. */
    bool writeSkinPackJson(const QString& packDir, bool withCape);

    BedrockInstance* m_bedrockInstance = nullptr;
};
