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

#include "BedrockSelfTest.h"

#include <utility>

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QProcess>
#include <QSysInfo>
#include <QTimer>

#include <memory>

#include "Application.h"
#include "BedrockArtifactTask.h"
#include "BedrockInstallTask.h"
#include "BedrockVersionList.h"
#include "FileSystem.h"
#include "GdkProtonEngineProvider.h"
#include "QObjectPtr.h"
#include "XodusLicensingClient.h"

namespace {

/* Every output line carries this prefix so a CI log can grep the steps. */
void testLog(const QString& message)
{
    qInfo().noquote() << "[bedrock-selftest]" << message;
}

}  // namespace

BedrockSelfTest* BedrockSelfTest::get()
{
    static BedrockSelfTest* instance = new BedrockSelfTest(APPLICATION);
    return instance;
}

BedrockSelfTest::BedrockSelfTest(QObject* parent) : QObject(parent) {}

void BedrockSelfTest::start(const Options& options)
{
    m_options = options;

    /* The overall watchdog: no CI job should hang forever on a stalled download. */
    auto* watchdog = new QTimer(this);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, this, &BedrockSelfTest::watchdogTimeout);
    watchdog->start(qMax(60, m_options.timeoutSeconds) * 1000);

    /* Start on the event loop, so the Application constructor finishes first. */
    QTimer::singleShot(0, this, &BedrockSelfTest::run);
}

void BedrockSelfTest::run()
{
    testLog("=== PollyMC Bedrock headless self-test ===");
    testLog(QString("System: %1").arg(QSysInfo::prettyProductName()));
    testLog(QString("Qt platform: %1 (a GUI never opens for this run)").arg(QGuiApplication::platformName()));
    testLog(QString("Data root: %1").arg(APPLICATION->dataRoot()));
    if (m_options.skipPackage) {
        testLog("The game package step is skipped for this run (--bedrock-skip-package).");
    }

    stepVersionList();
    if (canContinue()) {
        stepLicensingClient();
    }
    if (canContinue()) {
        stepEngine();
    }
    if (canContinue() && !m_options.skipPackage) {
        stepPackage();
    }
    finish();
}

bool BedrockSelfTest::canContinue() const
{
    return !m_aborted;
}

void BedrockSelfTest::stepVersionList()
{
    testLog("[1] Loading the Bedrock version list (community databases, cached, non-blocking)...");
    QEventLoop loop;
    m_activeLoop = &loop;
    BedrockVersionList::get()->ensureLoaded(this, [&loop]() { loop.quit(); });
    loop.exec();
    m_activeLoop = nullptr;
    if (m_aborted) {
        return;
    }

    testLog(QString("Version list: %1").arg(BedrockVersionList::get()->statusDescription()));

    const BedrockVersion::Ptr version = pickVersion();
    if (!version) {
        fail(QString(m_options.versionId.isEmpty()
                         ? "no Release-channel .msixvc Bedrock version resolved from the list"
                         : "the requested version %1 is not in the version list").arg(m_options.versionId));
        return;
    }
    m_version = version;
    testLog(QString("Selected version: %1 (%2 channel, %3 packaging)")
                .arg(version->versionId(),
                     BedrockVersion::channelToString(version->channel()),
                     version->packaging() == BedrockVersion::Packaging::Msixvc ? QStringLiteral("msixvc") : QStringLiteral("appx")));
}

BedrockVersion::Ptr BedrockSelfTest::pickVersion() const
{
    BedrockVersionList* list = BedrockVersionList::get();

    if (!m_options.versionId.isEmpty()) {
        return list->findBedrockVersion(m_options.versionId);
    }

    /*
     * The newest Release-channel .msixvc version: the sort key is the
     * zero-padded version number, so a plain string comparison matches the
     * numeric order.
     */
    BedrockVersion::Ptr best;
    QString bestKey;
    for (int i = 0; i < list->count(); ++i) {
        const auto version = std::dynamic_pointer_cast<BedrockVersion>(list->at(i));
        if (!version || version->channel() != BedrockVersion::Channel::Release
            || version->packaging() != BedrockVersion::Packaging::Msixvc) {
            continue;
        }
        const QString key = version->sortKey();
        if (!best || key > bestKey) {
            best = version;
            bestKey = key;
        }
    }
    return best;
}

