// SPDX-FileCopyrightText: 2022 Sefa Eyeoglu <contact@scrumplex.net>
//
// SPDX-License-Identifier: GPL-3.0-only AND Apache-2.0

/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
 *  Copyright (C) 2022 Lenny McLennington <lenny@sneed.church>
 *  Copyright (C) 2022 Tayou <git@tayou.org>
 *  Copyright (C) 2023 TheKodeToad <TheKodeToad@proton.me>
 *  Copyright (C) 2023 Rachel Powers <508861+Ryex@users.noreply.github.com>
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

#include "Application.h"
#include "logs/AnonymizeLog.h"

#include <QSettings>

#include "BuildConfig.h"
#include "CrashMarker.h"

#include "DataMigrationTask.h"
#include "java/JavaInstallList.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/PackProfile.h"
#include "net/PasteUpload.h"
#include "tasks/Task.h"
#include "tools/GenericProfiler.h"
#include "ui/InstanceWindow.h"
#include "ui/MainWindow.h"
#include "ui/ToolTipFilter.h"
#include "ui/ViewLogWindow.h"

#include "ui/dialogs/ProgressDialog.h"
#include "ui/instanceview/AccessibleInstanceView.h"

#include "ui/pages/BasePageProvider.h"
#include "ui/pages/global/APIPage.h"
#include "ui/pages/global/AdvancedPage.h"
#include "ui/pages/global/AccountListPage.h"
#include "ui/pages/global/AppearancePage.h"
#include "ui/pages/global/ExternalToolsPage.h"
#include "ui/pages/global/FoldersPage.h"
#include "ui/pages/global/InstancesPage.h"
#include "ui/pages/global/DeveloperPage.h"
#include "ui/pages/global/JavaPage.h"
#include "ui/pages/global/LanguagePage.h"
#include "ui/widgets/SplashScreen.h"
#include "ui/pages/global/LauncherPage.h"
#include "ui/pages/global/MinecraftPage.h"
#include "ui/pages/global/ModsPage.h"
#include "ui/pages/global/ProxyPage.h"

#include "ui/setupwizard/AutoJavaWizardPage.h"
#include "ui/setupwizard/JavaWizardPage.h"
#include "ui/setupwizard/LanguageWizardPage.h"
#include "ui/setupwizard/LoginWizardPage.h"
#include "ui/setupwizard/PasteWizardPage.h"
#include "ui/setupwizard/SetupWizard.h"
#include "ui/setupwizard/ThemeWizardPage.h"

#include "ui/dialogs/CustomMessageBox.h"


#include "ui/pagedialog/PageDialog.h"

#include "ui/themes/ThemeManager.h"

#include "ApplicationMessage.h"

#include <iostream>
#include <mutex>

#if defined(Q_OS_WIN)
#include <atomic>
#endif

#include <QAccessible>
#include <QCheckBox>
#include <QCommandLineParser>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QIcon>
#include <QLibraryInfo>
#include <QList>
#include <QNetworkAccessManager>
#include <QPainter>
#include <QStringList>
#include <QStringLiteral>
#include <QSvgRenderer>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTranslator>
#include <QTimer>
#include <QWindow>

#include "InstanceList.h"
#include "MTPixmapCache.h"

#include <minecraft/auth/AccountList.h>
#include "icons/IconList.h"
#include "net/HttpMetaCache.h"

#include "updater/ExternalUpdater.h"
#include "DiscordRichPresence.h"

#include "tools/JProfiler.h"
#include "tools/JVisualVM.h"
#include "tools/MCEditTool.h"

#include "settings/INISettingsObject.h"
#include "settings/Setting.h"

#include "meta/Index.h"
#include "translations/TranslationsModel.h"

#include <DesktopServices.h>
#include <FileSystem.h>
#include <LocalPeer.h>

#include <stdlib.h>
#include "SysInfo.h"

#ifdef Q_OS_LINUX
#include <dlfcn.h>
#include "LibraryUtils.h"
#include "gamemode_client.h"
#endif

#if defined(Q_OS_LINUX)
#include <sys/statvfs.h>
#endif

#if defined(Q_OS_FREEBSD) || defined(Q_OS_OPENBSD)
#include <sys/mount.h>
#include <sys/types.h>
#endif

#include "updater/PollyMCExternalUpdater.h"
#include "updater/UpdaterNames.h"

#if defined(Q_OS_MAC)
#if defined(SPARKLE_ENABLED)
#include "updater/MacSparkleUpdater.h"
#endif
#endif

#if defined Q_OS_WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "console/Console.h"

#define STRINGIFY(x) #x
#define TOSTRING(x) STRINGIFY(x)

#if defined(Q_OS_WIN)
namespace {
// The crash marker path, kept for the console control handler. Set once during startup before
// the handler is installed; read afterwards from the handler's own thread. A pointer-sized
// value with atomic semantics is what SetConsoleCtrlHandler's contract needs - the default
// handler terminates the process as soon as this handler returns.
std::atomic<const CrashMarker*> g_crashMarker = nullptr;

BOOL WINAPI crashMarkerConsoleHandler(DWORD ctrlType)
{
    // Ctrl+C, closing the console window, logoff and shutdown all arrive here (CTRL_C_EVENT,
    // CTRL_CLOSE_EVENT, CTRL_BREAK_EVENT, CTRL_LOGOFF_EVENT, CTRL_SHUTDOWN_EVENT). Any of them
    // ends the process without an aboutToQuit, which is exactly what the marker is for.
    Q_UNUSED(ctrlType);
    if (const CrashMarker* marker = g_crashMarker.load()) {
        CrashMarker::removeAt(marker->path());
    }
    // Remove ourselves and defer to the default handler so the process still ends normally;
    // the GUI thread's own exit paths (aboutToQuit, commitDataRequest) run when they can.
    SetConsoleCtrlHandler(crashMarkerConsoleHandler, FALSE);
    return FALSE;
}
}  // namespace
#endif

static const QLatin1String liveCheckFile("live.check");

PixmapCache* PixmapCache::s_instance = nullptr;

static bool isANSIColorConsole;

static QString defaultLogFormat = QStringLiteral(
    "%{time process}"
    " "
    "%{if-debug}Debug:%{endif}"
    "%{if-info}Info:%{endif}"
    "%{if-warning}Warning:%{endif}"
    "%{if-critical}Critical:%{endif}"
    "%{if-fatal}Fatal:%{endif}"
    " "
    "%{if-category}[%{category}] %{endif}"
    "%{message}"
    " "
    "(%{function}:%{line})");

#define ansi_reset "\x1b[0m"
#define ansi_bold "\x1b[1m"
#define ansi_reset_bold "\x1b[22m"
#define ansi_faint "\x1b[2m"
#define ansi_italic "\x1b[3m"
#define ansi_red_fg "\x1b[31m"
#define ansi_green_fg "\x1b[32m"
#define ansi_yellow_fg "\x1b[33m"
#define ansi_blue_fg "\x1b[34m"
#define ansi_purple_fg "\x1b[35m"
#define ansi_inverse "\x1b[7m"

// clang-format off
static QString ansiLogFormat = QStringLiteral(
    ansi_faint "%{time process}" ansi_reset
    " "
    "%{if-debug}" ansi_bold ansi_green_fg "D:" ansi_reset "%{endif}"
    "%{if-info}" ansi_bold ansi_blue_fg "I:" ansi_reset "%{endif}"
    "%{if-warning}" ansi_bold ansi_yellow_fg "W:" ansi_reset_bold "%{endif}"
    "%{if-critical}" ansi_bold ansi_red_fg "C:" ansi_reset_bold "%{endif}"
    "%{if-fatal}" ansi_bold ansi_inverse ansi_red_fg "F:" ansi_reset_bold "%{endif}"
    " "
    "%{if-category}" ansi_bold "[%{category}]" ansi_reset_bold " %{endif}"
    "%{message}"
    " "
    ansi_reset ansi_faint "(%{function}:%{line})" ansi_reset
);
// clang-format on

#undef ansi_inverse
#undef ansi_purple_fg
#undef ansi_blue_fg
#undef ansi_yellow_fg
#undef ansi_green_fg
#undef ansi_red_fg
#undef ansi_italic
#undef ansi_faint
#undef ansi_bold
#undef ansi_reset_bold
#undef ansi_reset

namespace {

/** This is used so that we can output to the log file in addition to the CLI. */
void appDebugOutput(QtMsgType type, const QMessageLogContext& context, const QString& msg)
{
    static std::mutex loggerMutex;
    const std::lock_guard<std::mutex> lock(loggerMutex);  // synchronized, QFile logFile is not thread-safe

    if (isANSIColorConsole) {
        // ensure default is set for log file
        qSetMessagePattern(defaultLogFormat);
    }

    QString out = qFormatLogMessage(type, context, msg);
    anonymizeLog(out);  // the system user name never reaches the log file, only the redacted text does
    if (APPLICATION->logModel) {
        APPLICATION->logModel->append(MessageLevel::fromQtMsgType(type), out);
    }

    out += QChar::LineFeed;
    APPLICATION->logFile->write(out.toUtf8());
    APPLICATION->logFile->flush();

    if (isANSIColorConsole) {
        // format ansi for console;
        qSetMessagePattern(ansiLogFormat);
        out = qFormatLogMessage(type, context, msg);
        anonymizeLog(out);
        out += QChar::LineFeed;
    }

    QTextStream(stderr) << out.toLocal8Bit();
    fflush(stderr);
}

}  // namespace

std::tuple<QDateTime, QString, QString, QString, QString> read_lock_File(const QString& path)
{
    auto contents = QString(FS::read(path));
    auto lines = contents.split('\n');

    QDateTime timestamp;
    QString from, to, target, data_path;
    for (auto line : lines) {
        auto index = line.indexOf("=");
        if (index < 0)
            continue;
        auto left = line.left(index);
        auto right = line.mid(index + 1);
        if (left.toLower() == "timestamp") {
            timestamp = QDateTime::fromString(right, Qt::ISODate);
        } else if (left.toLower() == "from") {
            from = right;
        } else if (left.toLower() == "to") {
            to = right;
        } else if (left.toLower() == "target") {
            target = right;
        } else if (left.toLower() == "data_path") {
            data_path = right;
        }
    }
    return std::make_tuple(timestamp, from, to, target, data_path);
}

