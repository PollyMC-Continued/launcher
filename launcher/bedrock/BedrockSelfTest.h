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

#include <QString>
#include <QStringList>

#include <QObject>

#include "BedrockVersion.h"
#include "tasks/Task.h"

class QEventLoop;
class QTimer;

/*
 * Headless end-to-end test of the Bedrock Linux backend for CI runners
 * (GitHub Actions, QT_QPA_PLATFORM=offscreen). Started with:
 *
 *   pollymc --bedrock-selftest [--dir <fresh data dir>]
 *            [--bedrock-version <id>] [--bedrock-skip-package]
 *            [--bedrock-timeout <seconds>]
 *
 * It runs the real pipelines - the version list, the pinned Xodus licensing
 * client, the pinned GDK-Proton engine stack and the game package
 * staging/extraction - with no display, no launcher window and no Xbox
 * account, and exits with a non-zero code when a step fails:
 *
 *   1. the version list loads and a Release-channel .msixvc version resolves
 *      (the newest one, or --bedrock-version);
 *   2. the pinned licensing client downloads, hash-verifies, unpacks, its
 *      dynamic libraries resolve (webkit2gtk 4.1) and the binary executes;
 *   3. the pinned engine stack downloads, verifies and unpacks (umu zipapp,
 *      WineGDK engine, GDK dependency DLLs, CA bundle, online-login payload);
 *   4. unless --bedrock-skip-package: the game package downloads,
 *      hash-verifies and stages into a throwaway instance; when the
 *      licensing client can extract without a signed-in account the run
 *      reports a fully extracted install, otherwise a staged one (expected
 *      on a runner without an Xbox account).
 *
 * The game itself is never started: it needs a display, a Vulkan 1.3 driver
 * and an Xbox sign-in, none of which a CI runner has. The steps and their
 * failures print with a "[bedrock-selftest]" prefix; the exit code is
 * 0 (all passed), 1 (a step failed) or 2 (the overall timeout hit).
 *
 * See .github/workflows/bedrock-test.yml for the CI invocation.
 */
class BedrockSelfTest : public QObject {
    Q_OBJECT
   public:
    struct Options {
        /* Empty = pick the newest Release-channel .msixvc version. */
        QString versionId;
        /* Skip step 4 (the several-hundred-MB game package download). */
        bool skipPackage = false;
        /* Overall watchdog; at least 60 seconds. */
        int timeoutSeconds = 1800;
    };

    /* The application-wide instance (parented to the application object). */
    static BedrockSelfTest* get();

    /*
     * Starts the run on the event loop and returns immediately; the process
     * exits with the result code when the run finishes.
     */
    void start(const Options& options);

   private:
    explicit BedrockSelfTest(QObject* parent = nullptr);

    /* Runs the whole sequence step by step, then finish(). */
    void run();

    void stepVersionList();
    void stepLicensingClient();
    void stepEngine();
    void stepPackage();

    /* True while no watchdog abort and no step failure says stop. */
    bool canContinue() const;

    /* The newest Release-channel .msixvc version (or the requested id). */
    BedrockVersion::Ptr pickVersion() const;

    /*
     * Runs one task synchronously (nested event loop) and reports its
     * failure. False on failure or watchdog abort.
     */
    bool runTask(const QString& label, Task::Ptr task);

    /* ldd-based missing-library check (the licensing client links webkit2gtk). */
    QStringList missingSharedLibraries(const QString& binary) const;

    /* Runs a licensing client probe (`--version`, falling back to `--help`). */
    bool runLicensingClientProbe(const QString& binary);

    /* Records a failure (logged once here, listed again in the summary). */
    void fail(const QString& reason);

    /* The overall watchdog slot. */
    void watchdogTimeout();

    /* Prints the summary and exits the process with the result code. */
    void finish();

    Options m_options;
    BedrockVersion::Ptr m_version;
    QStringList m_failures;
    bool m_aborted = false;

    /* The currently running nested loop and task, for the watchdog. */
    QEventLoop* m_activeLoop = nullptr;
    Task::Ptr m_activeTask;
};