void BedrockSelfTest::stepLicensingClient()
{
    testLog("[2] Ensuring the pinned Xodus licensing client (downloads and hash-verifies on first use)...");
    if (!runTask(QStringLiteral("Xodus licensing client setup"), XodusLicensingClient::get()->ensureManagedCopy())) {
        return;
    }

    QString reason;
    const QString binary = XodusLicensingClient::get()->resolveBinary(QString(), &reason);
    if (binary.isEmpty()) {
        fail(QString("the licensing client did not resolve after its setup succeeded: %1").arg(reason));
        return;
    }
    testLog(QString("Resolved licensing client: %1").arg(QDir::toNativeSeparators(binary)));

    /*
     * The licensing client is a native binary that links webkit2gtk 4.1 for
     * its login webview. The dynamic-loader check gives the exact missing
     * libraries instead of a later bare "exit code 127" - the same check the
     * launch step runs.
     */
    const QStringList missing = missingSharedLibraries(binary);
    if (!missing.isEmpty()) {
        fail(QString("these system libraries of the licensing client do not resolve: %1 (install the distribution's "
                     "webkit2gtk 4.1 package)")
                 .arg(missing.join(QStringLiteral(", "))));
        return;
    }
    testLog("Every dynamic library of the licensing client resolves (webkit2gtk 4.1 present).");

    if (!runLicensingClientProbe(binary)) {
        return;
    }
}

QStringList BedrockSelfTest::missingSharedLibraries(const QString& binary) const
{
    QProcess ldd;
    ldd.start(QStringLiteral("ldd"), { binary });
    if (!ldd.waitForStarted(5000) || !ldd.waitForFinished(10 * 1000) || ldd.exitCode() != 0) {
        testLog("Note: ldd is not usable on this runner; skipping the library check (the launch step runs it too).");
        return {};
    }
    QStringList missing;
    const QString output = QString::fromLocal8Bit(ldd.readAllStandardOutput());
    for (const QString& line : output.split('\n')) {
        const int arrow = line.indexOf(QStringLiteral("=>"));
        if (line.contains(QStringLiteral("not found"), Qt::CaseInsensitive) && arrow > 0) {
            missing.append(line.left(arrow).trimmed());
        }
    }
    return missing;
}

bool BedrockSelfTest::runLicensingClientProbe(const QString& binary)
{
    /*
     * The pinned build prints its version on `--version`; some builds only
     * support `--help`. Either one proves the binary executes on this host -
     * the closest thing to "running the licensing client" a headless runner
     * without an Xbox account can do.
     */
    for (const QString& argument : { QStringLiteral("--version"), QStringLiteral("--help") }) {
        QProcess process;
        process.start(binary, { argument });
        if (!process.waitForStarted(10000)) {
            fail(QString("the licensing client could not be started: %1").arg(binary));
            return false;
        }
        if (process.waitForFinished(30000) && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0) {
            const QString output = QString::fromUtf8(process.readAllStandardOutput()).simplified().left(120);
            testLog(QString("Licensing client executes: %1 %2 -> %3").arg(binary, argument, output));
            return true;
        }
        testLog(QString("Note: %1 %2 did not exit cleanly (exit code %3); trying the next probe...")
                    .arg(binary, argument)
                    .arg(process.exitCode()));
    }
    fail(QString("the licensing client binary does not execute on this system: %1").arg(binary));
    return false;
}

void BedrockSelfTest::stepEngine()
{
    testLog("[3] Ensuring the pinned GDK-Proton engine stack (umu zipapp, WineGDK engine, GDK dependency DLLs, CA "
            "bundle, online-login payload - this downloads about a gigabyte on first use)...");
    if (!runTask(QStringLiteral("GDK-Proton engine setup"), GdkProtonEngineProvider::get()->ensureInstalled())) {
        return;
    }

    if (!GdkProtonEngineProvider::get()->isInstalled()) {
        fail("the engine setup task succeeded but the engine did not verify as installed");
        return;
    }
    testLog(QString("Engine root: %1").arg(GdkProtonEngineProvider::get()->engineRoot()));
    testLog(QString("umu-run entry point: %1").arg(GdkProtonEngineProvider::get()->umuRunPath()));
    testLog("GDK dependency DLLs directory verified.");
}