Application::Application(int& argc, char** argv) : QApplication(argc, argv)
{
    // Skip splash in headless/offscreen environments.
    // Also skipped for --version / --help: those just print text and exit, and the updater runs
    // "--version" on a child launcher process, which must not wait for (or show) a splash screen.
    bool infoOnly = false;
    for (int i = 1; i < argc; ++i) {
        const QByteArray arg = argv[i];
        if (arg == "--version" || arg == "-v" || arg == "--help" || arg == "-h") {
            infoOnly = true;
            break;
        }
    }
    const bool headless = infoOnly || QGuiApplication::platformName() == "offscreen"
                          || qEnvironmentVariableIsSet("POLLYMC_NO_SPLASH");
    if (!headless) {
        m_splash = new SplashScreen;
        // Really paint it before we block on init, otherwise it stays blank until the event loop runs.
        m_splash->presentNow();
        // Safety net: the splash must never stay on screen over another window (settings, wizards, dialogs).
        installEventFilter(this);
    }
    if (console::isConsole()) {
        isANSIColorConsole = true;
    }

    setOrganizationName(BuildConfig.LAUNCHER_NAME);
    setOrganizationDomain(BuildConfig.LAUNCHER_DOMAIN);
    setApplicationName(BuildConfig.LAUNCHER_NAME);
    // no display name is set: Qt would append it to the title of every window
    setApplicationVersion(BuildConfig.printableVersionString() + "\n" + BuildConfig.GIT_COMMIT);
    setDesktopFileName(BuildConfig.LAUNCHER_APPID);
    m_startTime = QDateTime::currentDateTime();

    // Don't quit on hiding the last window
    this->setQuitOnLastWindowClosed(false);
    this->setQuitLockEnabled(false);

    // Commandline parsing
    QCommandLineParser parser;
    parser.setApplicationDescription(BuildConfig.LAUNCHER_DISPLAYNAME);

    parser.addOptions(
        { { { "d", "dir" }, "Use a custom path as application root (use '.' for current directory)", "directory" },
          { { "l", "launch" }, "Launch the specified instance (by instance ID)", "instance" },
          { { "s", "server" }, "Join the specified server on launch (only valid in combination with --launch)", "address" },
          { { "w", "world" }, "Join the specified world on launch (only valid in combination with --launch)", "world" },
          { { "a", "profile" }, "Use the account specified by its profile name (only valid in combination with --launch)", "profile" },
          { { "o", "offline" }, "Launch offline, with given player name (only valid in combination with --launch)", "offline" },
          { "alive", "Write a small '" + liveCheckFile + "' file after the launcher starts" },
          { "show-window", "Show the main launcher window (useful in combination with --launch)" },
          { { "I", "import" }, "Import instance or resource from specified local path or URL", "url" },
          { "show", "Opens the window for the specified instance (by instance ID)", "show" } });
    // Has to be positional for some OS to handle that properly
    parser.addPositionalArgument("URL", "Import the resource(s) at the given URL(s) (same as -I / --import)", "[URL...]");

    parser.addHelpOption();
    parser.addVersionOption();

    parser.process(arguments());

    m_instanceIdToLaunch = parser.value("launch");
    m_serverToJoin = parser.value("server");
    m_worldToJoin = parser.value("world");
    m_profileToUse = parser.value("profile");
    if (parser.isSet("offline")) {
        m_launchOffline = true;
        m_offlineName = parser.value("offline");
    }
    m_liveCheck = parser.isSet("alive");

    m_instanceIdToShowWindowOf = parser.value("show");
    m_showMainWindow = parser.isSet("show-window");

    for (auto url : parser.values("import")) {
        m_urlsToImport.append(normalizeImportUrl(url));
    }

    // treat unspecified positional arguments as import urls
    for (auto url : parser.positionalArguments()) {
        m_urlsToImport.append(normalizeImportUrl(url));
    }

    // error if --launch is missing with --server or --profile
    if ((!m_serverToJoin.isEmpty() || !m_worldToJoin.isEmpty() || !m_profileToUse.isEmpty() || m_launchOffline) &&
        m_instanceIdToLaunch.isEmpty()) {
        std::cerr << "--server, --profile and --offline can only be used in combination with --launch!" << std::endl;
        m_status = Application::Failed;
        return;
    }


    QString origcwdPath = QDir::currentPath();
    QString binPath = applicationDirPath();

    {
        // Root path is used for updates and portable data
#if defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD) || defined(Q_OS_OPENBSD)
        QDir foo(FS::PathCombine(binPath, ".."));  // typically portable-root or /usr
        m_rootPath = foo.absolutePath();
#elif defined(Q_OS_WIN32)
        m_rootPath = binPath;
#elif defined(Q_OS_MAC)
        QDir foo(FS::PathCombine(binPath, "../.."));
        m_rootPath = foo.absolutePath();
        // on macOS, touch the root to force Finder to reload the .app metadata (and fix any icon change issues)
        FS::updateTimestamp(m_rootPath);
#endif
    }

    QString adjustedBy;
    QString dataPath;
    // change folder
    QString dataDirEnv;
    QString dirParam = parser.value("dir");
    if (!dirParam.isEmpty()) {
        // the dir param. it makes multimc data path point to whatever the user specified
        // on command line
        adjustedBy = "Command line";
        dataPath = dirParam;
    } else if (dataDirEnv = QProcessEnvironment::systemEnvironment().value(QString("%1_DATA_DIR").arg(BuildConfig.LAUNCHER_NAME.toUpper()));
               !dataDirEnv.isEmpty()) {
        adjustedBy = "System environment";
        dataPath = dataDirEnv;
    } else {
        QDir foo;
        if (DesktopServices::isSnap()) {
            foo = QDir(qEnvironmentVariable("SNAP_USER_COMMON"));
        } else {
            foo = QDir(FS::PathCombine(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation), ".."));
        }

        dataPath = foo.absolutePath();
        adjustedBy = "Persistent data path";

#ifndef Q_OS_MACOS
        // Portable markers win over a saved custom root: a portable install must stay self-contained
        // even on a machine where a settings/installer custom root exists.
        if (auto portableUserData = FS::PathCombine(m_rootPath, "UserData"); QDir(portableUserData).exists()) {
            dataPath = portableUserData;
            adjustedBy = "Portable user data path";
            m_portable = true;
        } else if (QFile::exists(FS::PathCombine(m_rootPath, "portable.txt"))) {
            dataPath = m_rootPath;
            adjustedBy = "Portable data path";
            m_portable = true;
        }
#endif
        if (!m_portable) {
            // A custom root saved in Settings, or chosen in the installer (datadir.txt beside the binary).
            QString customPath = customDataRoot();
            if (customPath.isEmpty()) {
                QFile pointerFile(FS::PathCombine(m_rootPath, "datadir.txt"));
                if (pointerFile.open(QIODevice::ReadOnly | QIODevice::Text))
                    customPath = QString::fromUtf8(pointerFile.readAll()).trimmed();
            }
            if (!customPath.isEmpty()) {
                dataPath = customPath;
                adjustedBy = "Custom data path";
            }
        }
    }

    if (!FS::ensureFolderPathExists(dataPath)) {
        showFatalErrorMessage(
            tr("Could not create data folder"),
            tr("The launcher could not create its data folder at %1.\n"
               "\n"
               "Check that you have permission to create folders there. The launcher cannot start until this is fixed.")
                .arg(dataPath));
        return;
    }
    if (!QDir::setCurrent(dataPath)) {
        showFatalErrorMessage(tr("Could not open data folder"),
                              tr("The launcher could not open its data folder at %1.\n"
                                 "\n"
                                 "Check that you have permission to open it. The launcher cannot start until this is fixed.")
                                  .arg(dataPath));
        return;
    }
    m_dataPath = dataPath;

    /*
     * Establish the mechanism for communication with an already running PollyMC that uses the same data path.
     * If there is one, tell it what the user actually wanted to do and exit.
     * We want to initialize this before logging to avoid messing with the log of a potential already running copy.
     */
    auto appID = ApplicationId::fromPathAndVersion(QDir::currentPath(), BuildConfig.printableVersionString());
    {
        // FIXME: you can run the same binaries with multiple data dirs and they won't clash. This could cause issues for updates.
        m_peerInstance = new LocalPeer(this, appID);
        connect(m_peerInstance, &LocalPeer::messageReceived, this, &Application::messageReceived);
        if (m_peerInstance->isClient()) {
            bool sentMessage = false;
            int timeout = 2000;

            if (m_instanceIdToLaunch.isEmpty()) {
                ApplicationMessage activate;
                activate.command = "activate";
                sentMessage = m_peerInstance->sendMessage(activate.serialize(), timeout);

                if (!m_urlsToImport.isEmpty()) {
                    for (auto url : m_urlsToImport) {
                        ApplicationMessage import;
                        import.command = "import";
                        import.args.insert("url", url.toString());
                        sentMessage = m_peerInstance->sendMessage(import.serialize(), timeout);
                    }
                }
            } else {
                ApplicationMessage launch;
                launch.command = "launch";
                launch.args["id"] = m_instanceIdToLaunch;

                if (!m_serverToJoin.isEmpty()) {
                    launch.args["server"] = m_serverToJoin;
                } else if (!m_worldToJoin.isEmpty()) {
                    launch.args["world"] = m_worldToJoin;
                }
                if (!m_profileToUse.isEmpty()) {
                    launch.args["profile"] = m_profileToUse;
                }
                if (m_launchOffline) {
                    launch.args["offline_enabled"] = "true";
                    launch.args["offline_name"] = m_offlineName;
                }
                sentMessage = m_peerInstance->sendMessage(launch.serialize(), timeout);
            }
            if (sentMessage) {
                m_status = Application::Succeeded;
                return;
            } else {
                std::cerr << "Unable to redirect command to already running instance\n";
                // C function not Qt function - event loop not started yet
                ::exit(1);
            }
        }
    }

    // init the logger
    {
        static const QString baseLogFile = BuildConfig.LAUNCHER_NAME + "-%0.log";
        static const QString logBase = FS::PathCombine("logs", baseLogFile);
        if (FS::ensureFolderPathExists("logs")) {  // if this did not fail
            for (auto i = 0; i <= 4; i++)
                if (auto oldName = baseLogFile.arg(i);
                    QFile::exists(oldName))  // do not pointlessly delete new files if the old ones are not there
                    FS::move(oldName, logBase.arg(i));
        }

        for (auto i = 4; i > 0; i--)
            FS::move(logBase.arg(i - 1), logBase.arg(i));

        logFile = std::unique_ptr<QFile>(new QFile(logBase.arg(0)));
        if (!logFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
            showFatalErrorMessage(tr("Data folder is not writable"),
                                  tr("The launcher could not create a log file: %1.\n"
                                     "\n"
                                     "Check that you have write permission for the data folder at %2. The launcher cannot start until this is fixed.")
                                      .arg(logFile->errorString())
                                      .arg(dataPath));
            return;
        }
        qInstallMessageHandler(appDebugOutput);
        qSetMessagePattern(defaultLogFormat);

        logModel.reset(new LogModel(this));

        bool foundLoggingRules = false;

        auto logRulesFile = QStringLiteral("qtlogging.ini");
        auto logRulesPath = FS::PathCombine(dataPath, logRulesFile);

        qInfo() << "Testing" << logRulesPath << "...";
        foundLoggingRules = QFile::exists(logRulesPath);

        // search the dataPath()
        // seach app data standard path
        if (!foundLoggingRules && !isPortable() && dirParam.isEmpty() && dataDirEnv.isEmpty()) {
            logRulesPath = QStandardPaths::locate(QStandardPaths::AppDataLocation, FS::PathCombine("..", logRulesFile));
            if (!logRulesPath.isEmpty()) {
                qInfo() << "Found" << logRulesPath << "...";
                foundLoggingRules = true;
            }
        }
        // seach root path
        if (!foundLoggingRules) {
#if defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD) || defined(Q_OS_OPENBSD)
            logRulesPath = FS::PathCombine(m_rootPath, "share", BuildConfig.LAUNCHER_NAME, logRulesFile);
#else
            logRulesPath = FS::PathCombine(m_rootPath, logRulesFile);
#endif
            qInfo() << "Testing" << logRulesPath << "...";
            foundLoggingRules = QFile::exists(logRulesPath);
        }

        if (foundLoggingRules) {
            // load and set logging rules
            qInfo() << "Loading logging rules from:" << logRulesPath;
            QSettings loggingRules(logRulesPath, QSettings::IniFormat);
            loggingRules.beginGroup("Rules");
            QStringList rule_names = loggingRules.childKeys();
            QStringList rules;
            qInfo() << "Setting log rules:";
            for (auto rule_name : rule_names) {
                auto rule = QString("%1=%2").arg(rule_name).arg(loggingRules.value(rule_name).toString());
                rules.append(rule);
                qInfo() << "    " << rule;
            }
            auto rules_str = rules.join("\n");
            m_loggingRules = rules_str;
            QLoggingCategory::setFilterRules(rules_str);
        }

        qInfo() << "<> Log initialized.";
        if (m_splash)
            m_splash->setStatus(QString(), 0.05);
    }

    {
        bool migrated = false;

        // portable tarball first: offer system data before anything else claims the decision
        if (!migrated)
            migrated = handlePortableMigration(dataPath);

        if (!migrated)
            migrated = handleDataMigration(
                dataPath, FS::PathCombine(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation), "../../PolyMC"), "PolyMC",
                "polymc.cfg");
        if (!migrated)
            migrated = handleDataMigration(
                dataPath, FS::PathCombine(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation), "../../multimc"), "MultiMC",
                "multimc.cfg");

        // the data root flips with portable.txt, so instances can be left behind in either root
        if (!migrated) {
            const QString appDataRoot = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
            migrated = handleFlippedDataRoot(dataPath, FS::PathCombine(appDataRoot, ".."));
        }
        if (!migrated)
            migrated = handleFlippedDataRoot(dataPath, m_rootPath);
    }

    {
        qInfo() << qPrintable(BuildConfig.LAUNCHER_DISPLAYNAME + ", " + QString(BuildConfig.LAUNCHER_COPYRIGHT).replace("\n", ", "));
        qInfo() << "Version                    :" << BuildConfig.printableVersionString();
        qInfo() << "Platform                   :" << BuildConfig.BUILD_PLATFORM;
        qInfo() << "Git commit                 :" << BuildConfig.GIT_COMMIT;
        qInfo() << "Git refspec                :" << BuildConfig.GIT_REFSPEC;
        qInfo() << "Compiled for               :" << BuildConfig.systemID();
        qInfo() << "Compiled by                :" << BuildConfig.compilerID();
        qInfo() << "Build Artifact             :" << BuildConfig.BUILD_ARTIFACT;
        qInfo() << "Updates Enabled            :" << (updaterEnabled() ? "Yes" : "No");
        if (adjustedBy.size()) {
            qInfo() << "Work dir before adjustment :" << origcwdPath;
            qInfo() << "Work dir after adjustment  :" << QDir::currentPath();
            qInfo() << "Adjusted by                :" << adjustedBy;
        } else {
            qInfo() << "Work dir                   :" << QDir::currentPath();
        }
        qInfo() << "Binary path                :" << binPath;
        qInfo() << "Application root path      :" << m_rootPath;
        if (!m_instanceIdToLaunch.isEmpty()) {
            qInfo() << "ID of instance to launch   :" << m_instanceIdToLaunch;
        }
        if (!m_serverToJoin.isEmpty()) {
            qInfo() << "Address of server to join  :" << m_serverToJoin;
        } else if (!m_worldToJoin.isEmpty()) {
            qInfo() << "Name of the world to join  :" << m_worldToJoin;
        }
        qInfo() << "<> Paths set.";
        if (m_splash)
            m_splash->setStatus(QString(), 0.10);
    }

    if (m_liveCheck) {
        QFile check(liveCheckFile);
        if (check.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            auto payload = appID.toString().toUtf8();
            if (check.write(payload) == payload.size()) {
                check.close();
            } else {
                qWarning() << "Could not write into" << liveCheckFile << "error:" << check.errorString();
                check.remove();  // also closes file!
            }
        } else {
            qWarning() << "Could not open" << liveCheckFile << "for writing:" << check.errorString();
        }
    }

    // Initialize application settings
    {
        // Provide a fallback for migration from PolyMC
        m_settings.reset(new INISettingsObject({ BuildConfig.LAUNCHER_CONFIGFILE, "polymc.cfg", "multimc.cfg" }, this));

        // register/migrate without flushing the file on every single change
        SettingsObject::Lock settingsLock(m_settings.get());

        // Theming
        m_settings->registerSetting("IconTheme", QString());
        m_settings->registerSetting("ApplicationTheme", QString());
        // One-time migration from the pre-split theme model. The
        // sentinel is registered first so get() on it is always valid;
        // it is written once and never consulted again.
        // NOTE: AppearanceMode must be registered BEFORE the mapped
        // set() calls below — SettingsObject::set() on an unregistered
        // id is a no-op (logs "Setting doesn't exist").
        m_settings->registerSetting("AppearanceMigrated", false);
        m_settings->registerSetting("AppearanceMode", "Light");
        if (!m_settings->get("AppearanceMigrated").toBool()) {
            const QString legacyTheme = m_settings->get("ApplicationTheme").toString();
            if (legacyTheme == "dark")
                m_settings->set("AppearanceMode", "Dark");
            else if (legacyTheme == "bright")
                m_settings->set("AppearanceMode", "Light");
            // native, custom, or fresh: leave at the default
            m_settings->set("AppearanceMigrated", true);
        }

        // Remembered state
        m_settings->registerSetting("LastUsedGroupForNewInstance", QString());

        m_settings->registerSetting("MenuBarInsteadOfToolBar", false);

        // GitHub star reminder — dismissed means "never ask again"
        m_settings->registerSetting("StarReminderDismissed", false);
        m_settings->registerSetting("StarReminderLastShown", QString());
        m_settings->registerSetting("DeveloperMode", false);

        m_settings->registerSetting("NumberOfConcurrentTasks", 10);
        m_settings->registerSetting("NumberOfConcurrentDownloads", 6);
        m_settings->registerSetting("NumberOfManualRetries", 3);
        m_settings->registerSetting("RequestTimeout", 60);

        QString defaultMonospace;
        int defaultSize = 11;
#ifdef Q_OS_WIN32
        defaultMonospace = "Courier";
        defaultSize = 10;
#elif defined(Q_OS_MAC)
        defaultMonospace = "Menlo";
#else
        defaultMonospace = "Monospace";
#endif

        // resolve the font so the default actually matches
        QFont consoleFont;
        consoleFont.setFamily(defaultMonospace);
        consoleFont.setStyleHint(QFont::Monospace);
        consoleFont.setFixedPitch(true);
        QFontInfo consoleFontInfo(consoleFont);
        QString resolvedDefaultMonospace = consoleFontInfo.family();
        QFont resolvedFont(resolvedDefaultMonospace);
        qDebug().nospace() << "Detected default console font: " << resolvedDefaultMonospace
                           << ", substitutions: " << resolvedFont.substitutions().join(',');

        m_settings->registerSetting("ConsoleFont", resolvedDefaultMonospace);
        m_settings->registerSetting("ConsoleFontSize", defaultSize);

        QFont systemFont = QApplication::font();
        m_settings->registerSetting("LauncherFont", systemFont.family());
        m_settings->registerSetting("LauncherFontSize", systemFont.pointSize() > 0 ? systemFont.pointSize() : 10);
        applyLauncherFont();
        m_settings->registerSetting("ConsoleMaxLines", 100000);
        m_settings->registerSetting("ConsoleOverflowStop", true);

        logModel->setMaxLines(getConsoleMaxLines(settings()));
        logModel->setStopOnOverflow(shouldStopOnConsoleOverflow(settings()));
        logModel->setOverflowMessage(tr("Cannot display this log since the log length surpassed %1 lines.").arg(logModel->getMaxLines()));

        // Folders
        m_settings->registerSetting("InstanceDir", "instances");
        m_settings->registerSetting({ "CentralModsDir", "ModsDir" }, "mods");
        m_settings->registerSetting("IconsDir", "icons");
        m_settings->registerSetting("DownloadsDir", QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
        m_settings->registerSetting("DownloadsDirWatchRecursive", false);
        m_settings->registerSetting("MoveModsFromDownloadsDir", false);
        m_settings->registerSetting("SkinsDir", "skins");
        m_settings->registerSetting("JavaDir", "java");

#ifdef Q_OS_MACOS
        // Folder security-scoped bookmarks
        m_settings->registerSetting("InstanceDirBookmark", "");
        m_settings->registerSetting("CentralModsDirBookmark", "");
        m_settings->registerSetting("IconsDirBookmark", "");
        m_settings->registerSetting("DownloadsDirBookmark", "");
        m_settings->registerSetting("SkinsDirBookmark", "");
        m_settings->registerSetting("JavaDirBookmark", "");
#endif

        // Editors
        m_settings->registerSetting("JsonEditor", QString());

        // Language
        m_settings->registerSetting("Language", QString());
        m_settings->registerSetting("UseSystemLocale", false);
        // first run only: when the OS language has no translation, guess one from the IP's country
        m_settings->registerSetting("AutoDetectLanguageByIp", true);

        // Console
        m_settings->registerSetting("ShowConsole", false);
        m_settings->registerSetting("AutoCloseConsole", false);
        m_settings->registerSetting("ShowConsoleOnError", true);
        m_settings->registerSetting("LogPrePostOutput", true);

        // Window Size
        m_settings->registerSetting({ "LaunchMaximized", "MCWindowMaximize" }, false);
        m_settings->registerSetting({ "MinecraftWinWidth", "MCWindowWidth" }, 854);
        m_settings->registerSetting({ "MinecraftWinHeight", "MCWindowHeight" }, 480);

        // Proxy Settings
        m_settings->registerSetting("ProxyType", "None");
        m_settings->registerSetting({ "ProxyAddr", "ProxyHostName" }, "127.0.0.1");
        m_settings->registerSetting("ProxyPort", 8080);
        m_settings->registerSetting({ "ProxyUser", "ProxyUsername" }, "");
        m_settings->registerSetting({ "ProxyPass", "ProxyPassword" }, "");

        // Memory
        m_settings->registerSetting({ "MinMemAlloc", "MinMemoryAlloc" }, 512);
        m_settings->registerSetting({ "MaxMemAlloc", "MaxMemoryAlloc" }, SysInfo::defaultMaxJvmMem());
        m_settings->registerSetting("PermGen", 128);
        m_settings->registerSetting("LowMemWarning", true);

        // Java Settings
        m_settings->registerSetting("JavaPath", "");
        m_settings->registerSetting("JavaSignature", "");
        m_settings->registerSetting("JavaArchitecture", "");
        m_settings->registerSetting("JavaRealArchitecture", "");
        m_settings->registerSetting("JavaVersion", "");
        m_settings->registerSetting("JavaVendor", "");
        m_settings->registerSetting("LastHostname", "");
        m_settings->registerSetting("JvmArgs", "");
        m_settings->registerSetting("IgnoreJavaCompatibility", false);
        m_settings->registerSetting("IgnoreJavaWizard", false);
        auto defaultEnableAutoJava = m_settings->get("JavaPath").toString().isEmpty();
        m_settings->registerSetting("AutomaticJavaSwitch", defaultEnableAutoJava);
        m_settings->registerSetting("AutomaticJavaDownload", defaultEnableAutoJava);
        m_settings->registerSetting("UserAskedAboutAutomaticJavaDownload", false);

        // Legacy settings
        m_settings->registerSetting("OnlineFixes", false);

        // Native library workarounds
        m_settings->registerSetting("UseNativeOpenAL", false);
        m_settings->registerSetting("CustomOpenALPath", "");
        m_settings->registerSetting("UseNativeGLFW", false);
        m_settings->registerSetting("CustomGLFWPath", "");

        // Performance related options
        m_settings->registerSetting("EnableFeralGamemode", false);

        // Quick Launch
        m_settings->registerSetting("LastLaunchedInstance", "");
        m_settings->registerSetting("AutoLaunchLastInstance", false);
        m_settings->registerSetting("MinimizeToTray", false);
        m_settings->registerSetting("DiscordRPEnabled", true);
        m_settings->registerSetting("EnableMangoHud", false);
        m_settings->registerSetting("UseDiscreteGpu", false);
        m_settings->registerSetting("UseZink", false);
        // Windows: run OpenGL on the CPU (Mesa llvmpipe) for PCs without a usable graphics driver
        m_settings->registerSetting("SoftwareRendering", false);
        // Windows: warn before launching on graphics hardware that is probably too old
        m_settings->registerSetting("AskSoftwareRendering", true);

        // Game time
        m_settings->registerSetting("ShowGameTime", true);
        m_settings->registerSetting("ShowGlobalGameTime", true);
        m_settings->registerSetting("RecordGameTime", true);
        m_settings->registerSetting("ShowGameTimeWithoutDays", false);

        // Minecraft mods
        m_settings->registerSetting("ModMetadataDisabled", false);
        m_settings->registerSetting("ModDependenciesDisabled", false);
        m_settings->registerSetting("SkipModpackUpdatePrompt", false);
        m_settings->registerSetting("ShowModIncompat", false);

        // Minecraft offline player name
        m_settings->registerSetting("LastOfflinePlayerName", "");

        // Wrapper command for launch
        m_settings->registerSetting("WrapperCommand", "");

        // Custom Commands
        m_settings->registerSetting({ "PreLaunchCommand", "PreLaunchCmd" }, "");
        m_settings->registerSetting({ "PostExitCommand", "PostExitCmd" }, "");

        m_settings->registerSetting("StatusBarVisible", true);

        m_settings->registerSetting("ToolbarsLocked", false);

        // Instance
        m_settings->registerSetting("InstSortMode", "Name");
        m_settings->registerSetting("InstRenamingMode", "AskEverytime");
        m_settings->registerSetting("SelectedInstance", QString());

        // Window state and geometry
        m_settings->registerSetting("MainWindowState", "");
        m_settings->registerSetting("MainWindowGeometry", "");

        m_settings->registerSetting("ConsoleWindowState", "");
        m_settings->registerSetting("ConsoleWindowGeometry", "");

        m_settings->registerSetting("SettingsGeometry", "");

        m_settings->registerSetting("PagedGeometry", "");

        m_settings->registerSetting("BugReportGeometry", "");

        m_settings->registerSetting("NewInstanceGeometry", "");

        m_settings->registerSetting("UpdateDialogGeometry", "");
        // "What's New" window after an update: the version that ran last (empty on a fresh install),
        // whether to show the window, and its remembered size
        m_settings->registerSetting("LastRunVersion", QString());
        m_settings->registerSetting("WhatsNewEnabled", true);
        m_settings->registerSetting("WhatsNewDialogGeometry", "");
        // The "What's New" browser (Help > What's New and the What's New toolbar) and its size
        m_settings->registerSetting("WhatsNewBrowserGeometry", "");
        // Set once the What's New toolbar has been revealed; a window state saved by an older
        // release keeps the toolbar hidden, so Application shows it one time after restoring it.
        m_settings->registerSetting("WhatsNewToolbarShown", false);

        m_settings->registerSetting("NewsGeometry", "");

        m_settings->registerSetting("ModDownloadGeometry", "");
        m_settings->registerSetting("RPDownloadGeometry", "");
        m_settings->registerSetting("TPDownloadGeometry", "");
        m_settings->registerSetting("ShaderDownloadGeometry", "");
        m_settings->registerSetting("DataPackDownloadGeometry", "");
        m_settings->registerSetting("SkinBrowserGeometry", "");
        m_settings->registerSetting("CapeBrowserGeometry", "");

        // further dialogs whose size is remembered between runs
        m_settings->registerSetting("AboutGeometry", "");
        m_settings->registerSetting("VersionSelectGeometry", "");
        m_settings->registerSetting("NetworkErrorGeometry", "");
        m_settings->registerSetting("ExportInstanceGeometry", "");
        m_settings->registerSetting("ExportPackGeometry", "");
        m_settings->registerSetting("ExportModListGeometry", "");
        m_settings->registerSetting("CopyInstanceGeometry", "");
        m_settings->registerSetting("CreateShortcutGeometry", "");
        m_settings->registerSetting("ReviewMessageBoxGeometry", "");
        m_settings->registerSetting("BlockedModsGeometry", "");
        m_settings->registerSetting("ScrollMessageBoxGeometry", "");
        m_settings->registerSetting("ResourceUpdateGeometry", "");
        m_settings->registerSetting("ProfileSelectGeometry", "");
        m_settings->registerSetting("InstanceCheckGeometry", "");

        // data pack window
        // in future, more pages may be added - so this name is chosen to avoid needing migration
        m_settings->registerSetting("WorldManagementGeometry", "");

        // HACK: This code feels so stupid is there a less stupid way of doing this?
        {
            m_settings->registerSetting("PastebinURL", "");
            m_settings->registerSetting("PastebinType", PasteUpload::PasteType::Mclogs);
            m_settings->registerSetting("PastebinCustomAPIBase", "");

            QString pastebinURL = m_settings->get("PastebinURL").toString();

            bool userHadDefaultPastebin = pastebinURL == "https://0x0.st";
            if (!pastebinURL.isEmpty() && !userHadDefaultPastebin) {
                m_settings->set("PastebinType", PasteUpload::PasteType::NullPointer);
                m_settings->set("PastebinCustomAPIBase", pastebinURL);
                m_settings->reset("PastebinURL");
            }

            bool ok;
            int pasteType = m_settings->get("PastebinType").toInt(&ok);
            // If PastebinType is invalid then reset the related settings.
            if (!ok || !(PasteUpload::PasteType::First <= pasteType && pasteType <= PasteUpload::PasteType::Last)) {
                m_settings->reset("PastebinType");
                m_settings->reset("PastebinCustomAPIBase");
            }
        }
        {
            auto resetIfInvalid = [this](const Setting* setting) {
                if (const auto value = setting->get().toString(); !value.isEmpty()) {
                    if (const QUrl url(value); !url.isValid() || (url.scheme() != "http" && url.scheme() != "https")) {
                        m_settings->reset(setting->id());
                    }
                }
            };

            // Meta URL
            resetIfInvalid(m_settings->registerSetting("MetaURLOverride", "").get());

            // Resource URL
            resetIfInvalid(m_settings->registerSetting({ "ResourceURLOverride", "ResourceURL" }, "").get());

            // Legacy FML libs URL
            resetIfInvalid(m_settings->registerSetting("LegacyFMLLibsURLOverride", "").get());
        }

        m_settings->registerSetting("CloseAfterLaunch", false);
        m_settings->registerSetting("QuitAfterGameStop", false);

        m_settings->registerSetting("Env", "{}");

        // Custom Microsoft Authentication Client ID
        m_settings->registerSetting("MSAClientIDOverride", "");

        // Custom Flame API Key
        m_settings->registerSetting({ "FlameKeyOverride", "CFKeyOverride" }, "");

        m_settings->registerSetting("FallbackMRBlockedMods", true);
        m_settings->registerSetting("ModrinthToken", "");
        m_settings->registerSetting("UserAgentOverride", "");

        // FTBApp instances
        m_settings->registerSetting("FTBAppInstancesPath", "");

        // Custom Technic Client ID
        m_settings->registerSetting("TechnicClientID", "");

        // Init page provider
        {
            m_globalSettingsProvider = std::make_unique<GenericPageProvider>(tr("Settings"));
            // The order matters: pages with the same sectionName() must be next to each other, the sidebar
            // shows a heading above each group.
            // Launcher
            m_globalSettingsProvider->addPage<LauncherPage>();
            m_globalSettingsProvider->addPage<InstancesPage>();
            m_globalSettingsProvider->addPage<FoldersPage>();
            m_globalSettingsProvider->addPage<AppearancePage>();
            m_globalSettingsProvider->addPage<LanguagePage>();
            // Minecraft
            m_globalSettingsProvider->addPage<MinecraftPage>();
            m_globalSettingsProvider->addPage<JavaPage>();
            m_globalSettingsProvider->addPage<ModsPage>();
            // Network and accounts
            m_globalSettingsProvider->addPage<AccountListPage>();
            m_globalSettingsProvider->addPage<APIPage>();
            m_globalSettingsProvider->addPage<ProxyPage>();
            // Advanced
            m_globalSettingsProvider->addPage<AdvancedPage>();
            m_globalSettingsProvider->addPage<ExternalToolsPage>();
            m_globalSettingsProvider->addPage<DeveloperPage>();
        }

        PixmapCache::setInstance(new PixmapCache(this));

        qInfo() << "<> Settings loaded.";
        if (m_splash)
            m_splash->setStatus(QString(), 0.15);
    }

#ifndef QT_NO_ACCESSIBILITY
    QAccessible::installFactory(groupViewAccessibleFactory);
#endif /* !QT_NO_ACCESSIBILITY */

    // initialize network access and proxy setup
    {
        m_network.reset(new QNetworkAccessManager());
        QString proxyTypeStr = settings()->get("ProxyType").toString();
        QString addr = settings()->get("ProxyAddr").toString();
        int port = settings()->get("ProxyPort").value<qint16>();
        QString user = settings()->get("ProxyUser").toString();
        QString pass = settings()->get("ProxyPass").toString();
        updateProxySettings(proxyTypeStr, addr, port, user, pass);
        qInfo() << "<> Network done.";
    }

    // init the http meta cache - the translations index needs it, so it comes first
    {
        m_metacache.reset(new HttpMetaCache("metacache"));
        m_metacache->addBase("asset_indexes", QDir("assets/indexes").absolutePath());
        m_metacache->addBase("libraries", QDir("libraries").absolutePath());
        m_metacache->addBase("fmllibs", QDir("mods/minecraftforge/libs").absolutePath());
        m_metacache->addBase("general", QDir("cache").absolutePath());
        m_metacache->addBase("ATLauncherPacks", QDir("cache/ATLauncherPacks").absolutePath());
        m_metacache->addBase("FTBPacks", QDir("cache/FTBPacks").absolutePath());
        m_metacache->addBase("TechnicPacks", QDir("cache/TechnicPacks").absolutePath());
        m_metacache->addBase("FlamePacks", QDir("cache/FlamePacks").absolutePath());
        m_metacache->addBase("FlameMods", QDir("cache/FlameMods").absolutePath());
        m_metacache->addBase("ModrinthPacks", QDir("cache/ModrinthPacks").absolutePath());
        m_metacache->addBase("ModrinthModpacks", QDir("cache/ModrinthModpacks").absolutePath());
        m_metacache->addBase("translations", QDir("translations").absolutePath());
        m_metacache->addBase("meta", QDir("meta").absolutePath());
        m_metacache->addBase("java", QDir("cache/java").absolutePath());
        m_metacache->addBase("feed", QDir("cache/feed").absolutePath());
        m_metacache->Load();
        qInfo() << "<> Cache initialized.";
        if (m_splash)
            m_splash->setStatus(QString(), 0.30);
    }

    // load translations
    {
        m_translations.reset(new TranslationsModel("translations"));
        auto bcp47Name = m_settings->get("Language").toString();
        m_translations->selectLanguage(bcp47Name);
        qInfo() << "Your language is" << bcp47Name;
        qInfo() << "<> Translations loaded.";
        // from here on the splash speaks the language the user picked (as far as it is translated)
        if (m_splash)
            m_splash->setStatus(tr("Loading icons…"), 0.40);

        // Kick off the translation index download right away: the request goes out over the
        // network immediately (it does not need the event loop), while the UI below keeps
        // starting up in English or in the cached language. When the index - and, on a first
        // run, the language file - arrives, it is applied to whatever is on screen by then.
        // Nothing waits for it.
        m_translations->downloadIndex();

        // The job and the request behind it are started through queued calls, which only run once the event loop
        // does - and that is not until the whole UI below has been built (almost 3 seconds in a slow start, all of it
        // wasted waiting). Run the queued calls now so the request leaves immediately; the transfer itself then
        // proceeds on the network thread while startup continues. A few passes, because each step queues the next.
        for (int pass = 0; pass < 8; ++pass)
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }


    // Instance icons
    {
        auto setting = APPLICATION->settings()->getSetting("IconsDir");
        QStringList instFolders = { ":/icons/multimc/32x32/instances/", ":/icons/multimc/50x50/instances/",
                                    ":/icons/multimc/128x128/instances/", ":/icons/multimc/scalable/instances/" };
        m_icons.reset(new IconList(instFolders, setting->get().toString()));
        connect(setting.get(), &Setting::SettingChanged,
                [this](const Setting&, QVariant value) { m_icons->directoryChanged(value.toString()); });
        qInfo() << "<> Instance icons initialized.";
        if (m_splash)
            m_splash->setStatus(tr("Loading instances…"), 0.55);
    }

    // Themes
    m_themeManager = std::make_unique<ThemeManager>();
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // Live-follow the OS appearance, but only while the user asked for
    // System mode. Placed here (not in ThemeManager) because
    // ThemeManager is not a QObject and cannot own the connection.
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (m_settings->get("AppearanceMode").toString() == "System")
            m_themeManager->applyCurrentlySelectedThemeLater();
    });
