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

#include "BedrockLaunchSteps.h"

#include <utility>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QThread>

#include "Application.h"
#include "BedrockArtifacts.h"
#include "BedrockAsync.h"
#include "BedrockInstallTask.h"
#include "BedrockVersionList.h"
#include "FileSystem.h"
#include "GdkPackageInstaller.h"
#include "GdkProtonEngineProvider.h"
#include "LicensingClient.h"
#include "MessageLevel.h"
#include "XodusLicensingClient.h"
#include "tasks/SequentialTask.h"

#if defined(Q_OS_WIN)
namespace {

/*
 * Asks a yes/no question from any thread. QMessageBox may only run on the
 * GUI thread (Windows in particular refuses to show a native message box
 * from a worker thread, and Qt warns about it), while the launch pipeline
 * runs parts of itself on QtConcurrent worker threads - so when this is
 * called from one of those, the dialog is marshalled to the GUI thread and
 * the worker blocks (a bounded, user-driven wait) until the answer is back.
 */
bool askYesNoOnGuiThread(const QString& title, const QString& text)
{
    if (QThread::currentThread() == QCoreApplication::instance()->thread()) {
        return QMessageBox::question(nullptr, title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    }
    bool answer = false;
    const bool invoked = QMetaObject::invokeMethod(
        QCoreApplication::instance(),
        [&answer, title, text]() {
            answer = QMessageBox::question(nullptr, title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
        },
        Qt::BlockingQueuedConnection);
    return invoked && answer;
}

/* How long the activated game process is watched at startup (see
 * watchActivatedProcess): long enough for a broken start to die, short enough
 * not to hold the launch for a game that is simply still loading. */
constexpr int kActivationWatchMs = 10 * 1000;

/*
 * The GDK-era game data folder: %APPDATA%\Minecraft Bedrock (the Phase 0
 * design's verified location, the same folder the Linux prefix mirrors under
 * drive_c/users/steamuser/AppData/Roaming).
 */
QString gdkEraDataFolder()
{
    const QString appData = qEnvironmentVariable("APPDATA");
    if (appData.isEmpty()) {
        return QString();
    }
    return FS::PathCombine(appData, QStringLiteral("Minecraft Bedrock"));
}

/*
 * The legacy UWP era's game data folder: the registered package's LocalState
 * under %LOCALAPPDATA%\Packages. The family name comes from the installed
 * package's AppUserModelID ("<family>!<application id>").
 */
QString uwpEraDataFolder(const QString& installedFullName)
{
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    if (localAppData.isEmpty() || installedFullName.isEmpty()) {
        return QString();
    }
    QString family = GdkPackageInstaller::aumidForPackage(installedFullName);
    family = family.contains(QLatin1Char('!')) ? family.section(QLatin1Char('!'), 0, 0) : QString();
    if (family.isEmpty()) {
        /* "Name_Version_Arch__PublisherId" -> "Name_PublisherId". */
        family = installedFullName.section(QLatin1Char('_'), 0, 0) + QStringLiteral("_")
                 + installedFullName.section(QLatin1Char('_'), -1);
    }
    if (family.isEmpty() || family.endsWith(QLatin1Char('_'))) {
        return QString();
    }
    return FS::PathCombine(FS::PathCombine(localAppData, QStringLiteral("Packages"), family), QStringLiteral("LocalState"));
}

/*
 * Creates the NTFS junction at linkPath that points at targetPath (junctions
 * need no administrator rights). Returns false when the junction is not in
 * place afterwards.
 */
bool createJunction(const QString& linkPath, const QString& targetPath)
{
    QProcess mklink;
    mklink.start(QStringLiteral("cmd"),
                 { QStringLiteral("/c"),
                   QStringLiteral("mklink"),
                   QStringLiteral("/J"),
                   QDir::toNativeSeparators(linkPath),
                   QDir::toNativeSeparators(targetPath) });
    if (!mklink.waitForStarted(5000) || !mklink.waitForFinished(15000)) {
        return false;
    }
    return mklink.exitCode() == 0 && QFileInfo(linkPath).isSymLink();
}

}  // namespace
#endif  // Q_OS_WIN

namespace {

/*
 * What checkVulkan() reads out of vulkaninfo's output: whether any device
 * reported an apiVersion at all, and whether any of them was 1.3-class.
 */
struct VulkanVersion {
    bool found = false;
    bool usable = false;
    int major = 0;
    int minor = 0;
};

VulkanVersion parseVulkanVersions(const QString& output)
{
    /*
     * vulkaninfo reports the device API version as "apiVersion        = 1.3.290"
     * (the "=" was missing from the earlier pattern, so every working driver
     * came out as "did not report a usable Vulkan API version"). Older SDK
     * builds print the packed form "apiVersion = 4202742 (1.2.189)" with the
     * readable version in parentheses; both are accepted. The "Vulkan
     * Instance Version" line is deliberately not read: the device is what has
     * to be 1.3-class for the D3D12 renderer.
     */
    const QList<QRegularExpression> patterns = {
        QRegularExpression(QStringLiteral("apiVersion\\s*[=:]\\s*([0-9]+)\\.([0-9]+)")),
        QRegularExpression(QStringLiteral("apiVersion\\s*[=:]\\s*[0-9]+\\s*\\(([0-9]+)\\.([0-9]+)[0-9.]*\\)")),
    };
    VulkanVersion result;
    for (const QRegularExpression& pattern : patterns) {
        QRegularExpressionMatchIterator matches = pattern.globalMatch(output);
        while (matches.hasNext()) {
            const QRegularExpressionMatch match = matches.next();
            result.found = true;
            result.major = match.captured(1).toInt();
            result.minor = match.captured(2).toInt();
            if (result.major > 1 || (result.major == 1 && result.minor >= 3)) {
                result.usable = true;
                return result;
            }
        }
    }
    return result;
}

}  // namespace

namespace {

/*
 * A net action's own status is "Requesting <url>" (NetRequest::executeTask).
 * ConcurrentTask copies it into every per-chunk TaskStepProgress of that
 * action, so it would otherwise become the label of every byte-progress line
 * and flood the log with a full URL on slow downloads (a 1.94 GiB game package
 * made ~450 of them). Such statuses are never adopted: the step stays
 * unlabeled and silent, and the enclosing task's status ("Downloading the
 * Bedrock 1.26.65.1 game package", "Downloading the GDK-Proton engine") labels
 * the byte lines instead.
 */
bool isNetActionStatus(const QString& status)
{
    return status.startsWith(QStringLiteral("Requesting ")) || status.contains(QStringLiteral("://"));
}

}  // namespace

////// BedrockTaskProgressLogger //////

BedrockTaskProgressLogger::BedrockTaskProgressLogger(QObject* parent) : QObject(parent) {}

void BedrockTaskProgressLogger::watch(const Task::Ptr& task)
{
    connect(task.get(), &Task::status, this, &BedrockTaskProgressLogger::taskStatus);
    connect(task.get(), &Task::progress, this, &BedrockTaskProgressLogger::taskProgress);
    connect(task.get(), &Task::stepProgress, this, &BedrockTaskProgressLogger::taskStepProgress);
    m_sinceLastLine.start();
}

void BedrockTaskProgressLogger::taskStatus(const QString& status)
{
    m_taskStatus = status;
    if (status.isEmpty() || status == m_lastStatusLine) {
        return;
    }
    m_lastStatusLine = status;
    emit logLine(status, MessageLevel::Launcher);
    m_sinceLastLine.start();
}

void BedrockTaskProgressLogger::taskProgress(qint64 current, qint64 total)
{
    /*
     * Byte progress of the watched task itself (a bare task wrapping a
     * NetJob reports its single transfer here). Container tasks report step
     * counts on this signal, which kMinByteProgress sorts out.
     */
    if (total < kMinByteProgress || m_taskStatus.isEmpty() || m_sinceLastLine.elapsed() < kProgressLineIntervalMs) {
        return;
    }
    const QString line = byteLine(m_taskStatus, current, total);
    if (line == m_lastProgressLine) {
        return;
    }
    m_lastProgressLine = line;
    emit logLine(line, MessageLevel::Launcher);
    m_sinceLastLine.start();
}

void BedrockTaskProgressLogger::taskStepProgress(TaskStepProgress const& step)
{
    if (step.isDone()) {
        /* Confirm finished steps that moved bytes; failures speak through the step's failure reason. */
        const QString stage = m_stepStages.take(step.uid);
        if (!stage.isEmpty() && step.state == TaskStepState::Succeeded) {
            emit logLine(tr("%1: done").arg(stage), MessageLevel::Launcher);
            m_sinceLastLine.start();
        }
        return;
    }
    const bool isBytes = step.total >= kMinByteProgress;
    if (!isBytes && !m_stepStages.contains(step.uid)) {
        /* Container counters ("Executing task 1 of 6") and unlabeled duplicates. */
        return;
    }
    const QString status = step.status.trimmed();
    if (!status.isEmpty() && !isNetActionStatus(status) && status != m_stepStages.value(step.uid)) {
        /* A new stage of a step that moves bytes: "Downloading ..." -> "Unpacking ...". */
        m_stepStages.insert(step.uid, status);
        emit logLine(tr("%1...").arg(status), MessageLevel::Launcher);
        m_sinceLastLine.start();
        return;
    }
    const QString stage = m_stepStages.value(step.uid);
    if (isBytes && !stage.isEmpty() && m_sinceLastLine.elapsed() >= kProgressLineIntervalMs) {
        const QString line = byteLine(stage, step.current, step.total);
        /* A stalled transfer must not repeat the same line every interval. */
        if (line == m_lastProgressLine) {
            return;
        }
        m_lastProgressLine = line;
        emit logLine(line, MessageLevel::Launcher);
        m_sinceLastLine.start();
    }
}

QString BedrockTaskProgressLogger::byteSize(qint64 bytes)
{
    if (bytes >= 1024 * 1024 * 1024) {
        return tr("%1 GiB").arg(QString::number(bytes / (1024.0 * 1024 * 1024), 'f', 2));
    }
    if (bytes >= 1024 * 1024) {
        return tr("%1 MiB").arg(QString::number(bytes / (1024.0 * 1024), 'f', 1));
    }
    return tr("%1 KiB").arg(QString::number(bytes / 1024.0, 'f', 0));
}

QString BedrockTaskProgressLogger::byteLine(const QString& label, qint64 current, qint64 total)
{
    if (total <= 0) {
        return tr("%1: %2").arg(label, byteSize(current));
    }
    /*
     * All three arguments must be qint64: Qt 6.11 added mixed-type qBound
     * overloads, and a mix of int literals (0, 100) with a qint64 value is
     * ambiguous against them (it broke the Arch and macOS CI builds). The
     * primary same-type overload is the only exact match now, on every Qt.
     */
    const int percent = int(qBound<qint64>(qint64(0), current * 100 / total, qint64(100)));
    return tr("%1: %2% (%3 of %4)").arg(label, QString::number(percent), byteSize(current), byteSize(total));
}

////// BedrockEnsureGameStep //////

BedrockEnsureGameStep::BedrockEnsureGameStep(LaunchTask* parent, BedrockInstance* instance) : LaunchStep(parent), m_bedrockInstance(instance)
{}

void BedrockEnsureGameStep::executeTask()
{
    const QString versionId = m_bedrockInstance->bedrockVersion();
    if (versionId.isEmpty()) {
        emitFailed(tr("This Bedrock instance has no game version selected. Pick one on the instance's Version page."));
        return;
    }
    /* The version list loads itself here (cached, non-blocking); no Version page visit is needed. */
    BedrockVersionList::get()->ensureLoaded(this, [this]() {
        if (!m_aborted) {
            resolveVersion();
        }
    });
}

void BedrockEnsureGameStep::resolveVersion()
{
    const QString versionId = m_bedrockInstance->bedrockVersion();
    const BedrockVersion::Ptr version = BedrockVersionList::get()->findBedrockVersion(versionId);
    if (!version) {
        emitFailed(tr("Bedrock version %1 is not in the version list. Check your internet connection and try again.").arg(versionId));
        return;
    }

    /*
     * The installed-game check and the Windows extras query PowerShell and the
     * file system, so they run off the UI thread; the launcher stays responsive.
     */
    BedrockAsync::runOffThread<bool>(
        this,
        [this, version, versionId]() {
            if (!BedrockInstallTask::isGameInstalled(m_bedrockInstance->instanceRoot(), version)) {
                return false;
            }
            emit logLine(tr("The Bedrock %1 game is already installed.").arg(versionId), MessageLevel::Launcher);
#if defined(Q_OS_WIN)
            /* The Windows extras (legacy registration, helper) may still be pending. */
            registerLegacyUwpPackage(version);
            deployWindowsLaunchHelper(version);
#endif
            return true;
        },
        [this](bool installed) {
            if (m_aborted) {
                return;
            }
            if (installed) {
                emitSucceeded();
            } else {
                runInstall();
            }
        });
}

bool BedrockEnsureGameStep::abort()
{
    m_aborted = true;
    if (m_installTask && m_installTask->isRunning()) {
        m_installTask->abort();
    }
    emitAborted();
    return true;
}

void BedrockEnsureGameStep::runInstall()
{
    emit logLine(tr("Installing the Bedrock %1 game files...").arg(m_bedrockInstance->bedrockVersion()), MessageLevel::Launcher);
    auto install = BedrockInstallTask::create(m_bedrockInstance);
#if defined(Q_OS_LINUX)
    /*
     * The Linux extraction inside the install needs the licensing client, and
     * until one exists nothing else downloads it. Without this the very first
     * launch staged the package again (the "stays staged" line), downloaded
     * the licensing client only in the backend step afterwards, and then ran
     * the game against a never-extracted game folder - the extraction only
     * happened on the *second* launch. Fetch the licensing client first (an
     * immediate no-op success once the verified managed copy is in place), so
     * the same launch that sets it up also extracts the game.
     */
    const QString xodusOverride = m_bedrockInstance->settings()->get("BedrockXodusPath").toString();
    QString xodusReason;
    if (XodusLicensingClient::get()->resolveBinary(xodusOverride, &xodusReason).isEmpty()) {
        auto sequence = makeShared<SequentialTask>(tr("Bedrock install (with the licensing client setup)"));
        sequence->addTask(XodusLicensingClient::get()->ensureManagedCopy());
        sequence->addTask(install);
        m_installTask = sequence;
    } else {
        m_installTask = install;
    }
#else
    m_installTask = install;
#endif
    connect(m_installTask.get(), &Task::succeeded, this, [this]() { installSucceeded(); });
    connect(m_installTask.get(), &Task::failed, this, [this](const QString& reason) { installFailed(reason); });
    /*
     * The install's own statuses and its download progress go to the launch
     * log: "Downloading the Bedrock X game package: 34% (120.4 of 354.6 MiB)"
     * instead of silence while the package bytes move.
     */
    auto* progressLog = new BedrockTaskProgressLogger(this);
    connect(progressLog, &BedrockTaskProgressLogger::logLine, this, &LaunchStep::logLine);
    progressLog->watch(m_installTask);
    m_installTask->start();
}

void BedrockEnsureGameStep::installSucceeded()
{
#if defined(Q_OS_WIN)
    const BedrockVersion::Ptr version = BedrockVersionList::get()->findBedrockVersion(m_bedrockInstance->bedrockVersion());
    if (version) {
        BedrockAsync::runOffThread<bool>(
            this,
            [this, version]() {
                registerLegacyUwpPackage(version);
                deployWindowsLaunchHelper(version);
                return true;
            },
            [this](bool) {
                if (!m_aborted) {
                    emitSucceeded();
                }
            });
        return;
    }
#endif
    emitSucceeded();
}

void BedrockEnsureGameStep::installFailed(const QString& reason)
{
    emitFailed(tr("The Bedrock game could not be installed: %1").arg(reason));
}

void BedrockEnsureGameStep::registerLegacyUwpPackage(const BedrockVersion::Ptr& version)
{
    if (version->packaging() != BedrockVersion::Packaging::Appx) {
        return;
    }
    /*
     * The loose folder registration of the legacy pipeline happens here, with
     * the instance folder committed at its final location (the registered
     * package points into it).
     */
    const QString manifestPath = FS::PathCombine(FS::PathCombine(m_bedrockInstance->instanceRoot(), QStringLiteral("game")),
                                                QStringLiteral("AppxManifest.xml"));
    const QString installed = GdkPackageInstaller::installedMinecraftPackageFullName();
    const QString expected = BedrockInstallTask::expectedWindowsPackageVersion(version);
    if (!installed.isEmpty() && !expected.isEmpty() && installed.contains(expected)) {
        emit logLine(tr("The legacy UWP package of Bedrock %1 is already registered.").arg(version->versionId()), MessageLevel::Launcher);
        return;
    }
    if (!QFileInfo::exists(manifestPath)) {
        emit logLine(tr("The extracted legacy UWP package is incomplete (no AppxManifest.xml).").arg(version->versionId()),
                     MessageLevel::Warning);
        return;
    }
    QString error;
    if (!GdkPackageInstaller::registerExtractedPackage(manifestPath, &error)) {
        emit logLine(tr("Registering the legacy UWP package failed: %1").arg(error), MessageLevel::Warning);
        emit logLine(tr("Windows developer mode must be enabled for legacy UWP versions."), MessageLevel::Warning);
    } else {
        emit logLine(tr("Registered the legacy UWP package of Bedrock %1 in developer mode.").arg(version->versionId()),
                     MessageLevel::Launcher);
    }
}

void BedrockEnsureGameStep::deployWindowsLaunchHelper(const BedrockVersion::Ptr& version)
{
    Q_UNUSED(version)
    /*
     * Optional exact-version pinning: BedrockLauncher's gamelaunchhelper.dll
     * replaces the package's own helper (which forwards to the bootstrapper
     * that auto-updates the game). Only deployed when the user points the
     * instance at a helper DLL; failures are logged, never fatal.
     */
    const QString helperSource = m_bedrockInstance->settings()->get("BedrockGdkLaunchHelperPath").toString();
    if (helperSource.isEmpty() || !QFileInfo::exists(helperSource)) {
        return;
    }
    const QString installed = GdkPackageInstaller::installedMinecraftPackageFullName();
    if (installed.isEmpty()) {
        return;
    }
    const QString packageDir = GdkPackageInstaller::installedPackageLocation(installed);
    if (packageDir.isEmpty()) {
        return;
    }
    const QString destination = FS::PathCombine(packageDir, QStringLiteral("gamelaunchhelper.dll"));
    QFile::remove(destination);
    if (QFile::copy(helperSource, destination)) {
        emit logLine(tr("Deployed the launch helper DLL that pins the exact installed version."), MessageLevel::Launcher);
    } else {
        emit logLine(tr("Could not deploy the launch helper DLL (the game may auto-update to the latest version instead)."),
                     MessageLevel::Warning);
    }
}

////// BedrockWindowsLaunchStep //////

BedrockWindowsLaunchStep::BedrockWindowsLaunchStep(LaunchTask* parent, BedrockInstance* instance)
    : LaunchStep(parent), m_bedrockInstance(instance)
{}

void BedrockWindowsLaunchStep::executeTask()
{
#if defined(Q_OS_WIN)
    const BedrockVersion::Ptr version = BedrockVersionList::get()->findBedrockVersion(m_bedrockInstance->bedrockVersion());
    if (!version) {
        emitFailed(tr("Bedrock version %1 is not known to the version list.").arg(m_bedrockInstance->bedrockVersion()));
        return;
    }
    /* Package queries and activation block, so they run off the UI thread. */
    BedrockAsync::runOffThread<QString>(
        this, [this, version]() { return launchBlocking(version); },
        [this](QString error) {
            if (error.isEmpty()) {
                emitSucceeded();
            } else {
                emitFailed(error);
            }
        });
#else
    emitFailed(tr("The Windows Bedrock backend is only available on Windows."));
#endif
}

QString BedrockWindowsLaunchStep::launchBlocking(const BedrockVersion::Ptr& version)
{
#if defined(Q_OS_WIN)
    auto postStatus = [this](const QString& text) {
        QMetaObject::invokeMethod(this, [this, text]() { setStatus(text); }, Qt::QueuedConnection);
    };

    const QString installed = GdkPackageInstaller::installedMinecraftPackageFullName();
    if (installed.isEmpty()) {
        return tr("No Bedrock game package is installed for this user. Launch failed before the game install could complete.");
    }

    /* The data profile first: the launched instance's data folder becomes the game's active one. */
    redirectGameData(version);

    if (version->packaging() == BedrockVersion::Packaging::Appx) {
        /* The legacy UWP pipeline: activation through the game's protocol. */
        postStatus(tr("Launching Bedrock %1 through its protocol").arg(version->versionId()));
        QString error;
        if (!GdkPackageInstaller::activateProtocol(QStringLiteral("minecraft:"), &error)) {
            return tr("Could not activate the registered Bedrock game: %1").arg(error);
        }
        emit logLine(tr("Requested the Bedrock %1 launch through the minecraft: protocol.").arg(version->versionId()),
                     MessageLevel::Launcher);
        return QString();
    }

    /* The GDK pipeline: activation through the installed package's AppUserModelID. */
    postStatus(tr("Launching the installed Bedrock game"));
    const QString aumid = GdkPackageInstaller::aumidForPackage(installed);
    if (aumid.isEmpty()) {
        return tr("Could not determine the AppUserModelID of the installed Bedrock package (%1).").arg(installed);
    }
    QString error;
    const qint64 pid = GdkPackageInstaller::activateAumid(aumid, QString(), &error);
    if (pid < 0) {
        return tr("Could not activate the installed Bedrock game: %1").arg(error);
    }
    emit logLine(tr("Activated the installed Bedrock game (PID %1).").arg(pid), MessageLevel::Launcher);
    /*
     * The activated PID is watched briefly: a game that dies within the first
     * seconds failed to start (missing Gaming Services, a broken entitlement,
     * a driver crash), and an activation that "succeeded" but produced no
     * running game must be reported as a failed start - not as a launch.
     */
    QString watchCause;
    if (!GdkPackageInstaller::watchActivatedProcess(pid, kActivationWatchMs, &watchCause)) {
        return tr("The activated Bedrock game did not survive the startup watch: %1").arg(watchCause);
    }
    emit logLine(tr("The activated game is still running: the launch is on track."), MessageLevel::Launcher);
    return QString();
#else
    Q_UNUSED(version)
    return tr("The Windows Bedrock backend is only available on Windows.");
#endif
}

void BedrockWindowsLaunchStep::redirectGameData(const BedrockVersion::Ptr& version)
{
#if defined(Q_OS_WIN)
    if (!m_bedrockInstance->settings()->get("BedrockSeparateGameData").toBool()) {
        emit logLine(tr("Game data: shared (this instance keeps the game's default data folder)."), MessageLevel::Launcher);
        return;
    }

    const QString installed = GdkPackageInstaller::installedMinecraftPackageFullName();
    const QString dataFolder = version->isLegacyUwp() ? uwpEraDataFolder(installed) : gdkEraDataFolder();
    if (dataFolder.isEmpty()) {
        emit logLine(tr("Game data: the game's data folder could not be determined, so it was not redirected."),
                     MessageLevel::Warning);
        return;
    }
    const QString instanceData = BedrockPaths::instanceGameDataDir(m_bedrockInstance);
    if (instanceData.isEmpty() || !FS::ensureFolderPathExists(instanceData)) {
        emit logLine(tr("Game data: this instance's data folder could not be created, so it was not redirected."),
                     MessageLevel::Warning);
        return;
    }

    const QFileInfo info(dataFolder);
    if (info.isSymLink()) {
        /* A junction in place (another instance's data): remove the link only and repoint it. */
        if (!QDir().rmdir(dataFolder)) {
            emit logLine(tr("Game data: the existing data link (%1) could not be replaced; keeping it as-is.")
                             .arg(QDir::toNativeSeparators(dataFolder)),
                         MessageLevel::Warning);
            return;
        }
    } else if (info.isDir()) {
        if (!QDir(instanceData).exists() || QDir(instanceData).isEmpty()) {
            /*
             * First redirection while the game already has data: adopt it into
             * this instance (one move on the same drive, the usual case), after
             * an explicit confirmation. This runs on the QtConcurrent worker
             * thread (see launchBlocking), so the dialog goes through
             * askYesNoOnGuiThread: a direct QMessageBox::question() here
             * crashed the launcher on Windows.
             */
            const bool moveIt = askYesNoOnGuiThread(
                tr("Move the Bedrock game data into this instance?"),
                tr("The game currently keeps its data (worlds, resource packs, "
                   "settings) in:\n%1\n\nMove it into this instance and link the game "
                   "to the instance's data folder from now on?\n\nEach Bedrock "
                   "instance then keeps its own data; the instance launched last is "
                   "the active one while several run.")
                    .arg(QDir::toNativeSeparators(dataFolder)));
            if (!moveIt) {
                emit logLine(tr("Game data: kept in the game's default folder (the instance shares it)."), MessageLevel::Launcher);
                return;
            }
            /*
             * The instance's data folder was created empty above; the rename
             * needs it out of the way (QDir::rename does not replace).
             */
            QDir().rmdir(instanceData);
            if (!QDir().rename(dataFolder, instanceData)) {
                emit logLine(tr("Game data: moving the existing data into the instance failed (different drives, perhaps); "
                               "it stays shared."),
                             MessageLevel::Warning);
                return;
            }
        } else {
            /*
             * A real folder in the way while this instance already has its own
             * data (the game recreated its folder on a reinstall): back it up
             * next to the link location and keep the instance data.
             */
            const QString backup = dataFolder + QStringLiteral(".pre-instance");
            QDir(backup).removeRecursively();
            if (!QDir().rename(dataFolder, backup)) {
                emit logLine(tr("Game data: the game's newly created data folder (%1) could not be moved aside; it stays shared.")
                                 .arg(QDir::toNativeSeparators(dataFolder)),
                             MessageLevel::Warning);
                return;
            }
            emit logLine(tr("Game data: the game's newly created folder was kept as \"%1\".")
                             .arg(QDir::toNativeSeparators(backup)),
                         MessageLevel::Launcher);
        }
    }

    if (!createJunction(dataFolder, instanceData)) {
        emit logLine(tr("Game data: linking %1 to this instance failed; the game keeps its own folder.")
                         .arg(QDir::toNativeSeparators(dataFolder)),
                     MessageLevel::Warning);
        return;
    }
    emit logLine(tr("Game data: %1 -> this instance's data folder.").arg(QDir::toNativeSeparators(dataFolder)),
                 MessageLevel::Launcher);
#else
    Q_UNUSED(version)
#endif
}

////// BedrockLinuxLaunchStep //////

/*
 * A startup failure is a non-zero game exit within this window (a play session
 * cannot end that fast); mirrors the Windows side's ~10 s activation watch.
 */
static const int kGameEarlyExitWatchMs = 10 * 1000;

/*
 * The libraries the dynamic loader cannot resolve for a native binary (the
 * "not found" lines of ldd). Empty when ldd is unavailable or everything
 * resolves: a missing ldd must never block the launch - the early-exit
 * diagnosis in gameProcessStateChanged is the backstop.
 */
static QStringList missingSharedLibraries(const QString& binary)
{
    QProcess ldd;
    ldd.start(QStringLiteral("ldd"), { binary });
    if (!ldd.waitForStarted(5000) || !ldd.waitForFinished(10 * 1000) || ldd.exitCode() != 0) {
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

/*
 * Quotes a value for safe single-quoted embedding into the launch wrapper
 * below: single quotes keep every character literal, and an embedded single
 * quote is the only one that needs the '\'' dance.
 */
static QString shellQuote(const QString& value)
{
    QString quoted = value;
    quoted.replace(QStringLiteral("'"), QStringLiteral("'\\''"));
    return QStringLiteral("'%1'").arg(quoted);
}

BedrockLinuxLaunchStep::BedrockLinuxLaunchStep(LaunchTask* parent, BedrockInstance* instance)
    : LaunchStep(parent), m_bedrockInstance(instance)
{}

void BedrockLinuxLaunchStep::executeTask()
{
#if defined(Q_OS_LINUX)
    runSetup();
#else
    emitFailed(tr("The Linux Bedrock backend (experimental) is only available on Linux."));
#endif
}

bool BedrockLinuxLaunchStep::abort()
{
    m_aborted = true;
    if (m_setupTask && m_setupTask->isRunning()) {
        m_setupTask->abort();
    }
    if (m_gameProcess.state() != LoggedProcess::NotRunning) {
        m_gameProcess.kill();
    }
    emitAborted();
    return true;
}

void BedrockLinuxLaunchStep::runSetup()
{
    /*
     * First launch downloads everything the backend needs (the engine, umu,
     * the GDK dependency DLLs and the licensing client - all hash-pinned);
     * after that this is a quick in-place check.
     */
    const QString xodusOverride = m_bedrockInstance->settings()->get("BedrockXodusPath").toString();
    QString xodusReason;
    const bool licensingReady = !XodusLicensingClient::get()->resolveBinary(xodusOverride, &xodusReason).isEmpty();
    const bool engineReady = GdkProtonEngineProvider::get()->isInstalled();

    if (licensingReady && engineReady) {
        setupFinished();
        return;
    }

    emit logLine(tr("Preparing the Bedrock Linux backend (this downloads the engine and the licensing client on first use)..."),
                 MessageLevel::Launcher);
    auto setup = makeShared<SequentialTask>(tr("Bedrock Linux backend setup"));
    if (!engineReady) {
        setup->addTask(GdkProtonEngineProvider::get()->ensureInstalled());
    }
    if (!licensingReady) {
        setup->addTask(XodusLicensingClient::get()->ensureManagedCopy());
    }
    m_setupTask = setup;
    connect(m_setupTask.get(), &Task::succeeded, this, &BedrockLinuxLaunchStep::setupFinished);
    connect(m_setupTask.get(), &Task::failed, this, &BedrockLinuxLaunchStep::setupFailed);
    /*
     * The backend setup hides two or three task layers behind "Executing task
     * 1 out of 2" (the engine sequence with its six artifacts, the licensing
     * client). The logger flattens those into the launch log: what is being
     * downloaded, how far along it is, and what unpacking finished.
     */
    auto* progressLog = new BedrockTaskProgressLogger(this);
    connect(progressLog, &BedrockTaskProgressLogger::logLine, this, &LaunchStep::logLine);
    progressLog->watch(m_setupTask);
    m_setupTask->start();
}

void BedrockLinuxLaunchStep::setupFinished()
{
    const QString xodusOverride = m_bedrockInstance->settings()->get("BedrockXodusPath").toString();
    QString xodusReason;
    const QString xodusBinary = XodusLicensingClient::get()->resolveBinary(xodusOverride, &xodusReason);
    if (xodusBinary.isEmpty()) {
        emitFailed(tr("The licensing client is not available: %1").arg(xodusReason));
        return;
    }
    const QString engineRoot = GdkProtonEngineProvider::get()->engineRoot();
    if (engineRoot.isEmpty()) {
        emitFailed(tr("The GDK-Proton engine is not installed."));
        return;
    }

    emit logLine(tr("Engine: %1").arg(engineRoot), MessageLevel::Launcher);
    emit logLine(tr("Licensing client: %1").arg(xodusBinary), MessageLevel::Launcher);
    emit logLine(tr("Backend: GDK-Proton (experimental). Achievements do not unlock; the game needs internet at every start."),
                 MessageLevel::Launcher);

    if (!checkVulkan()) {
        return;
    }
    writeRegistryToken();
    startGameProcess();
}

void BedrockLinuxLaunchStep::setupFailed(const QString& reason)
{
    emitFailed(tr("The Bedrock Linux backend could not be set up: %1").arg(reason));
}

bool BedrockLinuxLaunchStep::checkVulkan()
{
    /*
     * The D3D12-only renderer means a Vulkan 1.3-class driver is a hard
     * requirement (RADV or a current NVIDIA driver; llvmpipe and virtual GPUs
     * do not work). A missing vulkaninfo is a warning, not a stop: the driver
     * may still work.
     */
    QProcess vulkaninfo;
    vulkaninfo.start(QStringLiteral("vulkaninfo"), { QStringLiteral("--summary") });
    if (!vulkaninfo.waitForStarted(5000) || !vulkaninfo.waitForFinished(15000)) {
        vulkaninfo.kill();
        vulkaninfo.waitForFinished(3000);
        emit logLine(tr("vulkaninfo is not available on this system; skipping the Vulkan driver check (the game needs a "
                        "Vulkan 1.3-class driver)."),
                     MessageLevel::Warning);
        return true;
    }
    QString output = QString::fromUtf8(vulkaninfo.readAllStandardOutput());
    VulkanVersion version = parseVulkanVersions(output);
    /*
     * vulkaninfo builds older than the --summary option (and some erroring
     * runs) exit non-zero; the plain output carries the same apiVersion
     * lines, so give it one more chance before warning.
     */
    if (!version.found && vulkaninfo.exitCode() != 0) {
        vulkaninfo.start(QStringLiteral("vulkaninfo"), {});
        if (vulkaninfo.waitForStarted(5000) && vulkaninfo.waitForFinished(15000)) {
            output = QString::fromUtf8(vulkaninfo.readAllStandardOutput());
            version = parseVulkanVersions(output);
        }
    }
    if (version.usable) {
        emit logLine(tr("Vulkan %1.%2 found: the D3D12 renderer can run.").arg(version.major).arg(version.minor), MessageLevel::Launcher);
        return true;
    }
    if (!version.found) {
        /*
         * Still a warning, not a stop - but say what the tool reported (a
         * broken loader prints its reason to stderr) instead of a bare
         * "may fail".
         */
        const QString errorText = QString::fromUtf8(vulkaninfo.readAllStandardError()).simplified();
        QString detail;
        if (!errorText.isEmpty()) {
            detail = QStringLiteral(" (") + tr("vulkaninfo said: \"%1\"").arg(errorText.left(200)) + QStringLiteral(")");
        } else if (vulkaninfo.exitCode() != 0) {
            detail = QStringLiteral(" (") + tr("vulkaninfo exited with code %1").arg(vulkaninfo.exitCode()) + QStringLiteral(")");
        }
        emit logLine(tr("vulkaninfo did not report a usable Vulkan API version; the game may fail to start.%1").arg(detail),
                     MessageLevel::Warning);
        return true;
    }
    emitFailed(tr("No usable Vulkan 1.3 adapter was found. Minecraft Bedrock renders through D3D12 (vkd3d-proton), which needs a "
                  "Vulkan 1.3-class driver - RADV 26.1+ or an NVIDIA driver of the 595 series or newer is recommended; llvmpipe "
                  "and virtual GPUs do not work. A legacy OpenGL compatibility renderer is not part of this build."));
    return false;
}

void BedrockLinuxLaunchStep::writeRegistryToken()
{
    /*
     * Advanced: the in-game Xbox sign-in under WineGDK reads a Microsoft
     * account refresh token from the prefix registry - HKLM\Software\Wine\WineGDK,
     * value "RefreshToken" (verified against BedrockOnLinux's bol/auth.py: it
     * writes the machine hive, not the current user's - the earlier HKCU
     * write never reached the game). When the instance has one configured,
     * best-effort write it into the per-instance prefix; a failure is logged,
     * never fatal (see TESTING.md).
     */
    const QString token = m_bedrockInstance->settings()->get("BedrockMsaRefreshToken").toString();
    if (token.isEmpty()) {
        return;
    }
    const QString umuRun = GdkProtonEngineProvider::get()->umuRunPath();
    const QString prefix = BedrockPaths::instancePrefixDir(m_bedrockInstance);
    if (umuRun.isEmpty() || prefix.isEmpty()) {
        return;
    }
    QProcess reg;
    reg.setProgram(umuRun);
    reg.setArguments({ QStringLiteral("reg"),
                       QStringLiteral("add"),
                       QStringLiteral("HKLM\\") + BedrockArtifacts::winegdkTokenRegistryKey(),
                       QStringLiteral("/v"),
                       BedrockArtifacts::winegdkTokenRegistryValue(),
                       QStringLiteral("/t"),
                       QStringLiteral("REG_SZ"),
                       QStringLiteral("/d"),
                       token,
                       QStringLiteral("/f") });
    reg.setProcessEnvironment(
        GdkProtonEngineProvider::launchEnvironment(GdkProtonEngineProvider::get()->engineRoot(), prefix, BedrockPaths::xodusHomeDir(),
                                                    BedrockPaths::instanceGameDir(m_bedrockInstance)));
    reg.start();
    if (reg.waitForStarted(5000) && reg.waitForFinished(60000) && reg.exitCode() == 0) {
        emit logLine(tr("Wrote the configured Microsoft account token into the instance prefix for the in-game sign-in."),
                     MessageLevel::Launcher);
    } else {
        emit logLine(tr("Could not write the Microsoft account token into the instance prefix; the in-game sign-in may fail."),
                     MessageLevel::Warning);
    }
}

QString BedrockLinuxLaunchStep::writeLaunchWrapper(QString* reason)
{
    /*
     * "xodus-cli run <SOURCE> <WINE>" execs its <WINE> argument to run the
     * decrypted game, and that second argument is what the 10.2.0 default
     * invocation was missing (the CLI aborts during argument parsing, exit
     * code 2 - the 2026-12-04 field report). The pinned Xodus client keeps
     * the license and the XVD decryption to itself: it decrypts the game
     * executable into anonymous memory, clears FD_CLOEXEC on it, publishes
     * it through WINE_DLL_FILE_MAP and execs the <WINE> command with the NT
     * name of the decrypted executable as its first argument. The reference
     * recipe (BedrockOnLinux bol/xodus.py, wrap_encrypted_launch) stands a
     * small wrapper script there, and this mirrors it:
     *  - every mapped descriptor is copied into a file in a RAM-backed
     *    directory the Steam Linux Runtime container can also open, and the
     *    map is rewritten to those paths: a descriptor number means nothing
     *    inside the container (Wine there died with "sendmsg: Bad file
     *    descriptor"), while /dev/shm - or $XDG_RUNTIME_DIR under Flatpak,
     *    where app instances each get their own /dev/shm - is shared;
     *  - the user's real HOME is restored: the licensing client itself
     *    needs the isolated one (its token keyring lives there), but umu,
     *    the runtime and Wine keep state under the user's HOME;
     *  - umu-run is execed with the NT name in place of the game directory
     *    (the environment prepared for the game process already carries
     *    PROTONPATH, WINEPREFIX and the umu variables).
     * POSIX sh, not the reference's Python: sh is part of every Linux the
     * launcher runs on, python3 is not. The wrapper is rewritten on every
     * launch, so it always matches the paths of this machine.
     */
    const QString umuRun = GdkProtonEngineProvider::get()->umuRunPath();
    if (umuRun.isEmpty()) {
        if (reason) {
            *reason = tr("The umu-run entry point of the backend is missing.");
        }
        return QString();
    }
    const QString runDir = BedrockPaths::runDir();
    if (!FS::ensureFolderPathExists(runDir)) {
        if (reason) {
            *reason = tr("Could not create \"%1\".").arg(runDir);
        }
        return QString();
    }

    const QString userHome = QProcessEnvironment::systemEnvironment().value(QStringLiteral("HOME"));
    QString homeSetup;
    if (userHome.isEmpty()) {
        homeSetup = QStringLiteral("unset HOME\n");
    } else {
        homeSetup = QStringLiteral("HOME=%1\nexport HOME\n").arg(shellQuote(userHome));
    }

    const QString script = QStringLiteral(R"WRAPPER(#!/bin/sh
# Generated by PollyMC - rewritten on every launch, do not edit. Executed by
# "xodus-cli run <game dir> <wrapper>" after the game executable was decrypted
# into anonymous memory and published through WINE_DLL_FILE_MAP; the NT name
# of the decrypted executable is passed as the first argument. The game runs
# through umu-run in the Steam Linux Runtime, where a descriptor number means
# nothing: every mapped descriptor is copied into a RAM-backed file that
# container can open first, and the map is rewritten to those paths.

nt_name=

# The RAM-backed staging directory: /dev/shm, except under Flatpak, where app
# instances each get their own /dev/shm - there $XDG_RUNTIME_DIR is the way
# through.
stage_dir=/dev/shm
if [ -n "${FLATPAK_ID:-}" ] || [ -f /.flatpak-info ]; then
    stage_dir="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/PollyMC"
fi
mkdir -p "$stage_dir" 2>/dev/null
chmod 700 "$stage_dir" 2>/dev/null

map_in=${WINE_DLL_FILE_MAP:-}
map_out=
oldIFS=$IFS
IFS='|'
for entry in $map_in; do
    fd=${entry%%:*}
    nt=${entry#*:}
    case $fd in ''|*[!0-9]*) continue ;; esac
    staged=$(mktemp "$stage_dir/polymc-XXXXXXXX") || {
        echo "xodus-launch-wrapper: could not stage the decrypted game in $stage_dir" >&2
        exit 1
    }
    chmod 600 "$staged"
    if ! cat < "/proc/self/fd/$fd" > "$staged" 2>/dev/null; then
        rm -f "$staged"
        echo "xodus-launch-wrapper: could not read descriptor $fd of the decrypted game" >&2
        exit 1
    fi
    if [ -z "$nt_name" ]; then
        # The game executable is picked out of the map by name: naming it to
        # xodus-cli instead would mean guessing how the package spells its
        # own segment keys, and a wrong guess is fatal there.
        base=${nt##*\\}
        base=$(printf '%s' "$base" | tr '[:upper:]' '[:lower:]')
        if [ "$base" = "minecraft.windows.exe" ]; then
            nt_name=$nt
        fi
    fi
    if [ -n "$map_out" ]; then
        map_out="$map_out|$staged:$nt"
    else
        map_out="$staged:$nt"
    fi
done
IFS=$oldIFS

# The map is the certain source of the executable's NT name; the argument
# xodus-cli passes is the fallback.
if [ -z "$nt_name" ]; then
    nt_name=${1:-}
fi
if [ -z "$nt_name" ]; then
    echo "xodus-launch-wrapper: no NT executable name was passed by xodus-cli run" >&2
    exit 1
fi
if [ -n "$map_out" ]; then
    WINE_DLL_FILE_MAP=$map_out
    export WINE_DLL_FILE_MAP
fi

@HOME_SETUP@exec @UMU_RUN@ "$nt_name"
)WRAPPER")
                          .replace(QStringLiteral("@HOME_SETUP@"), homeSetup)
                          .replace(QStringLiteral("@UMU_RUN@"), shellQuote(umuRun));

    const QString wrapperPath = FS::PathCombine(runDir, QStringLiteral("xodus-launch-wrapper.sh"));
    QFile wrapper(wrapperPath);
    if (!wrapper.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (reason) {
            *reason = tr("Could not write \"%1\".").arg(wrapperPath);
        }
        return QString();
    }
    wrapper.write(script.toUtf8());
    wrapper.close();
    if (!QFile::setPermissions(wrapperPath,
                               QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner | QFileDevice::ReadGroup
                                   | QFileDevice::ExeGroup | QFileDevice::ReadOther | QFileDevice::ExeOther)) {
        if (reason) {
            *reason = tr("Could not make \"%1\" executable.").arg(wrapperPath);
        }
        return QString();
    }
    return wrapperPath;
}

void BedrockLinuxLaunchStep::startGameProcess()
{
    const QString xodusOverride = m_bedrockInstance->settings()->get("BedrockXodusPath").toString();
    QString xodusReason;
    const QString xodusBinary = XodusLicensingClient::get()->resolveBinary(xodusOverride, &xodusReason);
    if (xodusBinary.isEmpty()) {
        emitFailed(tr("The licensing client is not available: %1").arg(xodusReason));
        return;
    }
    const QString engineRoot = GdkProtonEngineProvider::get()->engineRoot();
    const QString prefix = BedrockPaths::instancePrefixDir(m_bedrockInstance);
    const QString gameDir = BedrockPaths::instanceGameDir(m_bedrockInstance);
    if (engineRoot.isEmpty() || prefix.isEmpty() || gameDir.isEmpty()) {
        emitFailed(tr("The Bedrock Linux backend is not set up (engine, prefix or game directory missing)."));
        return;
    }
    if (!FS::ensureFolderPathExists(prefix)) {
        emitFailed(tr("Could not create the per-instance Wine prefix."));
        return;
    }

    const QProcessEnvironment environment =
        GdkProtonEngineProvider::launchEnvironment(engineRoot, prefix, BedrockPaths::xodusHomeDir(), gameDir);

    /*
     * Default invocation: the licensing client starts the encrypted game. Its
     * "run" takes TWO arguments - the game directory (the encrypted package)
     * and the command it execs the decrypted game through - so the default
     * hands it the launcher-owned wrapper script; the environment prepared
     * above carries the WINEPREFIX/PROTONPATH that wrapper's umu-run uses.
     * The command stays overridable per instance for advanced setups
     * (TESTING.md documents the placeholders).
     */
    QString command = m_bedrockInstance->settings()->get("BedrockLinuxLaunchCommand").toString();
    if (command.isEmpty()) {
        command = QStringLiteral("{xodus} run {game_dir} {wrapper}");
    }
    QString launchWrapper;
    if (command.contains(QStringLiteral("{wrapper}"))) {
        QString wrapperReason;
        launchWrapper = writeLaunchWrapper(&wrapperReason);
        if (launchWrapper.isEmpty()) {
            emitFailed(tr("Could not write the launch wrapper the decrypted game runs through: %1").arg(wrapperReason));
            return;
        }
    }
    command.replace(QStringLiteral("{umu_run}"), GdkProtonEngineProvider::get()->umuRunPath());
    command.replace(QStringLiteral("{engine}"), engineRoot);
    command.replace(QStringLiteral("{prefix}"), prefix);
    command.replace(QStringLiteral("{xodus}"), xodusBinary);
    command.replace(QStringLiteral("{game_dir}"), gameDir);
    command.replace(QStringLiteral("{wrapper}"), launchWrapper);

    const QStringList pieces = command.split(' ', Qt::SkipEmptyParts);
    if (pieces.isEmpty()) {
        emitFailed(tr("The configured Bedrock launch command is empty."));
        return;
    }

    /*
     * The licensing client is a native binary: verify that every library its
     * dynamic loader needs resolves before starting it, so a missing system
     * dependency (classically webkit2gtk 4.1) fails here with the exact
     * libraries and the distribution package names instead of a bare
     * "exit code 127" after start (the 2026-12-04 field report).
     */
    if (command.contains(xodusBinary)) {
        const QStringList missing = missingSharedLibraries(xodusBinary);
        if (!missing.isEmpty()) {
            emitFailed(tr("The Bedrock game process could not start: these system libraries of the licensing client "
                          "do not resolve: %1.\n"
                          "Install them with the distribution's webkit2gtk 4.1 package - Debian/Ubuntu: sudo apt "
                          "install libwebkit2gtk-4.1-0, Fedora: sudo dnf install webkit2gtk4.1, Arch: sudo pacman -S "
                          "webkit2gtk-4.1, openSUSE: sudo zypper in libwebkit2gtk-4_1-0, Alpine: sudo apk add "
                          "webkit2gtk-4.1, Void: sudo xbps-install webkit2gtk, Gentoo: emerge net-libs/webkit-gtk; "
                          "on NixOS prebuilt binaries need nix-ld or an FHS environment. Then start the game again.")
                           .arg(missing.join(QStringLiteral(", "))));
            return;
        }
    }

    emit logLine(tr("Launch command: %1").arg(pieces.join(QStringLiteral(" "))), MessageLevel::Launcher);

    m_gameProcess.setProcessEnvironment(environment);
    m_gameProcess.setProgram(pieces.first());
    m_gameProcess.setArguments(pieces.mid(1));
    connect(&m_gameProcess, &LoggedProcess::log, this, &BedrockLinuxLaunchStep::gameLogLines);
    connect(&m_gameProcess, &LoggedProcess::stateChanged, this, &BedrockLinuxLaunchStep::gameProcessStateChanged);
    m_lastLoaderError.clear();
    m_gameElapsed.start();
    m_gameProcess.start();

    setStatus(tr("Bedrock is running (experimental)"));
}

void BedrockLinuxLaunchStep::gameLogLines(const QStringList& lines, MessageLevel level)
{
    if (lines.isEmpty()) {
        return;
    }
    /* Remember the most recent dynamic-loader error for the early-exit diagnosis. */
    for (const QString& line : lines) {
        if (line.contains(QStringLiteral("error while loading shared libraries")) ||
            line.contains(QStringLiteral("cannot open shared object file"))) {
            m_lastLoaderError = line.trimmed();
        }
    }
    emit logLines(lines, level);
}

void BedrockLinuxLaunchStep::gameProcessStateChanged(LoggedProcess::State state)
{
    switch (state) {
        case LoggedProcess::Starting:
        case LoggedProcess::Running:
            break;
        case LoggedProcess::FailedToStart:
            emitFailed(tr("The Bedrock game process could not be started. Check the launch command above and the licensing "
                          "client's login state (run \"%1 login\" once).")
                           .arg(m_gameProcess.program()));
            break;
        case LoggedProcess::Finished: {
            /*
             * A non-zero exit within the watch window is a startup failure
             * (a play session cannot end that fast), not a success: the
             * classic case is the loader's exit 127 when a system library is
             * missing. Zero exits, or a longer session, end normally.
             */
            const int exitCode = m_gameProcess.exitCode();
            if (exitCode != 0 && m_gameElapsed.isValid() && m_gameElapsed.elapsed() < kGameEarlyExitWatchMs) {
                diagnoseEarlyGameExit(exitCode);
                break;
            }
            emit logLine(tr("The game process finished (exit code %1).").arg(exitCode), MessageLevel::Launcher);
            emitSucceeded();
            break;
        }
        case LoggedProcess::Crashed:
            emitFailed(tr("The game process crashed (exit code %1).").arg(m_gameProcess.exitCode()));
            break;
        case LoggedProcess::Aborted:
            break;
        default:
            break;
    }
}

void BedrockLinuxLaunchStep::diagnoseEarlyGameExit(int exitCode)
{
    /*
     * The game died right after starting. Diagnose the loader/exec error
     * codes; the loader's own message line (captured in gameLogLines) is the
     * most precise evidence, so quote it when there is one.
     */
    QString detail;
    if (!m_lastLoaderError.isEmpty()) {
        detail = tr("\nThe game's last output line was: %1").arg(m_lastLoaderError);
    }
    if (exitCode == 127) {
        emitFailed(tr("The game process exited with code 127 right after starting: a shared library or interpreter of "
                      "the licensing client or the engine does not resolve on this system.%1\n"
                      "Install the distribution's webkit2gtk 4.1 package (Debian/Ubuntu: libwebkit2gtk-4.1-0, Fedora: "
                      "webkit2gtk4.1, Arch: webkit2gtk-4.1, openSUSE: libwebkit2gtk-4_1-0, Alpine: webkit2gtk-4.1, "
                      "Void: webkit2gtk, Gentoo: net-libs/webkit-gtk; on NixOS prebuilt binaries need nix-ld or an FHS "
                      "environment) and start the game again.")
                       .arg(detail));
        return;
    }
    if (exitCode == 126) {
        emitFailed(tr("The game process exited with code 126 right after starting: a binary is present but cannot be "
                      "executed (permissions or a missing interpreter).%1")
                       .arg(detail));
        return;
    }
    emitFailed(tr("The game process exited with code %1 right after starting; it never reached a playable state.%2\n"
                  "Check the game's log lines above and the licensing client's login state (run \"%3 login\" once).")
                   .arg(QString::number(exitCode))
                   .arg(detail)
                   .arg(m_gameProcess.program()));
}

////// BedrockSkinSyncStep //////

#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
namespace {

/*
 * The fixed identifiers of the generated personal skin pack. The game keys the
 * player's selected skin by these (the pack's serialize name plus the skin's
 * localization name), so they must stay stable: a pack re-synced with new
 * texture bytes then updates the selected skin without re-picking it in the
 * dressing room. The exact persistence-key format is flagged for on-device
 * verification in TESTING.md.
 */
const QString kSkinPackSerializeName = QStringLiteral("launcher_personal");
const QString kSkinPackSkinName = QStringLiteral("launcher_skin");
const QString kSkinTextureFileName = QStringLiteral("launcher_skin.png");
const QString kCapeTextureFileName = QStringLiteral("launcher_cape.png");

/* True when the file exists and decodes as a PNG image. */
bool isReadablePng(const QString& path, QSize* size)
{
    QImageReader reader(path);
    if (!reader.canRead()) {
        return false;
    }
    const QSize decoded = reader.size();
    if (size) {
        *size = decoded;
    }
    return !decoded.isEmpty();
}

}  // namespace
#endif  // Q_OS_WIN || Q_OS_LINUX

BedrockSkinSyncStep::BedrockSkinSyncStep(LaunchTask* parent, BedrockInstance* instance)
    : LaunchStep(parent), m_bedrockInstance(instance)
{}

void BedrockSkinSyncStep::executeTask()
{
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    const QString skinPath = m_bedrockInstance->settings()->get("BedrockSkinPath").toString();
    const QString capePath = m_bedrockInstance->settings()->get("BedrockCapePath").toString();

    /* Nothing configured: the step stays quiet and the game uses whatever it has. */
    if (skinPath.isEmpty() && capePath.isEmpty()) {
        emitSucceeded();
        return;
    }
    if (!m_bedrockInstance->settings()->get("BedrockSyncSkinPack").toBool()) {
        emit logLine(tr("Skin pack sync: disabled in this instance's settings, the launcher-chosen skin was not synced."),
                     MessageLevel::Launcher);
        emitSucceeded();
        return;
    }
    if (skinPath.isEmpty()) {
        emitFailed(tr("A cape is configured for this instance but no skin is: a Bedrock cape rides on a skin entry, "
                      "so set the skin PNG too (or clear the cape)."));
        return;
    }

    setStatus(tr("Syncing this instance's skin"));

    QSize skinSize;
    if (!isReadablePng(skinPath, &skinSize)) {
        emitFailed(tr("The configured skin file is not a readable PNG image:\n%1").arg(skinPath));
        return;
    }
    /*
     * Classic skins are 64x64 (legacy: 64x32). Anything else is most likely a
     * mistake (screenshots, the wrong PNG), so the sync refuses it instead of
     * shipping a texture the game would show as garbage.
     */
    if (skinSize != QSize(64, 64) && skinSize != QSize(64, 32)) {
        emitFailed(tr("The configured skin is %1x%2 pixels; a Bedrock skin must be 64x64 (or the legacy 64x32).")
                       .arg(skinSize.width())
                       .arg(skinSize.height()));
        return;
    }
    if (!capePath.isEmpty() && !isReadablePng(capePath, nullptr)) {
        emitFailed(tr("The configured cape file is not a readable PNG image:\n%1").arg(capePath));
        return;
    }

    const QString packDir = packDestinationDir();
    if (packDir.isEmpty()) {
        emitFailed(tr("The skin pack could not be synced: the game's data folder could not be determined. "
                      "Launch the game once first, then try again."));
        return;
    }
    if (!FS::ensureFolderPathExists(packDir)) {
        emitFailed(tr("The skin pack folder could not be created:\n%1").arg(packDir));
        return;
    }

    /* The pack files are rewritten on every start, so launcher-side changes always reach the game. */
    const bool copiedSkin = copyIfDifferent(skinPath, FS::PathCombine(packDir, kSkinTextureFileName));
    if (!copiedSkin) {
        emitFailed(tr("The skin texture could not be copied into the game data folder."));
        return;
    }
    if (!capePath.isEmpty() && !copyIfDifferent(capePath, FS::PathCombine(packDir, kCapeTextureFileName))) {
        emitFailed(tr("The cape texture could not be copied into the game data folder."));
        return;
    }
    if (!writeSkinPackJson(packDir, !capePath.isEmpty())) {
        emitFailed(tr("The skin pack's skins.json could not be written into the game data folder."));
        return;
    }

    const QString armModel = m_bedrockInstance->settings()->get("BedrockSkinArmModel").toString();
    emit logLine(tr("Skin pack synced: %1 arms (%2 model)%3.")
                     .arg(armModel == QStringLiteral("slim") ? tr("slim") : tr("classic"),
                          armModel == QStringLiteral("slim") ? QStringLiteral("customSlim") : QStringLiteral("custom"))
                     .arg(capePath.isEmpty() ? QString() : tr(" with the launcher-chosen cape")),
                 MessageLevel::Launcher);
    emit logLine(tr("Select it once in the game's dressing room; the pack keeps the same identity, so later syncs update it."),
                 MessageLevel::Launcher);
    emitSucceeded();
#else
    emitSucceeded();
#endif
}

QString BedrockSkinSyncStep::packDestinationDir()
{
#if defined(Q_OS_WIN)
    /*
     * The pack must land in the game's active data folder:
     *  - per-instance data on: the instance's gamedata folder (the junction
     *    the platform step creates right after this points the game at it);
     *  - per-instance data off: the game's own default folder (GDK era:
     *    %APPDATA%\Minecraft Bedrock; legacy UWP era: the package's
     *    LocalState, resolved through the installed package).
     */
    const bool separateData = m_bedrockInstance->settings()->get("BedrockSeparateGameData").toBool();
    QString dataFolder;
    if (separateData) {
        dataFolder = BedrockPaths::instanceGameDataDir(m_bedrockInstance);
    } else {
        const BedrockVersion::Ptr version = BedrockVersionList::get()->findBedrockVersion(m_bedrockInstance->bedrockVersion());
        const QString installed = GdkPackageInstaller::installedMinecraftPackageFullName();
        dataFolder = (version && version->isLegacyUwp()) ? uwpEraDataFolder(installed) : gdkEraDataFolder();
    }
    if (dataFolder.isEmpty()) {
        return QString();
    }
    return FS::PathCombine(FS::PathCombine(FS::PathCombine(dataFolder, QStringLiteral("games"),
                                                           QStringLiteral("com.mojang")),
                                          QStringLiteral("skin_packs")),
                           kSkinPackSerializeName);
#elif defined(Q_OS_LINUX)
    /*
     * The Linux backend's game data lives inside the per-instance Wine prefix
     * (the WineGDK game is a Windows GDK title): the game's data folder
     * mirrors under AppData\Roaming\Minecraft Bedrock. [U] in TESTING.md.
     */
    const QString prefix = BedrockPaths::instancePrefixDir(m_bedrockInstance);
    if (prefix.isEmpty()) {
        return QString();
    }
    const QString dataFolder = FS::PathCombine(FS::PathCombine(FS::PathCombine(FS::PathCombine(prefix, QStringLiteral("drive_c")),
                                                                             QStringLiteral("users")),
                                                             QStringLiteral("steamuser")),
                                              QStringLiteral("AppData/Roaming/Minecraft Bedrock"));
    return FS::PathCombine(FS::PathCombine(FS::PathCombine(dataFolder, QStringLiteral("games"),
                                                           QStringLiteral("com.mojang")),
                                          QStringLiteral("skin_packs")),
                           kSkinPackSerializeName);
#else
    return QString();
#endif
}

bool BedrockSkinSyncStep::copyIfDifferent(const QString& source, const QString& destination)
{
    if (QFile::exists(destination)) {
        QFile::remove(destination);
    }
    return QFile::copy(source, destination);
}

bool BedrockSkinSyncStep::writeSkinPackJson(const QString& packDir, bool withCape)
{
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    /*
     * The skins.json shape follows Microsoft's skin pack reference
     * (serialize_name / localization_name / skins[] with localization_name,
     * geometry, texture, type); the "cape" field is the community-documented
     * way a cape texture rides on a skin entry (see TESTING.md). The geometry
     * picks the arm model: geometry.humanoid.custom is the classic (Steve,
     * 4-pixel) model, geometry.humanoid.customSlim the slim (Alex, 3-pixel)
     * one.
     */
    const QString armModel = m_bedrockInstance->settings()->get("BedrockSkinArmModel").toString();
    const bool slim = armModel.compare(QStringLiteral("slim"), Qt::CaseInsensitive) == 0;
    const QString geometry = slim ? QStringLiteral("geometry.humanoid.customSlim") : QStringLiteral("geometry.humanoid.custom");

    QJsonObject skin;
    skin.insert(QStringLiteral("localization_name"), kSkinPackSkinName);
    skin.insert(QStringLiteral("geometry"), geometry);
    skin.insert(QStringLiteral("texture"), kSkinTextureFileName);
    if (withCape) {
        skin.insert(QStringLiteral("cape"), kCapeTextureFileName);
    }
    skin.insert(QStringLiteral("type"), QStringLiteral("free"));

    QJsonObject root;
    root.insert(QStringLiteral("serialize_name"), kSkinPackSerializeName);
    root.insert(QStringLiteral("localization_name"), kSkinPackSerializeName);
    root.insert(QStringLiteral("skins"), QJsonArray{ skin });

    const QString jsonPath = FS::PathCombine(packDir, QStringLiteral("skins.json"));
    QFile jsonFile(jsonPath);
    if (!jsonFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    jsonFile.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    jsonFile.close();

    /* The pack's texts: the dressing room shows these names. */
    const QString textsDir = FS::PathCombine(packDir, QStringLiteral("texts"));
    if (!FS::ensureFolderPathExists(textsDir)) {
        return false;
    }
    QFile langFile(FS::PathCombine(textsDir, QStringLiteral("en_US.lang")));
    if (!langFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    langFile.write(QStringLiteral("skinpack.%1=Launcher skin\nskin.%1.%2=Launcher skin\n")
                       .arg(kSkinPackSerializeName, kSkinPackSkinName)
                       .toUtf8());
    langFile.close();

    QFile languagesFile(FS::PathCombine(textsDir, QStringLiteral("languages.json")));
    if (!languagesFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    languagesFile.write(QJsonDocument(QJsonArray{ QStringLiteral("en_US") }).toJson(QJsonDocument::Compact));
    languagesFile.close();
    return true;
#else
    /*
     * No Bedrock backend on this platform (macOS): executeTask() short-circuits
     * before reaching this helper, this stub only keeps the file compiling.
     */
    Q_UNUSED(packDir);
    Q_UNUSED(withCape);
    return true;
#endif
}