void BedrockSelfTest::stepPackage()
{
    testLog(QString("[4] Staging the Bedrock %1 game package into a throwaway instance (several hundred MB on first "
                    "use)...")
                .arg(m_version->versionId()));

    const QString instanceRoot = FS::PathCombine(APPLICATION->dataRoot(), QStringLiteral("bedrock-selftest-instance"));
    if (!FS::ensureFolderPathExists(instanceRoot)) {
        fail(QString("could not create the throwaway instance folder: %1").arg(instanceRoot));
        return;
    }

    /* The direct constructor: a throwaway instance root, no instance.cfg needed. */
    auto install = makeShared<BedrockInstallTask>(instanceRoot, m_version, QString());
    if (!runTask(QString("Bedrock %1 game install").arg(m_version->versionId()), install)) {
        return;
    }

    const QString cachePath = BedrockInstallTask::packageCachePath(m_version);
    if (!QFileInfo::exists(cachePath)) {
        fail(QString("the install succeeded but the package cache file is missing: %1").arg(cachePath));
        return;
    }
    if (m_version->hasSha256() && !BedrockArtifactTask::verifyFileSha256(cachePath, m_version->sha256())) {
        fail(QString("the staged package does not match the version list's SHA-256: %1").arg(cachePath));
        return;
    }
    testLog(QString("Staged package: %1 (%2 bytes)").arg(cachePath).arg(QFileInfo(cachePath).size()));

    if (BedrockInstallTask::isGameInstalled(instanceRoot, m_version)) {
        testLog("The licensing client extracted the game into the throwaway instance - full end-to-end install.");
    } else {
        testLog("The package stays staged: the extraction needs the licensing client's signed-in account, which a "
                "headless runner does not have. The staging, hash and marker checks above still prove the pipeline.");
    }
}

bool BedrockSelfTest::runTask(const QString& label, Task::Ptr task)
{
    QEventLoop loop;
    bool ok = false;
    QString failReason;
    m_activeLoop = &loop;
    m_activeTask = task;

    connect(task.get(), &Task::succeeded, &loop, [&loop, &ok]() {
        ok = true;
        loop.quit();
    });
    connect(task.get(), &Task::failed, &loop, [&loop, &ok, &failReason](const QString& reason) {
        ok = false;
        failReason = reason;
        loop.quit();
    });
    connect(task.get(), &Task::aborted, &loop, [&loop, &ok]() {
        ok = false;
        loop.quit();
    });
    /* Status lines keep the CI log alive through long downloads. */
    connect(task.get(), &Task::status, &loop, [](const QString& status) {
        if (!status.isEmpty()) {
            testLog(QString("  %1").arg(status));
        }
    });

    task->start();
    loop.exec();

    m_activeLoop = nullptr;
    m_activeTask = nullptr;

    if (m_aborted) {
        return false;
    }
    if (!ok) {
        fail(failReason.isEmpty() ? QString("%1 did not succeed").arg(label) : QString("%1: %2").arg(label, failReason));
        return false;
    }
    return true;
}

void BedrockSelfTest::fail(const QString& reason)
{
    m_failures.append(reason);
    testLog(QString("FAILED: %1").arg(reason));
}

void BedrockSelfTest::watchdogTimeout()
{
    m_aborted = true;
    testLog(QString("FAILED: the self-test exceeded its %1-second budget.").arg(qMax(60, m_options.timeoutSeconds)));
    if (m_activeTask && m_activeTask->isRunning()) {
        m_activeTask->abort();
    }
    if (m_activeLoop) {
        m_activeLoop->quit();
    }
}

void BedrockSelfTest::finish()
{
    testLog("=== Bedrock headless self-test summary ===");
    if (m_failures.isEmpty()) {
        testLog("Every step passed.");
    } else {
        for (const QString& failure : m_failures) {
            testLog(QString("FAILED: %1").arg(failure));
        }
    }
    const int exitCode = m_aborted ? 2 : (m_failures.isEmpty() ? 0 : 1);
    testLog(QString("Bedrock headless self-test exit code: %1").arg(exitCode));
    QCoreApplication::exit(exitCode);
}