#endif

#ifdef Q_OS_MACOS
    // for macOS: getting directory settings will generate URL security-scoped bookmarks if needed and not present
    // this facilitates a smooth transition from a non-sandboxed version of the launcher, that likely can access the directory,
    // and a sandboxed version that can't access the directory without a bookmark
    // this section can likely be removed once the sandboxed version has been released for a while and migrations aren't done anymore
    {
        m_settings->get("InstanceDir");
        m_settings->get("CentralModsDir");
        m_settings->get("IconsDir");
        m_settings->get("DownloadsDir");
        m_settings->get("SkinsDir");
        m_settings->get("JavaDir");
    }
#endif

    // initialize and load all instances
    {
        auto InstDirSetting = m_settings->getSetting("InstanceDir");
        // instance path: check for problems with '!' in instance path and warn the user in the log
        // and remember that we have to show him a dialog when the gui starts (if it does so)
        QString instDir = m_settings->get("InstanceDir").toString();
        qInfo() << "Instance path              :" << instDir;
        if (FS::checkProblemticPathJava(QDir(instDir))) {
            qWarning() << "Your instance path contains \'!\' and this is known to cause java problems!";
        }
        m_instances.reset(new InstanceList(m_settings.get(), instDir, this));
        connect(InstDirSetting.get(), &Setting::SettingChanged, m_instances.get(), &InstanceList::on_InstFolderChanged);
        qInfo() << "Loading Instances...";
        m_instances->loadList();
        qInfo() << "<> Instances loaded.";
        if (m_splash)
            m_splash->setStatus(tr("Loading accounts…"), 0.75);
    }

    // and accounts
    {
        m_accounts.reset(new AccountList(this));
        qInfo() << "Loading accounts...";
        m_accounts->setListFilePath("accounts.json", true);
        m_accounts->loadList();
        m_accounts->fillQueue();
        qInfo() << "<> Accounts loaded.";
        if (m_splash)
            m_splash->setStatus(tr("Almost ready…"), 0.90);
    }

    // FIXME: what to do with these?
    m_profilers.insert("jprofiler", std::shared_ptr<BaseProfilerFactory>(new JProfilerFactory()));
    m_profilers.insert("jvisualvm", std::shared_ptr<BaseProfilerFactory>(new JVisualVMFactory()));
    m_profilers.insert("generic", std::shared_ptr<BaseProfilerFactory>(new GenericProfilerFactory()));
    for (auto profiler : m_profilers.values()) {
        profiler->registerSettings(m_settings.get());
    }

    // Create the MCEdit thing... why is this here?
    {
        m_mcedit.reset(new MCEditTool(m_settings.get()));
    }

#ifdef Q_OS_MACOS
    connect(this, &Application::clickedOnDock, [this]() { this->showMainWindow(); });
#endif

    // The OS ending the session (Windows shutdown/logoff, Linux session end, macOS logout) is a
    // clean exit as far as the crash marker is concerned. commitDataRequest is the reliable
    // cross-platform signal; saveStateRequest additionally covers session-manager checkpoints.
    // DirectConnection: the GUI thread is the one the session manager talks to, and Qt 6's
    // isSessionRestored() has already settled by the time a queued call would run.
    connect(this, &QGuiApplication::commitDataRequest, this, &Application::handleSessionEnd, Qt::DirectConnection);
    connect(this, &QGuiApplication::saveStateRequest, this, &Application::handleSessionEnd, Qt::DirectConnection);

    connect(this, &Application::aboutToQuit, [this]() {
        if (m_instances) {
            // save any remaining instance state
            m_instances->saveNow();
        }
        if (logFile) {
            logFile->flush();
            logFile->close();
        }
        // shutting down cleanly: take the crash marker with us so the next run
        // knows this session ended normally
        if (m_crashMarker) {
            m_crashMarker->remove();
        } else {
            FS::deletePath(FS::PathCombine(m_dataPath, "crash.marker"));
        }
    });

    // MSA/Flame flags are read by the first-run wizard; D-Bus and library probes can wait for the window
    updateConfiguredCapabilities();
    QTimer::singleShot(0, this, [this] {
        updateCapabilities();
        detectLibraries();
    });

    // check update locks
    {
        // Older releases wrote the legacy names; resolve() picks whichever exists.
        auto update_log_path = UpdaterNames::resolve(FS::PathCombine(m_dataPath, "logs"), UpdaterNames::LogFile);

        auto update_lock = QFileInfo(UpdaterNames::resolve(m_dataPath, UpdaterNames::LockFile));
        if (update_lock.exists()) {
            closeSplashScreen();
            auto [timestamp, from, to, target, data_path] = read_lock_File(update_lock.absoluteFilePath());
            auto infoMsg = tr("A previous update attempt was interrupted, so an update lock file is still present.\n"
                              "\n"
                              "Make sure no other launcher update is running. To delete the lock file and continue, select \"Ignore\" below.");
            auto msgBox = QMessageBox(QMessageBox::Warning, tr("Update interrupted"), infoMsg, QMessageBox::Ignore | QMessageBox::Abort);
            msgBox.setDefaultButton(QMessageBox::Abort);
            msgBox.setModal(true);
            msgBox.setDetailedText(tr(
                "Lock file: %1\nTimestamp: %2\nUpdating from version %3 to %4\nTarget install path: %5\nData path: %6\nUpdater log: %7")
                .arg(update_lock.absoluteFilePath())
                .arg(timestamp.toString(Qt::ISODate), from, to, target, data_path)
                .arg(update_log_path)
                + "\n\n" + FS::read(update_log_path));
            msgBox.setMinimumWidth(460);
            msgBox.adjustSize();
            auto res = msgBox.exec();
            switch (res) {
                case QMessageBox::Ignore: {
                    FS::deletePath(update_lock.absoluteFilePath());
                    break;
                }
                case QMessageBox::Abort:
                    [[fallthrough]];
                default: {
                    qDebug() << "Exiting because update lockfile is present";
                    QMetaObject::invokeMethod(this, []() { exit(1); }, Qt::QueuedConnection);
                    return;
                }
            }
        }

        auto update_fail_marker = QFileInfo(UpdaterNames::resolve(m_dataPath, UpdaterNames::FailMarker));
        if (update_fail_marker.exists()) {
            closeSplashScreen();
            auto infoMsg = tr("The last update attempt failed.\n"
                              "\n"
                              "Make sure the installation works, then select \"Ignore\" to continue starting the launcher.");
            auto msgBox = QMessageBox(QMessageBox::Warning, tr("Update failed"), infoMsg, QMessageBox::Ignore | QMessageBox::Abort);
            msgBox.setDefaultButton(QMessageBox::Abort);
            msgBox.setModal(true);
            msgBox.setDetailedText(
                tr("Updater log: %1").arg(update_log_path)
                + "\n\n" + FS::read(update_log_path));
            msgBox.setMinimumWidth(460);
            msgBox.adjustSize();
            auto res = msgBox.exec();
            switch (res) {
                case QMessageBox::Ignore: {
                    FS::deletePath(update_fail_marker.absoluteFilePath());
                    break;
                }
                case QMessageBox::Abort:
                    [[fallthrough]];
                default: {
                    qDebug() << "Exiting because update lockfile is present";
                    QMetaObject::invokeMethod(this, []() { exit(1); }, Qt::QueuedConnection);
                    return;
                }
            }
        }

        auto update_success_marker = QFileInfo(UpdaterNames::resolve(m_dataPath, UpdaterNames::SuccessMarker));
        // When the updater left release notes and the "What's New" window is enabled, that window
        // announces the update (once the main window is up), so the plain message box is not needed.
        const bool whatsNewWillShow = m_settings->get("WhatsNewEnabled").toBool()
                                      && QFileInfo::exists(UpdaterNames::resolve(m_dataPath, UpdaterNames::ChangelogFile));
        if (update_success_marker.exists() && whatsNewWillShow) {
            FS::deletePath(update_success_marker.absoluteFilePath());
        } else if (update_success_marker.exists()) {
            closeSplashScreen();
            auto infoMsg = tr("You are now running %1.\n"
                              "\n"
                              "See the updater log for details.")
                               .arg(BuildConfig.printableVersionString());
            auto msgBox = new QMessageBox(QMessageBox::Information, tr("Update installed"), infoMsg, QMessageBox::Ok);
            msgBox->setDefaultButton(QMessageBox::Ok);
            msgBox->setDetailedText(FS::read(update_log_path));
            msgBox->setAttribute(Qt::WA_DeleteOnClose);
            msgBox->setMinimumWidth(460);
            msgBox->adjustSize();
            msgBox->open();
            FS::deletePath(update_success_marker.absoluteFilePath());
        }
    }

    // notify user if /tmp is mounted with `noexec` (#1693)
    QString jvmArgs = m_settings->get("JvmArgs").toString();
    if (jvmArgs.indexOf("java.io.tmpdir") == -1) { /* java.io.tmpdir is a valid workaround, so don't annoy */
        bool is_tmp_noexec = false;

#if defined(Q_OS_LINUX)

        struct statvfs tmp_stat;
        statvfs("/tmp", &tmp_stat);
        is_tmp_noexec = tmp_stat.f_flag & ST_NOEXEC;

#elif defined(Q_OS_FREEBSD) || defined(Q_OS_OPENBSD)

        struct statfs tmp_stat;
        statfs("/tmp", &tmp_stat);
        is_tmp_noexec = tmp_stat.f_flags & MNT_NOEXEC;

#endif

        if (is_tmp_noexec) {
            closeSplashScreen();
            auto infoMsg =
                tr("Your /tmp directory is currently mounted with the 'noexec' flag enabled.\n"
                   "Some versions of Minecraft may not launch.\n"
                   "\n"
                   "You may solve this issue by remounting /tmp as 'exec' or setting "
                   "the java.io.tmpdir JVM argument to a writeable directory in a "
                   "filesystem where the 'exec' flag is set (e.g., /home/user/.local/tmp)\n");
            auto msgBox = new QMessageBox(QMessageBox::Information, tr("Incompatible system configuration"), infoMsg, QMessageBox::Ok);
            msgBox->setDefaultButton(QMessageBox::Ok);
            msgBox->setAttribute(Qt::WA_DeleteOnClose);
            msgBox->setMinimumWidth(460);
            msgBox->adjustSize();
            msgBox->open();
        }
    }

    if (qgetenv("XDG_CURRENT_DESKTOP") == "gamescope") {
        installEventFilter(new ToolTipFilter);
    }

    // Crash recovery: a marker that survives everything except a clean shutdown.
    // It is written once startup has come this far, refreshed by a heartbeat while running, and
    // removed on clean exits (quit, session end). What a leftover marker means is decided with
    // the boot identity and the previous session's log, so a reboot or power loss while the
    // launcher was open no longer looks like a crash.
    {
        m_crashMarker = new CrashMarker(FS::PathCombine(m_dataPath, "crash.marker"), m_startTime, this);

        // The logs are rotated on startup, so the previous session's log is the "-1" file. Only
        // the tail is read: whatever evidence there is sits at the end, and the file can be big.
        const QString previousSessionLog =
            CrashMarker::readFileTail(FS::PathCombine(m_dataPath, "logs", QStringLiteral("%1-1.log").arg(BuildConfig.LAUNCHER_NAME)), 16 * 1024);

        switch (m_crashMarker->classifyPreviousRun(previousSessionLog)) {
            case CrashMarker::PreviousRun::Clean:
                break;
            case CrashMarker::PreviousRun::SystemShutdown:
                // the machine was restarted or lost power while the launcher was open: the
                // launcher never got to clean up, but nothing crashed
                qInfo() << "The previous run ended with a system shutdown, restart or power loss - not treating it as a crash.";
                break;
            case CrashMarker::PreviousRun::SoftExit:
                qInfo() << "The previous run left the crash marker behind, but there is no sign of a crash - not asking about it.";
                break;
            case CrashMarker::PreviousRun::Crash:
                qWarning() << "The previous run did not shut down cleanly (crash, kill or freeze).";
                break;
        }

        m_crashMarker->touch();
        // keep the marker's heartbeat fresh from now on
        QTimer::singleShot(0, this, [this] { setupCrashMarkerHousekeeping(); });
    }

    if (createSetupWizard()) {
        return;
    }

    m_themeManager->applyCurrentlySelectedTheme(true);
    qDebug() << "Installed style:" << QApplication::style()->metaObject()->className()
             << "objectName:" << QApplication::style()->objectName();
    performMainStartupAction();
}

bool Application::createSetupWizard()
{
    bool javaRequired = [this]() {
        if (BuildConfig.JAVA_DOWNLOADER_ENABLED && settings()->get("AutomaticJavaDownload").toBool()) {
            return false;
        }
        bool ignoreJavaWizard = settings()->get("IgnoreJavaWizard").toBool();
        if (ignoreJavaWizard) {
            return false;
        }
        QString currentHostName = QHostInfo::localHostName();
        QString oldHostName = settings()->get("LastHostname").toString();
        if (currentHostName != oldHostName) {
            settings()->set("LastHostname", currentHostName);
            return true;
        }
        QString currentJavaPath = settings()->get("JavaPath").toString();
        QString actualPath = FS::ResolveExecutable(currentJavaPath);
        return actualPath.isNull();
    }();
    bool askjava = BuildConfig.JAVA_DOWNLOADER_ENABLED && !javaRequired && !settings()->get("AutomaticJavaDownload").toBool() &&
                   !settings()->get("AutomaticJavaSwitch").toBool() && !settings()->get("UserAskedAboutAutomaticJavaDownload").toBool();
    bool languageRequired = settings()->get("Language").toString().isEmpty();
    bool pasteInterventionRequired = settings()->get("PastebinURL") != "";
    bool validWidgets = m_themeManager->isValidApplicationTheme(settings()->get("ApplicationTheme").toString());
    bool validIcons = m_themeManager->isValidIconTheme(settings()->get("IconTheme").toString());
    bool login = m_accounts->count() == 0 && capabilities() & Application::SupportsMSA;
    bool themeInterventionRequired = !validWidgets || !validIcons;
    bool wizardRequired = javaRequired || languageRequired || pasteInterventionRequired || themeInterventionRequired || askjava || login;
    if (wizardRequired) {
        // set default theme after going into theme wizard
        if (!validIcons)
            settings()->set("IconTheme", QString("pe_colored"));
        if (!validWidgets) {
#if defined(Q_OS_WIN32) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
            const QString style =
                QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark ? QStringLiteral("dark") : QStringLiteral("bright");
#else
            const QString style = QStringLiteral("system");
#endif

            settings()->set("ApplicationTheme", style);
        }

        m_themeManager->applyCurrentlySelectedTheme(true);

        m_setupWizard = new SetupWizard(nullptr);
        if (languageRequired) {
            m_setupWizard->addPage(new LanguageWizardPage(m_setupWizard));
        }

        if (javaRequired) {
            m_setupWizard->addPage(new JavaWizardPage(m_setupWizard));
        } else if (askjava) {
            m_setupWizard->addPage(new AutoJavaWizardPage(m_setupWizard));
        }

        if (pasteInterventionRequired) {
            m_setupWizard->addPage(new PasteWizardPage(m_setupWizard));
        }

        if (themeInterventionRequired) {
            m_setupWizard->addPage(new ThemeWizardPage(m_setupWizard));
        }

        if (login) {
            m_setupWizard->addPage(new LoginWizardPage(m_setupWizard));
        }
        connect(m_setupWizard, &QDialog::finished, this, &Application::setupWizardFinished);
        // The wizard is its own top-level window; do not leave the splash
        // hanging over it for as long as the user takes to finish setup.
        closeSplashScreen();
        m_setupWizard->show();
    }

    return wizardRequired || login;
}

bool Application::updaterEnabled()
{
#if defined(Q_OS_MAC)
    return BuildConfig.UPDATER_ENABLED;
#else
    return BuildConfig.UPDATER_ENABLED && QFileInfo(FS::PathCombine(m_rootPath, updaterBinaryName())).isFile();
#endif
}

QString Application::updaterBinaryName()
{
    auto exe_name = QStringLiteral("%1_updater").arg(BuildConfig.LAUNCHER_APP_BINARY_NAME);
#if defined Q_OS_WIN32
    exe_name.append(".exe");
#else
    exe_name.prepend("bin/");
#endif
    return exe_name;
}

bool Application::event(QEvent* event)
{
#ifdef Q_OS_MACOS
    if (event->type() == QEvent::ApplicationStateChange) {
        auto ev = static_cast<QApplicationStateChangeEvent*>(event);

        if (m_prevAppState == Qt::ApplicationActive && ev->applicationState() == Qt::ApplicationActive) {
            emit clickedOnDock();
        }
        m_prevAppState = ev->applicationState();
    }
#endif

    if (event->type() == QEvent::FileOpen) {
        if (!m_mainWindow) {
            showMainWindow(false);
        }
        auto ev = static_cast<QFileOpenEvent*>(event);
        m_mainWindow->processURLs({ ev->url() });
    }

    return QApplication::event(event);
}

void Application::setupWizardFinished(int status)
{
    qDebug() << "Wizard result =" << status;
    m_setupWizard->deleteLater();
    m_setupWizard = nullptr;
    performMainStartupAction();
}

void Application::closeSplashScreen()
{
    if (!m_splash)
        return;
    removeEventFilter(this);
    m_splash->close();
    m_splash->deleteLater();
    m_splash = nullptr;
}

bool Application::eventFilter(QObject* watched, QEvent* event)
{
    // The splash is only for the time before the real UI exists. As soon as any other top-level window
    // (settings, a dialog, the setup wizard, the main window...) is shown, get it out of the way.
    if (m_splash && event->type() == QEvent::Show) {
        auto* widget = qobject_cast<QWidget*>(watched);
        if (widget && widget != m_splash && widget->isWindow()) {
            const auto type = widget->windowType();
            if (type == Qt::Window || type == Qt::Dialog) {
                qDebug() << "Closing the splash: another window is being shown:" << widget->metaObject()->className();
                closeSplashScreen();
            }
        }
    }
    return QApplication::eventFilter(watched, event);
}

void Application::performMainStartupAction()
{
    m_status = Application::Initialized;
    // The splash stays up while the main window is being built, so there is no empty gap between the
    // two; the event filter closes it the moment any other window is shown. Launching an instance
    // closes it too, and the timer is a last resort if nothing ever shows up.
    if (m_splash) {
        m_splash->setStatus(tr("Opening the launcher…"), 0.97);
        QTimer::singleShot(12000, this, [this] { closeSplashScreen(); });
    }
    if (!m_instanceIdToLaunch.isEmpty()) {
        auto inst = instances()->getInstanceById(m_instanceIdToLaunch);
        if (inst) {
            MinecraftTarget::Ptr targetToJoin = nullptr;
            MinecraftAccountPtr accountToUse = nullptr;

            qDebug() << "<> Instance" << m_instanceIdToLaunch << "launching";
            if (!m_serverToJoin.isEmpty()) {
                // FIXME: validate the server string
                targetToJoin.reset(new MinecraftTarget(MinecraftTarget::parse(m_serverToJoin, false)));
                qDebug() << "   Launching with server" << m_serverToJoin;
            } else if (!m_worldToJoin.isEmpty()) {
                targetToJoin.reset(new MinecraftTarget(MinecraftTarget::parse(m_worldToJoin, true)));
                qDebug() << "   Launching with world" << m_worldToJoin;
            }

            if (!m_profileToUse.isEmpty()) {
                accountToUse = accounts()->getAccountByProfileName(m_profileToUse);
                if (!accountToUse) {
                    return;
                }
                qDebug() << "   Launching with account" << m_profileToUse;
            }

            launch(inst, m_launchOffline ? LaunchMode::Offline : LaunchMode::Normal, targetToJoin, accountToUse, m_offlineName);

            if (!m_showMainWindow) {
                return;
            }
        }
    }
    if (!m_instanceIdToShowWindowOf.isEmpty()) {
        auto inst = instances()->getInstanceById(m_instanceIdToShowWindowOf);
        if (inst) {
            qDebug() << "<> Showing window of instance " << m_instanceIdToShowWindowOf;
            showInstanceWindow(inst);
            return;
        }
    }
    if (!m_mainWindow) {
        // normal main window
        showMainWindow(false);
        qDebug() << "<> Main window shown.";
    }

    // initialize the updater
    if (updaterEnabled()) {
        qDebug() << "Initializing updater";
#ifdef Q_OS_MAC
#if defined(SPARKLE_ENABLED)
        if (!BuildConfig.MAC_SPARKLE_APPCAST_URL.isEmpty())
            m_updater.reset(new MacSparkleUpdater());
        else
#endif
            m_updater.reset(new PollyMCExternalUpdater(m_mainWindow, m_rootPath, m_dataPath));
#else
        m_updater.reset(new PollyMCExternalUpdater(m_mainWindow, m_rootPath, m_dataPath));
#endif
        qDebug() << "<> Updater started.";
    }

    {  // delete instances tmp dirctory
        auto instDir = m_settings->get("InstanceDir").toString();
        const QString tempRoot = FS::PathCombine(instDir, ".tmp");
        FS::deletePath(tempRoot);
    }

    if (!m_urlsToImport.isEmpty()) {
        qDebug() << "<> Importing from url:" << m_urlsToImport;
        m_mainWindow->processURLs(m_urlsToImport);
    }
}

void Application::showFatalErrorMessage(const QString& title, const QString& content)
{
    closeSplashScreen();
    m_status = Application::Failed;
    auto dialog = CustomMessageBox::selectable(nullptr, title, content, QMessageBox::Critical);
    dialog->exec();
}

Application::~Application()
{
    // Shut down logger by setting the logger function to nothing
    qInstallMessageHandler(nullptr);
}

void Application::messageReceived(const QByteArray& message)
{
    ApplicationMessage received;
    received.parse(message);

    auto& command = received.command;

    if (status() != Initialized) {
        bool isLoginAtempt = false;
        if (command == "import") {
            QString url = received.args["url"];
            isLoginAtempt = !url.isEmpty() && normalizeImportUrl(url).scheme() == BuildConfig.LAUNCHER_APP_BINARY_NAME;
        }
        if (!isLoginAtempt) {
            qDebug() << "Received message" << message << "while still initializing. It will be ignored.";
            return;
        }
    }

    if (command == "activate") {
        showMainWindow();
    } else if (command == "import") {
        QString url = received.args["url"];
        if (url.isEmpty()) {
            qWarning() << "Received" << command << "message without a zip path/URL.";
            return;
        }
        if (!m_mainWindow) {
            showMainWindow(false);
        }
        m_mainWindow->processURLs({ normalizeImportUrl(url) });
    } else if (command == "launch") {
        QString id = received.args["id"];
        QString server = received.args["server"];
        QString world = received.args["world"];
        QString profile = received.args["profile"];
        bool offline = received.args["offline_enabled"] == "true";
        QString offlineName = received.args["offline_name"];

        BaseInstance* instance;
        if (!id.isEmpty()) {
            instance = instances()->getInstanceById(id);
            if (!instance) {
                qWarning() << "Launch command requires an valid instance ID. " << id << "resolves to nothing.";
                return;
            }
        } else {
            qWarning() << "Launch command called without an instance ID...";
            return;
        }

        MinecraftTarget::Ptr serverObject = nullptr;
        if (!server.isEmpty()) {
            serverObject = std::make_shared<MinecraftTarget>(MinecraftTarget::parse(server, false));
        } else if (!world.isEmpty()) {
            serverObject = std::make_shared<MinecraftTarget>(MinecraftTarget::parse(world, true));
        }
        MinecraftAccountPtr accountObject;
        if (!profile.isEmpty()) {
            accountObject = accounts()->getAccountByProfileName(profile);
            if (!accountObject) {
                qWarning() << "Launch command requires the specified profile to be valid. " << profile
                           << "does not resolve to any account.";
                return;
            }
        }

        launch(instance, offline ? LaunchMode::Offline : LaunchMode::Normal, serverObject, accountObject, offlineName);
    } else {
        qWarning() << "Received invalid message" << message;
    }
}

TranslationsModel* Application::translations()
{
    return m_translations.get();
}

JavaInstallList* Application::javalist()
{
    if (!m_javalist) {
        m_javalist.reset(new JavaInstallList());
    }
    return m_javalist.get();
}

QIcon Application::logo()
{
    // decoding the SVG resource is not free, so keep the icon around
    if (m_logo.isNull())
        m_logo = QIcon(":/" + BuildConfig.LAUNCHER_SVGFILENAME);
    return m_logo;
}

bool Application::openJsonEditor(const QString& filename)
{
    const QString file = QDir::current().absoluteFilePath(filename);
    if (m_settings->get("JsonEditor").toString().isEmpty()) {
        return DesktopServices::openUrl(QUrl::fromLocalFile(file));
    } else {
        // return DesktopServices::openFile(m_settings->get("JsonEditor").toString(), file);
        return DesktopServices::run(m_settings->get("JsonEditor").toString(), { file });
    }
}

bool Application::launch(BaseInstance* instance,
                         LaunchMode mode,
                         MinecraftTarget::Ptr targetToJoin,
                         MinecraftAccountPtr accountToUse,
                         const QString& offlineName)
{
    if (m_updateRunning) {
        qDebug() << "Cannot launch instances while an update is running. Please try again when updates are completed.";
    } else if (instance->canLaunch()) {
        QMutexLocker locker(&m_instanceExtrasMutex);
        auto& extras = m_instanceExtras[instance->id()];
        auto window = extras.window;
        if (window) {
            if (!window->saveAll()) {
                return false;
            }
        }
        auto& controller = extras.controller;
        controller.reset(new LaunchController());
        controller->setInstance(instance);
        controller->setLaunchMode(mode);
        controller->setProfiler(profilers().value(instance->settings()->get("Profiler").toString(), nullptr).get());
        controller->setTargetToJoin(targetToJoin);
        controller->setAccountToUse(accountToUse);
        controller->setOfflineName(offlineName);
        if (window) {
            controller->setParentWidget(window);
        } else if (m_mainWindow) {
            controller->setParentWidget(m_mainWindow);
        }
        connect(controller.get(), &LaunchController::finished, this, &Application::controllerFinished);
        addRunningInstance();
        QMetaObject::invokeMethod(controller.get(), &Task::start, Qt::QueuedConnection);

        // Update Discord Rich Presence
        QTimer::singleShot(2000, this, [instance]() {
            if (!instance->isRunning())
                return;  // the launch failed in the meantime
            QString mcVersion;
            if (auto mc = dynamic_cast<MinecraftInstance*>(instance); mc && mc->getPackProfile())
                mcVersion = mc->getPackProfile()->getComponentVersion(QStringLiteral("net.minecraft"));
            if (mcVersion.isEmpty())
                mcVersion = QStringLiteral("Loading...");
            if (APPLICATION->settings()->get("DiscordRPEnabled").toBool())
                DiscordRichPresence::instance()->updatePlayingMinecraft(
                    instance->name(), mcVersion, QDateTime::currentSecsSinceEpoch());
        });

        return true;
    } else if (instance->isRunning()) {
        showInstanceWindow(instance, "console");
        return true;
    } else if (instance->canEdit()) {
        showInstanceWindow(instance);
        return true;
    }
    return false;
}

bool Application::kill(BaseInstance* instance)
{
    if (!instance->isRunning()) {
        qWarning() << "Attempted to kill instance" << instance->id() << ", which isn't running.";
        return false;
    }
    QMutexLocker locker(&m_instanceExtrasMutex);
    auto& extras = m_instanceExtras[instance->id()];
    // NOTE: copy of the shared pointer keeps it alive
    auto& controller = extras.controller;
    locker.unlock();
    if (controller) {
        return controller->abort();
    }
    return true;
}

void Application::closeCurrentWindow()
{
    if (focusWindow())
        focusWindow()->close();
}

void Application::addRunningInstance()
{
    m_runningInstances++;
    if (m_runningInstances == 1) {
        emit updateAllowedChanged(false);
    }
}

void Application::subRunningInstance()
{
    if (m_runningInstances == 0) {
        qCritical() << "Something went really wrong and we now have less than 0 running instances... WTF";
        return;
    }
    m_runningInstances--;
    if (m_runningInstances == 0) {
        emit updateAllowedChanged(true);
    }
}

bool Application::shouldExitNow() const
{
    return m_runningInstances == 0 && m_openWindows == 0;
}

bool Application::updatesAreAllowed()
{
    return m_runningInstances == 0;
}

void Application::updateIsRunning(bool running)
{
    m_updateRunning = running;
}

void Application::controllerFinished()
{
    auto controller = qobject_cast<LaunchController*>(sender());
    if (!controller)
        return;
    auto id = controller->id();

    QMutexLocker locker(&m_instanceExtrasMutex);
    auto& extras = m_instanceExtras.at(id);

    const bool wasSuccessful = controller->wasSuccessful();

    // Update Discord Rich Presence back to idle
    if (APPLICATION->settings()->get("DiscordRPEnabled").toBool())
        DiscordRichPresence::instance()->updateIdle();

    // on success, do...
    if (wasSuccessful && controller->instance()->settings()->get("AutoCloseConsole").toBool()) {
        if (extras.window) {
            QMetaObject::invokeMethod(extras.window, &QWidget::close, Qt::QueuedConnection);
        }
    }
    extras.controller.reset();
    subRunningInstance();

    // quit when there are no more windows.
    if (shouldExitNow()) {
        m_status = wasSuccessful ? Succeeded : Failed;
        exit(wasSuccessful ? 0 : 1);
    }
}

void Application::ShowGlobalSettings(class QWidget* parent, QString open_page)
{
    if (!m_globalSettingsProvider) {
        return;
    }
    closeSplashScreen();
    emit globalSettingsAboutToOpen();
    {
        SettingsObject::Lock lock(APPLICATION->settings());
        PageDialog dlg(m_globalSettingsProvider.get(), open_page, parent);
        connect(&dlg, &PageDialog::applied, this, &Application::globalSettingsApplied);
        dlg.exec();
    }
}

void Application::applyLauncherFont()
{
    QFont font(settings()->get("LauncherFont").toString());
    int pointSize = settings()->get("LauncherFontSize").toInt();
    if (pointSize > 0)
        font.setPointSize(pointSize);
    setFont(font);
}

MainWindow* Application::showMainWindow(bool minimized)
{
    closeSplashScreen();
    if (m_mainWindow) {
        m_mainWindow->setWindowState(m_mainWindow->windowState() & ~Qt::WindowMinimized);
        m_mainWindow->raise();
        m_mainWindow->activateWindow();
    } else {
        m_mainWindow = new MainWindow();
        m_mainWindow->restoreState(QByteArray::fromBase64(APPLICATION->settings()->get("MainWindowState").toString().toUtf8()));
        m_mainWindow->restoreGeometry(QByteArray::fromBase64(APPLICATION->settings()->get("MainWindowGeometry").toString().toUtf8()));

        // The What's New toolbar (the renamed News toolbar) is new: a window state saved by an
        // older release still has it hidden, so reveal it once. Hiding it again afterwards sticks.
        if (!settings()->get("WhatsNewToolbarShown").toBool()) {
            m_mainWindow->showWhatsNewToolbar();
            settings()->set("WhatsNewToolbarShown", true);
        }

        if (minimized) {
            m_mainWindow->showMinimized();
        } else {
            m_mainWindow->show();
        }

        m_mainWindow->checkInstancePathForProblems();
        connect(this, &Application::updateAllowedChanged, m_mainWindow, &MainWindow::updatesAllowedChanged);
        connect(m_mainWindow, &MainWindow::isClosing, this, &Application::on_windowClose);
        m_openWindows++;

        // Auto-launch last instance if enabled
        if (!minimized && settings()->get("AutoLaunchLastInstance").toBool()) {
            QString lastId = settings()->get("LastLaunchedInstance").toString();
            if (!lastId.isEmpty()) {
                auto inst = instances()->getInstanceById(lastId);
                if (inst && !inst->isRunning()) {
                    QTimer::singleShot(500, this, [this, inst]() { launch(inst); });
                }
            }
        }

        // Discord Rich Presence
        if (APPLICATION->settings()->get("DiscordRPEnabled").toBool())
            DiscordRichPresence::instance()->init();
    }
    return m_mainWindow;
}

void Application::handleSessionEnd()
{
    // The OS is ending the session (Windows WM_QUERYENDSESSION/WM_ENDSESSION, Linux session end,
    // macOS logout). That is not a crash: take the crash marker with us so the next run knows.
    qDebug() << "The session is ending - removing the crash marker.";
    if (m_crashMarker) {
        m_crashMarker->remove();
    }
}

void Application::setupCrashMarkerHousekeeping()
{
    if (!m_crashMarker) {
        return;
    }
    m_crashMarker->startHeartbeat();

#if defined(Q_OS_WIN)
    // Windows may deliver WM_QUERYENDSESSION/WM_ENDSESSION while the Qt event loop is blocked in
    // a native dialog or a long paint, and Ctrl+C / closing the console window arrives as a
    // console control event on a thread of its own. Qt's commitDataRequest does not fire on
    // every one of those paths, so watch for them here as well. The console handler must be
    // async-safe: it only deletes the marker file and leaves the rest of the shutdown to the
    // default handler / the GUI thread.
    installWindowsConsoleHandler();
#endif
}

#if defined(Q_OS_WIN)
void Application::installWindowsConsoleHandler()
{
    g_crashMarker.store(m_crashMarker);
    SetConsoleCtrlHandler(crashMarkerConsoleHandler, TRUE);
}
#endif

ViewLogWindow* Application::showLogWindow()
{
    closeSplashScreen();
    if (m_viewLogWindow) {
        m_viewLogWindow->setWindowState(m_viewLogWindow->windowState() & ~Qt::WindowMinimized);
        m_viewLogWindow->raise();
        m_viewLogWindow->activateWindow();
    } else {
        m_viewLogWindow = new ViewLogWindow();
        connect(m_viewLogWindow, &ViewLogWindow::isClosing, this, &Application::on_windowClose);
        m_openWindows++;
    }
    return m_viewLogWindow;
}

InstanceWindow* Application::showInstanceWindow(BaseInstance* instance, QString page)
{
    if (!instance)
        return nullptr;
    closeSplashScreen();
    auto id = instance->id();
    QMutexLocker locker(&m_instanceExtrasMutex);
    auto& extras = m_instanceExtras[id];
    auto& window = extras.window;

    if (window) {
// If the window is minimized on macOS or Windows, activate and bring it up
#ifdef Q_OS_MACOS
        if (window->isMinimized()) {
            window->setWindowState(window->windowState() & ~Qt::WindowMinimized);
        }
#elif defined(Q_OS_WIN)
        if (window->isMinimized()) {
            window->showNormal();
        }
#endif

        window->raise();
        window->activateWindow();
    } else {
        window = new InstanceWindow(instance);
        m_openWindows++;
        connect(window, &InstanceWindow::isClosing, this, &Application::on_windowClose);
    }

    if (!page.isEmpty()) {
        window->selectPage(page);
    }
    if (extras.controller) {
        extras.controller->setParentWidget(window);
    }
    return window;
}

void Application::on_windowClose()
{
    m_openWindows--;
    auto instWindow = qobject_cast<InstanceWindow*>(sender());
    if (instWindow) {
        QMutexLocker locker(&m_instanceExtrasMutex);
        auto& extras = m_instanceExtras[instWindow->instanceId()];
        extras.window = nullptr;
        if (extras.controller) {
            extras.controller->setParentWidget(m_mainWindow);
        }
    }
    auto mainWindow = qobject_cast<MainWindow*>(sender());
    if (mainWindow) {
        m_mainWindow = nullptr;
    }
    auto logWindow = qobject_cast<ViewLogWindow*>(sender());
    if (logWindow) {
        m_viewLogWindow = nullptr;
    }
    // quit when there are no more windows.
    if (shouldExitNow()) {
        exit(0);
    }
}

void Application::updateProxySettings(QString proxyTypeStr, QString addr, int port, QString user, QString password)
{
    // Set the application proxy settings.
    if (proxyTypeStr == "SOCKS5") {
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::Socks5Proxy, addr, port, user, password));
    } else if (proxyTypeStr == "HTTP") {
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy, addr, port, user, password));
    } else if (proxyTypeStr == "None") {
        // If we have no proxy set, set no proxy and return.
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    } else {
        // If we have "Default" selected, set Qt to use the system proxy settings.
        QNetworkProxyFactory::setUseSystemConfiguration(true);
    }

    qDebug() << "Detecting proxy settings...";
    QNetworkProxy proxy = QNetworkProxy::applicationProxy();
    m_network->setProxy(proxy);

    QString proxyDesc;
    if (proxy.type() == QNetworkProxy::NoProxy) {
        qDebug() << "Using no proxy is an option!";
        return;
    }
    switch (proxy.type()) {
        case QNetworkProxy::DefaultProxy:
            proxyDesc = "Default proxy: ";
            break;
        case QNetworkProxy::Socks5Proxy:
            proxyDesc = "Socks5 proxy: ";
            break;
        case QNetworkProxy::HttpProxy:
            proxyDesc = "HTTP proxy: ";
            break;
        case QNetworkProxy::HttpCachingProxy:
            proxyDesc = "HTTP caching: ";
            break;
        case QNetworkProxy::FtpCachingProxy:
            proxyDesc = "FTP caching: ";
            break;
        default:
            proxyDesc = "DERP proxy: ";
            break;
    }
    proxyDesc += QString("%1:%2").arg(proxy.hostName()).arg(proxy.port());
    qDebug() << proxyDesc;
}

HttpMetaCache* Application::metacache()
{
    return m_metacache.get();
}

QNetworkAccessManager* Application::network()
{
    return m_network.get();
}

Meta::Index* Application::metadataIndex()
{
    if (!m_metadataIndex) {
        m_metadataIndex.reset(new Meta::Index());
    }
    return m_metadataIndex.get();
}

void Application::updateConfiguredCapabilities()
{
    m_capabilities = None;
    if (!getMSAClientID().isEmpty())
        m_capabilities |= SupportsMSA;
    if (!getFlameAPIKey().isEmpty())
        m_capabilities |= SupportsFlame;
}

void Application::updateCapabilities()
{
    updateConfiguredCapabilities();

#ifdef Q_OS_LINUX
    if (gamemode_query_status() >= 0)
        m_capabilities |= SupportsGameMode;

    if (!LibraryUtils::findMangoHud().isEmpty())
        m_capabilities |= SupportsMangoHud;
#endif
}

void Application::detectLibraries()
{
#ifdef Q_OS_LINUX
    m_detectedGLFWPath = LibraryUtils::find(BuildConfig.GLFW_LIBRARY_NAME);
    m_detectedOpenALPath = LibraryUtils::find(BuildConfig.OPENAL_LIBRARY_NAME);
    qDebug() << "Detected native libraries:" << m_detectedGLFWPath << m_detectedOpenALPath;
#endif
}

QString Application::getJarPath(QString jarFile)
{
    QStringList potentialPaths = {
#if defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD) || defined(Q_OS_OPENBSD)
        FS::PathCombine(m_rootPath, "share", BuildConfig.LAUNCHER_NAME),
#endif
#if defined(Q_OS_MACOS)
        FS::PathCombine(applicationDirPath(), "..", "Resources", "jars"),
#endif
        FS::PathCombine(m_rootPath, "jars"), FS::PathCombine(applicationDirPath(), "jars"),
        FS::PathCombine(applicationDirPath(), "..", "jars"),  // from inside build dir, for debuging
        FS::PathCombine(m_dataPath, "libraries")  // persistent static path for AppImage compat
    };
    for (QString p : potentialPaths) {
        QString jarPath = FS::PathCombine(p, jarFile);
        if (QFileInfo(jarPath).isFile())
            return jarPath;
    }
    return {};
}

QString Application::getMSAClientID()
{
    QString clientIDOverride = m_settings->get("MSAClientIDOverride").toString();
    if (!clientIDOverride.isEmpty()) {
        return clientIDOverride;
    }

    return BuildConfig.MSA_CLIENT_ID;
}

QString Application::getFlameAPIKey()
{
    QString keyOverride = m_settings->get("FlameKeyOverride").toString();
    if (!keyOverride.isEmpty()) {
        return keyOverride;
    }

    return BuildConfig.FLAME_API_KEY;
}

QString Application::getModrinthAPIToken()
{
    QString tokenOverride = m_settings->get("ModrinthToken").toString();
    if (!tokenOverride.isEmpty())
        return tokenOverride;

    return QString();
}

QString Application::getUserAgent()
{
    QString uaOverride = m_settings->get("UserAgentOverride").toString();
    if (!uaOverride.isEmpty()) {
        return uaOverride.replace("$LAUNCHER_VER", BuildConfig.printableVersionString());
    }

    return BuildConfig.USER_AGENT;
}

// The files a data migration copies; everything else in the old root is left alone.
static QList<Filter> migrationFilters(const QString& configFile)
{
    using namespace Filters;

    QList<Filter> filters;
    filters.append(equals(configFile));
    filters.append(equals(BuildConfig.LAUNCHER_CONFIGFILE));  // it's possible that we already used that directory before
    filters.append(startsWith("logs/"));
    filters.append(equals("accounts.json"));
    filters.append(startsWith("accounts/"));
    filters.append(startsWith("assets/"));
    filters.append(startsWith("icons/"));
    filters.append(startsWith("instances/"));
    filters.append(startsWith("libraries/"));
    filters.append(startsWith("mods/"));
    filters.append(startsWith("themes/"));
    return filters;
}

bool Application::handleDataMigration(const QString& currentData,
                                      const QString& oldData,
                                      const QString& name,
                                      const QString& configFile) const
{
    QString nomigratePath = FS::PathCombine(currentData, name + "_nomigrate.txt");
    QStringList configPaths = { FS::PathCombine(oldData, configFile), FS::PathCombine(oldData, BuildConfig.LAUNCHER_CONFIGFILE) };

    QLocale locale;

    // Is there a valid config at the old location?
    bool configExists = false;
    for (QString configPath : configPaths) {
        configExists |= QFileInfo::exists(configPath);
    }

    if (!configExists || QFileInfo::exists(nomigratePath)) {
        qDebug() << "<> No migration needed from" << name;
        return false;
    }

    QString message;
    bool currentExists = QFileInfo::exists(FS::PathCombine(currentData, BuildConfig.LAUNCHER_CONFIGFILE));

    if (currentExists) {
        message = tr("Old data from %1 was found, but you already have existing data for %2. Sadly you will need to migrate yourself. Do "
                     "you want to be reminded of the pending data migration next time you start %2?")
                      .arg(name, BuildConfig.LAUNCHER_DISPLAYNAME);
    } else {
        message = tr("It looks like you used %1 before. Do you want to migrate your data to the new location of %2?")
                      .arg(name, BuildConfig.LAUNCHER_DISPLAYNAME);

        QFileInfo logInfo(FS::PathCombine(oldData, name + "-0.log"));
        if (logInfo.exists()) {
            QString lastModified = logInfo.lastModified().toString(locale.dateFormat());
            message = tr("It looks like you used %1 on %2 before. Do you want to migrate your data to the new location of %3?")
                          .arg(name, lastModified, BuildConfig.LAUNCHER_DISPLAYNAME);
        }
    }

    QMessageBox::StandardButton askMoveDialogue =
        QMessageBox::question(nullptr, BuildConfig.LAUNCHER_DISPLAYNAME, message, QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);

    auto setDoNotMigrate = [&nomigratePath] {
        QFile file(nomigratePath);
        if (!file.open(QIODevice::WriteOnly)) {
            qWarning() << "setDoNotMigrate failed; Failed to open file" << file.fileName() << "for writing:" << file.errorString();
        }
    };

    // create no-migrate file if user doesn't want to migrate
    if (askMoveDialogue != QMessageBox::Yes) {
        qDebug() << "<> Migration declined for" << name;
        setDoNotMigrate();
        return currentExists;  // cancel further migrations, if we already have a data directory
    }

    if (!currentExists) {
        // Migrate!
        ProgressDialog diag;
        DataMigrationTask task(oldData, currentData, Filters::any(migrationFilters(configFile)));
        if (diag.execWithTask(&task)) {
            qDebug() << "<> Migration succeeded";
            setDoNotMigrate();
        } else {
            QString reason = task.failReason();
            QMessageBox::critical(nullptr, BuildConfig.LAUNCHER_DISPLAYNAME, tr("Migration failed! Reason: %1").arg(reason));
        }
    } else {
        qWarning() << "<> Migration was skipped, due to existing data";
    }
    return true;
}

// Instances can be stranded when the data root flips (portable.txt added/removed or a different launch), so offer them back.
bool Application::handleFlippedDataRoot(const QString& currentData, const QString& oldData) const
{
    const QString curRoot = QDir(currentData).absolutePath();
    const QString oldRoot = QDir(oldData).absolutePath();
    if (curRoot.isEmpty() || oldRoot.isEmpty() || curRoot == oldRoot)
        return false;

    const auto hasInstances = [](const QString& root) {
        return !QDir(FS::PathCombine(root, "instances")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty();
    };

    // only interesting when the other root holds instances and ours has none
    if (hasInstances(curRoot) || !hasInstances(oldRoot))
        return false;

    const QString nomigratePath = FS::PathCombine(curRoot, BuildConfig.LAUNCHER_APP_BINARY_NAME + "_dataroot_nomigrate.txt");
    if (QFileInfo::exists(nomigratePath))
        return false;

    auto setDoNotMigrate = [&nomigratePath] {
        QFile file(nomigratePath);
        if (!file.open(QIODevice::WriteOnly))
            qWarning() << "setDoNotMigrate failed; Failed to open file" << file.fileName() << "for writing:" << file.errorString();
    };

    QString message = tr("Instances were found at %1, but %2 is looking in %3. Do you want to migrate them to the new location?")
                          .arg(oldRoot, BuildConfig.LAUNCHER_DISPLAYNAME, curRoot);

    if (QMessageBox::question(nullptr, BuildConfig.LAUNCHER_DISPLAYNAME, message, QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes)
        != QMessageBox::Yes) {
        qDebug() << "<> Data root migration declined for" << oldRoot;
        setDoNotMigrate();
        return false;
    }

    ProgressDialog diag;
    DataMigrationTask task(oldRoot, curRoot, Filters::any(migrationFilters(BuildConfig.LAUNCHER_CONFIGFILE)));
    if (diag.execWithTask(&task)) {
        qDebug() << "<> Data root migration succeeded for" << oldRoot;
        setDoNotMigrate();
        return true;
    }

    QMessageBox::critical(nullptr, BuildConfig.LAUNCHER_DISPLAYNAME, tr("Migration failed! Reason: %1").arg(task.failReason()));
    return false;
}

// First launch of a portable install: offer to copy data from an existing system install.
bool Application::handlePortableMigration(const QString& currentData) const
{
    const QString portableRoot = QDir(m_rootPath).absolutePath();
    const QString curRoot = QDir(currentData).absolutePath();

    // (a) portable mode is active via the marker or the resolved portable paths
    if (!m_portable && !QFile::exists(FS::PathCombine(portableRoot, "portable.txt")))
        return false;

    // only when the portable folder itself is the data dir
    const QString userDataRoot = QDir(FS::PathCombine(portableRoot, "UserData")).absolutePath();
    if (curRoot != portableRoot && curRoot != userDataRoot)
        return false;

    // never ask twice for the same portable folder
    const QString declinedPath = FS::PathCombine(curRoot, ".portable_migration_declined");
    if (QFileInfo::exists(declinedPath)) {
        qDebug() << "<> Portable migration previously declined for" << curRoot;
        return false;
    }

    const auto instanceCountIn = [](const QString& root) {
        return QDir(FS::PathCombine(root, "instances")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size();
    };

    // (b) the portable folder must hold no launcher data yet
    const bool portableHasData = instanceCountIn(curRoot) > 0 ||
                                 QFileInfo::exists(FS::PathCombine(curRoot, "accounts.json")) ||
                                 QFileInfo::exists(FS::PathCombine(curRoot, BuildConfig.LAUNCHER_CONFIGFILE));
    if (portableHasData)
        return false;

    // (c) the system path is where the launcher looks with portable mode off
    QDir systemDir(FS::PathCombine(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation), ".."));
    const QString systemRoot = systemDir.absolutePath();
    if (systemRoot == curRoot)
        return false;
    const int instanceCount = instanceCountIn(systemRoot);
    if (instanceCount <= 0)
        return false;

    const QString message =
        tr("Found %n instance(s) in your existing install at %1.\nCopy them into this portable folder? This will move your accounts, settings, and instance list into the portable location.", "", instanceCount)
            .arg(systemRoot);

    if (logModel)
        logModel->append(MessageLevel::Launcher, QStringLiteral("<> Portable migration prompt shown for ") + systemRoot);
    qInfo() << "<> Portable migration prompt shown for" << systemRoot;

    // these dialogs are the only windows alive; closing them must not quit the app
    const bool quitOnClose = qApp->quitOnLastWindowClosed();
    qApp->setQuitOnLastWindowClosed(false);

    QCheckBox dontAskAgain(tr("Don't ask again for this portable folder"));
    std::unique_ptr<QMessageBox> box(CustomMessageBox::selectable(nullptr, BuildConfig.LAUNCHER_DISPLAYNAME, message,
                                                                  QMessageBox::Question, QMessageBox::Yes | QMessageBox::No,
                                                                  QMessageBox::Yes, &dontAskAgain));
    box->button(QMessageBox::Yes)->setText(tr("Yes, copy them"));
    box->button(QMessageBox::No)->setText(tr("No, start fresh"));
    const bool accepted = box->exec() == QMessageBox::Yes;

    if (!accepted) {
        if (logModel)
            logModel->append(MessageLevel::Launcher, QStringLiteral("<> Portable migration declined for ") + systemRoot);
        qInfo() << "<> Portable migration declined for" << systemRoot;
        if (dontAskAgain.isChecked()) {
            QFile marker(declinedPath);
            if (!marker.open(QIODevice::WriteOnly))
                qWarning() << "Failed to write portable migration marker" << declinedPath << ":" << marker.errorString();
        }
        qApp->setQuitOnLastWindowClosed(quitOnClose);
        return false;
    }

    if (logModel)
        logModel->append(MessageLevel::Launcher, QStringLiteral("<> Portable migration accepted for ") + systemRoot);
    qInfo() << "<> Portable migration accepted for" << systemRoot;

    qDebug() << "MIGRATION: starting";
    ProgressDialog diag;
    DataMigrationTask task(systemRoot, curRoot, Filters::any(migrationFilters(BuildConfig.LAUNCHER_CONFIGFILE)));
    const bool result = diag.execWithTask(&task);
    qDebug() << "MIGRATION: finished, result =" << result;
    if (result) {
        qInfo() << "<> Portable migration succeeded for" << systemRoot;
        qDebug() << "STARTUP: continuing into normal launcher startup";
        qApp->setQuitOnLastWindowClosed(quitOnClose);
        return true;
    }

    QMessageBox::critical(nullptr, BuildConfig.LAUNCHER_DISPLAYNAME, tr("Migration failed! Reason: %1").arg(task.failReason()));
    qApp->setQuitOnLastWindowClosed(quitOnClose);
    QMetaObject::invokeMethod(qApp, []() { exit(1); }, Qt::QueuedConnection);
    return false;
}

// The custom data root lives in QSettings (registry/XDG config), outside the data dir itself:
// the launcher has to know where to look before it can open its own settings file.
QString Application::customDataRoot() const
{
    QSettings settings(BuildConfig.LAUNCHER_NAME, BuildConfig.LAUNCHER_NAME);
    return settings.value(QStringLiteral("DataRoot")).toString().trimmed();
}

void Application::setCustomDataRoot(const QString& path)
{
    QSettings settings(BuildConfig.LAUNCHER_NAME, BuildConfig.LAUNCHER_NAME);
    if (path.trimmed().isEmpty())
        settings.remove(QStringLiteral("DataRoot"));
    else
        settings.setValue(QStringLiteral("DataRoot"), path.trimmed());
    settings.sync();
}

// Copies everything to the new root (the open log file stays behind: it is locked while we run and
// regenerated on the next start) and remembers the new root for the next launch. The old folder is
// kept untouched, as a backup until the user deletes it.
bool Application::moveDataRootTo(const QString& targetPath, QWidget* parent)
{
    const QString target = QDir(targetPath).absolutePath();
    auto copyEverythingButLogs = [](const QString& src) { return !src.startsWith(QStringLiteral("logs/")); };

    ProgressDialog diag(parent);
    DataMigrationTask task(m_dataPath, target, copyEverythingButLogs);
    if (diag.execWithTask(&task)) {
        setCustomDataRoot(target);
        qInfo() << "<> Data root moved to" << target;
        return true;
    }
    qWarning() << "<> Moving data root to" << target << "failed:" << task.failReason();
    return false;
}

void Application::triggerUpdateCheck()
{
    if (m_updater) {
        qDebug() << "Checking for updates.";
        m_updater->setBetaAllowed(false);  // There are no other channels than stable
        m_updater->checkForUpdates();
    } else {
        qDebug() << "Updater not available.";
    }
}

bool Application::triggerUpdatePreview()
{
    if (!m_updater)
        return false;
    return m_updater->previewLatestRelease();
}

QUrl Application::normalizeImportUrl(const QString& url)
{
    auto local_file = QFileInfo(url);
    if (local_file.exists()) {
        return QUrl::fromLocalFile(local_file.absoluteFilePath());
    } else {
        return QUrl::fromUserInput(url);
    }
}

const QString Application::javaPath()
{
    return m_settings->get("JavaDir").toString();
}

void Application::addQSavePath(QString path)
{
    QMutexLocker locker(&m_qsaveResourcesMutex);
    m_qsaveResources[path] = m_qsaveResources.value(path, 0) + 1;
}

void Application::removeQSavePath(QString path)
{
    QMutexLocker locker(&m_qsaveResourcesMutex);
    auto count = m_qsaveResources.value(path, 0) - 1;
    if (count <= 0) {
        m_qsaveResources.remove(path);
    } else {
        m_qsaveResources[path] = count;
    }
}

bool Application::checkQSavePath(QString path)
{
    QMutexLocker locker(&m_qsaveResourcesMutex);
    for (auto partialPath : m_qsaveResources.keys()) {
        if (path.startsWith(partialPath) && m_qsaveResources.value(partialPath, 0) > 0) {
            return true;
        }
    }
    return false;
}
