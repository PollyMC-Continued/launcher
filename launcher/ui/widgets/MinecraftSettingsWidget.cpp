// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (c) 2022 Jamie Mansfield <jmansfield@cadixdev.org>
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
 *  Copyright (C) 2024 TheKodeToad <TheKodeToad@proton.me>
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

#include "MinecraftSettingsWidget.h"
#include "modplatform/ModIndex.h"
#include "ui_MinecraftSettingsWidget.h"

#include <QFileDialog>
#include "Application.h"
#include "BuildConfig.h"
#include "Json.h"
#include "minecraft/PackProfile.h"
#include "ui/dialogs/GpuDriverGuideDialog.h"
#include "minecraft/WorldList.h"
#include "minecraft/auth/AccountList.h"
#include "settings/Setting.h"
#include "ui/pages/global/SettingDescription.h"

MinecraftSettingsWidget::MinecraftSettingsWidget(MinecraftInstance* instance, QWidget* parent)
    : QWidget(parent), m_instance(std::move(instance)), m_ui(new Ui::MinecraftSettingsWidget)
{
    m_ui->setupUi(this);
    connect(m_ui->gpuDriverGuideButton, &QPushButton::clicked, this, [this] { GpuDriverGuideDialog(this).exec(); });

    // muted description lines under a setting, styled like the other settings pages
    styleSettingDescriptions(this);

    // More air between the cards, so every heading clearly belongs to the card under it (it used to sit
    // closer to the card above), and a little room between the tab strip and the first heading.
    for (auto* pageLayout : { m_ui->verticalLayout_5, m_ui->verticalLayout_7 })
        pageLayout->setSpacing(18);
    for (auto* paneLayout : { m_ui->verticalLayout_3, m_ui->verticalLayout_8, m_ui->verticalLayout_11 })
        paneLayout->setContentsMargins(0, 14, 0, 0);

    // Window size: plain, centred number fields. The little arrow buttons only floated next to the field;
    // typing, the mouse wheel and the Up/Down keys still change the value.
    for (auto* spin : { m_ui->windowWidthSpinBox, m_ui->windowHeightSpinBox }) {
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        spin->setAlignment(Qt::AlignCenter);
        spin->setFixedWidth(68);
    }

    // Add resolution presets
    m_resolutionPresets = new QComboBox(this);
    m_resolutionPresets->addItem(tr("Custom"));
    m_resolutionPresets->addItem("1280x720 (HD)");
    m_resolutionPresets->addItem("1920x1080 (Full HD)");
    m_resolutionPresets->addItem("2560x1440 (2K)");
    m_resolutionPresets->addItem("3840x2160 (4K)");
    m_resolutionPresets->addItem("854x480 (Default)");
    m_resolutionPresets->setToolTip(tr("Quick resolution presets"));
    m_ui->resolutionPresetRowLayout->addWidget(m_resolutionPresets);
    m_ui->labelResolutionPreset->setBuddy(m_resolutionPresets);

    connect(m_resolutionPresets, &QComboBox::currentTextChanged, this, [this](const QString& text) {
        if (text.contains("1280")) { m_ui->windowWidthSpinBox->setValue(1280); m_ui->windowHeightSpinBox->setValue(720); }
        else if (text.contains("1920")) { m_ui->windowWidthSpinBox->setValue(1920); m_ui->windowHeightSpinBox->setValue(1080); }
        else if (text.contains("2560")) { m_ui->windowWidthSpinBox->setValue(2560); m_ui->windowHeightSpinBox->setValue(1440); }
        else if (text.contains("3840")) { m_ui->windowWidthSpinBox->setValue(3840); m_ui->windowHeightSpinBox->setValue(2160); }
        else if (text.contains("854")) { m_ui->windowWidthSpinBox->setValue(854); m_ui->windowHeightSpinBox->setValue(480); }
    });

    if (m_instance == nullptr) {
        m_ui->settingsTabs->removeTab(1);

        m_ui->openGlobalSettingsButton->setVisible(false);
        m_ui->instanceAccountGroupBox->hide();
        m_ui->serverJoinGroupBox->hide();
        m_ui->globalDataPacksGroupBox->hide();
        m_ui->loaderGroup->hide();
    } else {
        m_javaSettings = new JavaSettingsWidget(m_instance, this);
        m_ui->javaScrollArea->setWidget(m_javaSettings);

        m_ui->showGameTime->setText(tr("Show time &playing this instance"));
        m_ui->recordGameTime->setText(tr("&Record time playing this instance"));
        m_ui->showGlobalGameTime->hide();
        m_ui->showGameTimeWithoutDays->hide();

        m_ui->maximizedWarning->setText(
            tr("<span style=\" font-weight:600; color:#f5c211;\">Warning</span><span style=\" color:#f5c211;\">: The maximized option is "
               "not fully supported on this Minecraft version.</span>"));

        m_ui->consoleSettingsBox->setCheckable(true);
        m_ui->windowSizeGroupBox->setCheckable(true);
        m_ui->nativeWorkaroundsGroupBox->setCheckable(true);
        m_ui->perfomanceGroupBox->setCheckable(true);
        m_ui->gameTimeGroupBox->setCheckable(true);
        m_ui->legacySettingsGroupBox->setCheckable(true);

        m_quickPlaySingleplayer = m_instance->traits().contains("feature:is_quick_play_singleplayer");
        if (m_quickPlaySingleplayer) {
            auto worlds = m_instance->worldList();
            worlds->update();
            for (const auto& world : worlds->allWorlds()) {
                m_ui->worldsCb->addItem(world.folderName());
            }
        } else {
            m_ui->worldsCb->hide();
            m_ui->worldJoinButton->hide();
            m_ui->serverJoinAddressButton->setChecked(true);
            m_ui->serverJoinAddress->setEnabled(true);
            m_ui->serverJoinAddressButton->setStyleSheet("QRadioButton::indicator { width: 0px; height: 0px; }");
        }

        connect(m_ui->openGlobalSettingsButton, &QCommandLinkButton::clicked, this, &MinecraftSettingsWidget::openGlobalSettings);
        connect(m_ui->serverJoinAddressButton, &QAbstractButton::toggled, m_ui->serverJoinAddress, &QWidget::setEnabled);
        connect(m_ui->worldJoinButton, &QAbstractButton::toggled, m_ui->worldsCb, &QWidget::setEnabled);

        connect(m_ui->globalDataPacksGroupBox, &QGroupBox::toggled, this, [this](bool value) {
            m_instance->settings()->set("GlobalDataPacksEnabled", value);
            if (!value)
                m_instance->settings()->reset("GlobalDataPacksPath");
        });
        connect(m_ui->dataPacksPathEdit, &QLineEdit::editingFinished, this, &MinecraftSettingsWidget::saveDataPacksPath);
        connect(m_ui->dataPacksPathBrowse, &QPushButton::clicked, this, &MinecraftSettingsWidget::selectDataPacksFolder);

        connect(m_ui->loaderGroup, &QGroupBox::toggled, this, [this](bool value) {
            m_instance->settings()->set("OverrideModDownloadLoaders", value);
            if (value)
                saveSelectedLoaders();
            else
                m_instance->settings()->reset("ModDownloadLoaders");
        });

        for (auto c : { m_ui->neoForge, m_ui->forge, m_ui->fabric, m_ui->quilt, m_ui->liteLoader, m_ui->babric, m_ui->btaBabric,
                        m_ui->legacyFabric, m_ui->ornithe, m_ui->rift }) {
            connect(c, &QCheckBox::stateChanged, this, &MinecraftSettingsWidget::saveSelectedLoaders);
        }
    }

    m_ui->maximizedWarning->hide();

    connect(m_ui->maximizedCheckBox, &QCheckBox::toggled, this,
            [this](const bool value) { m_ui->maximizedWarning->setVisible(value && (m_instance == nullptr || !m_instance->isLegacy())); });

#if !defined(Q_OS_LINUX)
    m_ui->perfomanceGroupBox->hide();
#endif

    if (!(APPLICATION->capabilities() & Application::SupportsGameMode)) {
        m_ui->enableFeralGamemodeCheck->setDisabled(true);
        m_ui->enableFeralGamemodeCheck->setToolTip(tr("Feral Interactive's GameMode could not be found on your system."));
    }

    if (!(APPLICATION->capabilities() & Application::SupportsMangoHud)) {
        m_ui->enableMangoHud->setEnabled(false);
        m_ui->enableMangoHud->setToolTip(tr("MangoHud could not be found on your system."));
    }

    connect(m_ui->useNativeOpenALCheck, &QAbstractButton::toggled, m_ui->lineEditOpenALPath, &QWidget::setEnabled);
    connect(m_ui->useNativeGLFWCheck, &QAbstractButton::toggled, m_ui->lineEditGLFWPath, &QWidget::setEnabled);

    loadSettings();

    // A label with a "&" but no buddy would show the ampersand itself ("&Window Size:"): drop the mnemonic there.
    for (auto* label : findChildren<QLabel*>()) {
        QString text = label->text();
        if (label->buddy() || !text.contains(QLatin1Char('&')) || text.contains(QLatin1Char('<')))
            continue;
        text.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
        text.remove(QLatin1Char('&'));
        text.replace(QLatin1Char('\x01'), QLatin1Char('&'));
        label->setText(text);
    }

    updateRowDividers();
    applyTheme();
}

MinecraftSettingsWidget::~MinecraftSettingsWidget()
{
    delete m_ui;
}

void MinecraftSettingsWidget::loadSettings()
{
    SettingsObject* settings;

    if (m_instance != nullptr)
        settings = m_instance->settings();
    else
        settings = APPLICATION->settings();

    // Game Window
    m_ui->windowSizeGroupBox->setChecked(m_instance == nullptr || settings->get("OverrideWindow").toBool() ||
                                         settings->get("OverrideMiscellaneous").toBool());
    m_ui->maximizedCheckBox->setChecked(settings->get("LaunchMaximized").toBool());
    m_ui->windowWidthSpinBox->setValue(settings->get("MinecraftWinWidth").toInt());
    m_ui->windowHeightSpinBox->setValue(settings->get("MinecraftWinHeight").toInt());
    m_ui->closeAfterLaunchCheck->setChecked(settings->get("CloseAfterLaunch").toBool());
    m_ui->quitAfterGameStopCheck->setChecked(settings->get("QuitAfterGameStop").toBool());

    // Game Time
    m_ui->gameTimeGroupBox->setChecked(m_instance == nullptr || settings->get("OverrideGameTime").toBool());
    m_ui->showGameTime->setChecked(settings->get("ShowGameTime").toBool());
    m_ui->recordGameTime->setChecked(settings->get("RecordGameTime").toBool());
    m_ui->showGlobalGameTime->setChecked(m_instance == nullptr && settings->get("ShowGlobalGameTime").toBool());
    m_ui->showGameTimeWithoutDays->setChecked(m_instance == nullptr && settings->get("ShowGameTimeWithoutDays").toBool());

    // Console
    m_ui->consoleSettingsBox->setChecked(m_instance == nullptr || settings->get("OverrideConsole").toBool());
    m_ui->showConsoleCheck->setChecked(settings->get("ShowConsole").toBool());
    m_ui->autoCloseConsoleCheck->setChecked(settings->get("AutoCloseConsole").toBool());
    m_ui->showConsoleErrorCheck->setChecked(settings->get("ShowConsoleOnError").toBool());

    if (m_javaSettings != nullptr)
        m_javaSettings->loadSettings();

    // Custom commands
    m_ui->customCommands->initialize(m_instance != nullptr, m_instance == nullptr || settings->get("OverrideCommands").toBool(),
                                     settings->get("PreLaunchCommand").toString(), settings->get("WrapperCommand").toString(),
                                     settings->get("PostExitCommand").toString());

    // Environment variables
    m_ui->environmentVariables->initialize(m_instance != nullptr, m_instance == nullptr || settings->get("OverrideEnv").toBool(),
                                           Json::toMap(settings->get("Env").toString()));

    // Legacy Tweaks
    m_ui->legacySettingsGroupBox->setChecked(m_instance == nullptr || settings->get("OverrideLegacySettings").toBool());
    m_ui->onlineFixes->setChecked(settings->get("OnlineFixes").toBool());

    // Native Libraries
    m_ui->nativeWorkaroundsGroupBox->setChecked(m_instance == nullptr || settings->get("OverrideNativeWorkarounds").toBool());
    m_ui->useNativeGLFWCheck->setChecked(settings->get("UseNativeGLFW").toBool());
    m_ui->lineEditGLFWPath->setText(settings->get("CustomGLFWPath").toString().trimmed());
#ifdef Q_OS_LINUX
    m_ui->lineEditGLFWPath->setPlaceholderText(APPLICATION->m_detectedGLFWPath);
#else
    m_ui->lineEditGLFWPath->setPlaceholderText(tr("Path to %1 library file").arg(BuildConfig.GLFW_LIBRARY_NAME));
#endif
    m_ui->useNativeOpenALCheck->setChecked(settings->get("UseNativeOpenAL").toBool());
    m_ui->lineEditOpenALPath->setText(settings->get("CustomOpenALPath").toString().trimmed());
#ifdef Q_OS_LINUX
    m_ui->lineEditOpenALPath->setPlaceholderText(APPLICATION->m_detectedOpenALPath);
#else
    m_ui->lineEditOpenALPath->setPlaceholderText(tr("Path to %1 library file").arg(BuildConfig.OPENAL_LIBRARY_NAME));
#endif

    // Performance
    m_ui->perfomanceGroupBox->setChecked(m_instance == nullptr || settings->get("OverridePerformance").toBool());
    m_ui->enableFeralGamemodeCheck->setChecked(settings->get("EnableFeralGamemode").toBool());
    m_ui->enableMangoHud->setChecked(settings->get("EnableMangoHud").toBool());
    m_ui->useDiscreteGpuCheck->setChecked(settings->get("UseDiscreteGpu").toBool());
#ifdef Q_OS_WIN
    // The registry preference is per javaw.exe path and machine-wide for
    // that binary — say so, instead of the generic Linux wording in the .ui.
    m_ui->useDiscreteGpuCheck->setToolTip(tr("Sets Windows' GPU preference for this Java installation to High performance. Affects every app "
                                             "using the same javaw.exe."));
#endif
    m_ui->useZink->setChecked(settings->get("UseZink").toBool());
    m_ui->useSoftwareRendering->setChecked(settings->get("SoftwareRendering").toBool());
#ifndef Q_OS_WIN
    // software rendering and the driver guide are Windows features
    m_ui->useSoftwareRendering->setVisible(false);
    m_ui->gpuDriverGuideButton->setVisible(false);
#endif

    if (m_instance != nullptr) {
        // HACK: if we change enable state of child widgets while it's unchecked this creates inconsistency
        m_ui->serverJoinGroupBox->setChecked(true);

        if (auto server = settings->get("JoinServerOnLaunchAddress").toString(); !server.isEmpty()) {
            m_ui->serverJoinAddress->setText(server);
            m_ui->serverJoinAddressButton->setChecked(true);
            m_ui->worldJoinButton->setChecked(false);
            m_ui->serverJoinAddress->setEnabled(true);
            m_ui->worldsCb->setEnabled(false);
        } else if (auto world = settings->get("JoinWorldOnLaunch").toString(); !world.isEmpty() && m_quickPlaySingleplayer) {
            m_ui->worldsCb->setCurrentText(world);
            m_ui->serverJoinAddressButton->setChecked(false);
            m_ui->worldJoinButton->setChecked(true);
            m_ui->serverJoinAddress->setEnabled(false);
            m_ui->worldsCb->setEnabled(true);
        } else {
            m_ui->serverJoinAddressButton->setChecked(true);
            m_ui->worldJoinButton->setChecked(false);
            m_ui->serverJoinAddress->setEnabled(true);
            m_ui->worldsCb->setEnabled(false);
        }

        m_ui->serverJoinGroupBox->setChecked(settings->get("JoinServerOnLaunch").toBool());

        m_ui->instanceAccountGroupBox->setChecked(settings->get("UseAccountForInstance").toBool());
        updateAccountsMenu(*settings);

        auto blockSignalsCheckBoxes = { m_ui->neoForge, m_ui->forge,     m_ui->fabric,       m_ui->quilt,   m_ui->liteLoader,
                                        m_ui->babric,   m_ui->btaBabric, m_ui->legacyFabric, m_ui->ornithe, m_ui->rift };
        m_ui->loaderGroup->blockSignals(true);
        for (auto c : blockSignalsCheckBoxes) {
            c->blockSignals(true);
        }

        const bool overrideLoaders = settings->get("OverrideModDownloadLoaders").toBool();
        const QStringList loaders = Json::toStringList(settings->get("ModDownloadLoaders").toString());

        m_ui->loaderGroup->setChecked(overrideLoaders);

        if (overrideLoaders) {
            m_ui->neoForge->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::NeoForge)));
            m_ui->forge->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::Forge)));
            m_ui->fabric->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::Fabric)));
            m_ui->quilt->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::Quilt)));
            m_ui->liteLoader->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::LiteLoader)));
            m_ui->babric->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::Babric)));
            m_ui->btaBabric->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::BTA)));
            m_ui->legacyFabric->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::LegacyFabric)));
            m_ui->ornithe->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::Ornithe)));
            m_ui->rift->setChecked(loaders.contains(getModLoaderAsString(ModPlatform::Rift)));
        } else {
            auto instLoaders = m_instance->getPackProfile()->getSupportedModLoaders().value_or(ModPlatform::ModLoaderTypes(0));

            m_ui->neoForge->setChecked(instLoaders & ModPlatform::NeoForge);
            m_ui->forge->setChecked(instLoaders & ModPlatform::Forge);
            m_ui->fabric->setChecked(instLoaders & ModPlatform::Fabric);
            m_ui->quilt->setChecked(instLoaders & ModPlatform::Quilt);
            m_ui->liteLoader->setChecked(instLoaders & ModPlatform::LiteLoader);
            m_ui->babric->setChecked(instLoaders & ModPlatform::Babric);
            m_ui->btaBabric->setChecked(instLoaders & ModPlatform::BTA);
            m_ui->legacyFabric->setChecked(instLoaders & ModPlatform::LegacyFabric);
            m_ui->ornithe->setChecked(instLoaders & ModPlatform::Ornithe);
            m_ui->rift->setChecked(instLoaders & ModPlatform::Rift);
        }

        m_ui->loaderGroup->blockSignals(false);
        for (auto c : blockSignalsCheckBoxes) {
            c->blockSignals(false);
        }
    }

    m_ui->legacySettingsGroupBox->setChecked(settings->get("OverrideLegacySettings").toBool());
    m_ui->onlineFixes->setChecked(settings->get("OnlineFixes").toBool());

    m_ui->globalDataPacksGroupBox->blockSignals(true);
    m_ui->dataPacksPathEdit->blockSignals(true);
    m_ui->globalDataPacksGroupBox->setChecked(settings->get("GlobalDataPacksEnabled").toBool());
    m_ui->dataPacksPathEdit->setText(settings->get("GlobalDataPacksPath").toString().trimmed());
    m_ui->globalDataPacksGroupBox->blockSignals(false);
    m_ui->dataPacksPathEdit->blockSignals(false);
}

void MinecraftSettingsWidget::saveSettings()
{
    SettingsObject* settings;

    if (m_instance != nullptr)
        settings = m_instance->settings();
    else
        settings = APPLICATION->settings();

    // Console
    bool console = m_instance == nullptr || m_ui->consoleSettingsBox->isChecked();

    if (m_instance != nullptr)
        settings->set("OverrideConsole", console);

    if (console) {
        settings->set("ShowConsole", m_ui->showConsoleCheck->isChecked());
        settings->set("AutoCloseConsole", m_ui->autoCloseConsoleCheck->isChecked());
        settings->set("ShowConsoleOnError", m_ui->showConsoleErrorCheck->isChecked());
    } else {
        settings->reset("ShowConsole");
        settings->reset("AutoCloseConsole");
        settings->reset("ShowConsoleOnError");
    }

    // Game Window
    bool window = m_instance == nullptr || m_ui->windowSizeGroupBox->isChecked();

    if (m_instance != nullptr) {
        settings->set("OverrideWindow", window);
        settings->set("OverrideMiscellaneous", window);
    }

    if (window) {
        settings->set("LaunchMaximized", m_ui->maximizedCheckBox->isChecked());
        settings->set("MinecraftWinWidth", m_ui->windowWidthSpinBox->value());
        settings->set("MinecraftWinHeight", m_ui->windowHeightSpinBox->value());
        settings->set("CloseAfterLaunch", m_ui->closeAfterLaunchCheck->isChecked());
        settings->set("QuitAfterGameStop", m_ui->quitAfterGameStopCheck->isChecked());
    } else {
        settings->reset("LaunchMaximized");
        settings->reset("MinecraftWinWidth");
        settings->reset("MinecraftWinHeight");
        settings->reset("CloseAfterLaunch");
        settings->reset("QuitAfterGameStop");
    }

    // Custom Commands
    bool custcmd = m_instance == nullptr || m_ui->customCommands->checked();

    if (m_instance != nullptr)
        settings->set("OverrideCommands", custcmd);

    if (custcmd) {
        settings->set("PreLaunchCommand", m_ui->customCommands->prelaunchCommand());
        settings->set("WrapperCommand", m_ui->customCommands->wrapperCommand());
        settings->set("PostExitCommand", m_ui->customCommands->postexitCommand());
    } else {
        settings->reset("PreLaunchCommand");
        settings->reset("WrapperCommand");
        settings->reset("PostExitCommand");
    }

    // Environment Variables
    auto env = m_instance == nullptr || m_ui->environmentVariables->override();

    if (m_instance != nullptr)
        settings->set("OverrideEnv", env);

    if (env)
        settings->set("Env", Json::fromMap(m_ui->environmentVariables->value()));
    else
        settings->reset("Env");

    // Workarounds
    bool workarounds = m_instance == nullptr || m_ui->nativeWorkaroundsGroupBox->isChecked();

    if (m_instance != nullptr)
        settings->set("OverrideNativeWorkarounds", workarounds);

    if (workarounds) {
        settings->set("UseNativeGLFW", m_ui->useNativeGLFWCheck->isChecked());
        settings->set("CustomGLFWPath", m_ui->lineEditGLFWPath->text());
        settings->set("UseNativeOpenAL", m_ui->useNativeOpenALCheck->isChecked());
        settings->set("CustomOpenALPath", m_ui->lineEditOpenALPath->text());
    } else {
        settings->reset("UseNativeGLFW");
        settings->reset("CustomGLFWPath");
        settings->reset("UseNativeOpenAL");
        settings->reset("CustomOpenALPath");
    }

    // Performance
    bool performance = m_instance == nullptr || m_ui->perfomanceGroupBox->isChecked();

    if (m_instance != nullptr)
        settings->set("OverridePerformance", performance);

    if (performance) {
        settings->set("EnableFeralGamemode", m_ui->enableFeralGamemodeCheck->isChecked());
        settings->set("EnableMangoHud", m_ui->enableMangoHud->isChecked());
        settings->set("UseDiscreteGpu", m_ui->useDiscreteGpuCheck->isChecked());
        settings->set("UseZink", m_ui->useZink->isChecked());
        settings->set("SoftwareRendering", m_ui->useSoftwareRendering->isChecked());
    } else {
        settings->reset("EnableFeralGamemode");
        settings->reset("EnableMangoHud");
        settings->reset("UseDiscreteGpu");
        settings->reset("UseZink");
        settings->reset("SoftwareRendering");
    }

    // Game time
    bool gameTime = m_instance == nullptr || m_ui->gameTimeGroupBox->isChecked();

    if (m_instance != nullptr)
        settings->set("OverrideGameTime", gameTime);

    if (gameTime) {
        settings->set("ShowGameTime", m_ui->showGameTime->isChecked());
        settings->set("RecordGameTime", m_ui->recordGameTime->isChecked());
    } else {
        settings->reset("ShowGameTime");
        settings->reset("RecordGameTime");
    }

    if (m_instance == nullptr) {
        settings->set("ShowGlobalGameTime", m_ui->showGlobalGameTime->isChecked());
        settings->set("ShowGameTimeWithoutDays", m_ui->showGameTimeWithoutDays->isChecked());
    }

    if (m_instance != nullptr) {
        // Join server on launch
        bool joinServerOnLaunch = m_ui->serverJoinGroupBox->isChecked();
        settings->set("JoinServerOnLaunch", joinServerOnLaunch);
        if (joinServerOnLaunch) {
            if (m_ui->serverJoinAddressButton->isChecked() || !m_quickPlaySingleplayer) {
                settings->set("JoinServerOnLaunchAddress", m_ui->serverJoinAddress->text());
                settings->reset("JoinWorldOnLaunch");
            } else {
                settings->set("JoinWorldOnLaunch", m_ui->worldsCb->currentText());
                settings->reset("JoinServerOnLaunchAddress");
            }
        } else {
            settings->reset("JoinServerOnLaunchAddress");
            settings->reset("JoinWorldOnLaunch");
        }

        // Use an account for this instance
        bool useAccountForInstance = m_ui->instanceAccountGroupBox->isChecked();
        settings->set("UseAccountForInstance", useAccountForInstance);
        if (useAccountForInstance) {
            int accountIndex = m_ui->instanceAccountSelector->currentIndex();

            if (accountIndex != -1) {
                const MinecraftAccountPtr account = APPLICATION->accounts()->at(accountIndex);
                if (account != nullptr)
                    settings->set("InstanceAccountId", account->profileId());
            }
        } else {
            settings->reset("InstanceAccountId");
        }
    }

    bool overrideLegacySettings = m_instance == nullptr || m_ui->legacySettingsGroupBox->isChecked();

    if (m_instance != nullptr)
        settings->set("OverrideLegacySettings", overrideLegacySettings);

    if (overrideLegacySettings) {
        settings->set("OnlineFixes", m_ui->onlineFixes->isChecked());
    } else {
        settings->reset("OnlineFixes");
    }

    if (m_javaSettings != nullptr)
        m_javaSettings->saveSettings();
}

void MinecraftSettingsWidget::openGlobalSettings()
{
    const QString id = m_ui->settingsTabs->currentWidget()->objectName();

    qDebug() << id;

    if (id == "javaPage")
        APPLICATION->ShowGlobalSettings(this, "java-settings");
    else  // TODO select tab
        APPLICATION->ShowGlobalSettings(this, "minecraft-settings");
}

void MinecraftSettingsWidget::updateAccountsMenu(SettingsObject& settings)
{
    m_ui->instanceAccountSelector->clear();
    auto accounts = APPLICATION->accounts();
    int accountIndex = accounts->findAccountByProfileId(settings.get("InstanceAccountId").toString());

    for (int i = 0; i < accounts->count(); i++) {
        MinecraftAccountPtr account = accounts->at(i);

        QIcon face = account->getFace();

        if (face.isNull())
            face = QIcon::fromTheme("noaccount");

        m_ui->instanceAccountSelector->addItem(face, account->profileName(), i);
        if (i == accountIndex)
            m_ui->instanceAccountSelector->setCurrentIndex(i);
    }
}

bool MinecraftSettingsWidget::isQuickPlaySupported()
{
    return m_instance->traits().contains("feature:is_quick_play_singleplayer");
}

void MinecraftSettingsWidget::saveSelectedLoaders()
{
    QStringList loaders;

    if (m_ui->neoForge->isChecked())
        loaders << getModLoaderAsString(ModPlatform::NeoForge);
    if (m_ui->forge->isChecked())
        loaders << getModLoaderAsString(ModPlatform::Forge);
    if (m_ui->fabric->isChecked())
        loaders << getModLoaderAsString(ModPlatform::Fabric);
    if (m_ui->quilt->isChecked())
        loaders << getModLoaderAsString(ModPlatform::Quilt);
    if (m_ui->liteLoader->isChecked())
        loaders << getModLoaderAsString(ModPlatform::LiteLoader);
    if (m_ui->babric->isChecked())
        loaders << getModLoaderAsString(ModPlatform::Babric);
    if (m_ui->btaBabric->isChecked())
        loaders << getModLoaderAsString(ModPlatform::BTA);
    if (m_ui->legacyFabric->isChecked())
        loaders << getModLoaderAsString(ModPlatform::LegacyFabric);
    if (m_ui->ornithe->isChecked())
        loaders << getModLoaderAsString(ModPlatform::Ornithe);
    if (m_ui->rift->isChecked())
        loaders << getModLoaderAsString(ModPlatform::Rift);

    m_instance->settings()->set("ModDownloadLoaders", Json::fromStringList(loaders));
}

void MinecraftSettingsWidget::saveDataPacksPath()
{
    if (QDir::separator() != '/')
        m_ui->dataPacksPathEdit->setText(m_ui->dataPacksPathEdit->text().replace(QDir::separator(), '/'));

    m_instance->settings()->set("GlobalDataPacksPath", m_ui->dataPacksPathEdit->text());
}

void MinecraftSettingsWidget::selectDataPacksFolder()
{
    QString path = QFileDialog::getExistingDirectory(this, tr("Select Global Data Packs Folder"), m_instance->gameRoot());

    if (path.isEmpty())
        return;

    // if it's inside the instance dir, set path relative to .minecraft
    // (so that if it's directly in instance dir it will still lead with .. but more than two levels up are kept absolute)

    const QUrl instanceRootUrl = QUrl::fromLocalFile(m_instance->instanceRoot());
    const QUrl pathUrl = QUrl::fromLocalFile(path);

    if (instanceRootUrl.isParentOf(pathUrl))
        path = QDir(m_instance->gameRoot()).relativeFilePath(path);

    m_ui->dataPacksPathEdit->setText(path);
    m_instance->settings()->set("GlobalDataPacksPath", path);
}

void MinecraftSettingsWidget::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
    QWidget::changeEvent(event);
}

// All colours come from the palette so the Light theme keeps working; only the "pill" scroll bar
// handle is a fixed grey, exactly like the settings sidebar.
void MinecraftSettingsWidget::applyTheme()
{
    const QPalette pal = palette();
    const QColor window = pal.color(QPalette::Window);
    const bool dark = window.lightness() < 128;
    // same derivation as the settings sidebar panel
    const QColor card = dark ? window.lighter(115) : window.darker(104);
    const QColor input = dark ? QColor(0x26, 0x26, 0x26) : pal.color(QPalette::Base);
    const QColor accent = pal.color(QPalette::Active, QPalette::Highlight);
    const QColor accentText = pal.color(QPalette::Active, QPalette::HighlightedText);
    const QColor text = pal.color(QPalette::Active, QPalette::WindowText);
    // hairline between rows: light on dark cards, dark on light cards
    const QColor divider(dark ? 255 : 0, dark ? 255 : 0, dark ? 255 : 0, dark ? 15 : 22);
    // chevrons for the rounded inputs: light ink on the dark theme, dark ink on the light theme
    const QString arrowDown = dark ? QStringLiteral(":/icons/arrows/down-light.svg") : QStringLiteral(":/icons/arrows/down-dark.svg");
    const QString arrowUp = dark ? QStringLiteral(":/icons/arrows/up-light.svg") : QStringLiteral(":/icons/arrows/up-dark.svg");
    // fixed like the settings sidebar scroll bar
    const QColor scrollHandle(0x45, 0x45, 0x45);
    const QColor scrollHandleHover(0x5a, 0x5a, 0x5a);

    const auto rgba = [](const QColor& c) {
        return QStringLiteral("rgba(%1, %2, %3, %4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
    };
    const auto tinted = [&](QColor c, qreal alpha) {
        c.setAlphaF(alpha);
        return rgba(c);
    };

    setStyleSheet(QStringLiteral(
        // rows inside a card are separated by a 1px hairline
        "QWidget[rowDivider='true'] { border-bottom: 1px solid %1; }"

        // cards: 10px radius, no border; the Fusion group box outline never shows
        "QGroupBox { background-color: %2; border: none; border-radius: 10px; margin-top: 26px; padding: 4px 14px 4px 14px; }"
        "QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 14px; top: 6px; padding: 0; color: %3;"
        " font-weight: 500; }"
        // the override checkbox of a checkable card sits next to its heading
        "QGroupBox::indicator { subcontrol-origin: margin; width: 16px; height: 16px; border-radius: 5px;"
        " border: 1px solid %4; background: %5; }"
        "QGroupBox::indicator:hover { border-color: %6; }"
        "QGroupBox::indicator:checked { border-color: %6; background: %6; }"

        // pill tab bar: a rounded strip, the active tab is a green pill with dark text
        "QTabWidget::pane { border: none; }"
        "QTabBar { background-color: %2; border-radius: 9px; padding: 3px; }"
        "QTabBar::tab { background: transparent; color: %7; border: none; border-radius: 6px;"
        " padding: 5px 14px 5px 14px; margin-left: 1px; margin-right: 1px; font-weight: 400; }"
        "QTabBar::tab:selected { background-color: %6; color: %8; font-weight: 500; }"
        "QTabBar::tab:!selected:hover { background-color: %9; }"

        // inputs: rounded, flat
        "QLineEdit { background-color: %5; border: 1px solid %18; border-radius: 8px; padding: 5px 10px;"
        " selection-background-color: %6; selection-color: %8; }"
        "QLineEdit:focus { border: 1px solid %6; }"
        "QComboBox { background-color: %5; border: 1px solid %18; border-radius: 8px; padding: 4px 10px; }"
        "QComboBox:focus { border: 1px solid %6; }"
        "QComboBox:hover { border: 1px solid %10; }"
        "QComboBox::drop-down { border: none; width: 24px; }"
        "QComboBox::down-arrow { width: 12px; height: 8px; image: url(%16); }"
        "QComboBox QAbstractItemView { background-color: %5; border: 1px solid %10; padding: 4px;"
        " selection-background-color: %6; selection-color: %8; outline: 0; }"
        "QSpinBox { background-color: %5; border: 1px solid %18; border-radius: 8px; padding: 3px 8px; }"
        "QSpinBox:focus { border: 1px solid %6; }"
        "QSpinBox::up-button { subcontrol-origin: border; subcontrol-position: top right; width: 18px; border: none;"
        " background: transparent; }"
        "QSpinBox::down-button { subcontrol-origin: border; subcontrol-position: bottom right; width: 18px; border: none;"
        " background: transparent; }"
        "QSpinBox::up-button:hover, QSpinBox::down-button:hover { background-color: %9; }"
        "QSpinBox::up-arrow { width: 12px; height: 8px; image: url(%17); }"
        "QSpinBox::down-arrow { width: 12px; height: 8px; image: url(%16); }"

        // buttons: soft, rounded
        "QPushButton { background-color: %11; border: none; border-radius: 8px; padding: 6px 14px; }"
        "QPushButton:hover { background-color: %12; }"
        "QPushButton:pressed { background-color: %13; }"

        // radio / check indicators: round, green when on
        "QRadioButton::indicator { width: 16px; height: 16px; border-radius: 8px; border: 1px solid %4; background: %5; }"
        "QRadioButton::indicator:hover { border-color: %6; }"
        "QRadioButton::indicator:checked { border-color: %6; background-color: %6; }"
        "QCheckBox::indicator { width: 16px; height: 16px; border-radius: 5px; border: 1px solid %4; background: %5; }"
        "QCheckBox::indicator:hover { border-color: %6; }"
        "QCheckBox::indicator:checked { border-color: %6; background-color: %6; }"

        // scroll areas melt into the page
        "QScrollArea { border: none; background: transparent; }"

        // scroll bars: 6px, fully round, no arrows (same as the settings sidebar)
        "QScrollBar:vertical { background: transparent; width: 6px; margin: 2px 2px 2px 0px; border: none; }"
        "QScrollBar::handle:vertical { background: %14; border-radius: 99px; min-height: 28px; }"
        "QScrollBar::handle:vertical:hover { background: %15; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; background: none; border: none; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
        "QScrollBar:horizontal { background: transparent; height: 6px; margin: 0px 2px 0px 2px; border: none; }"
        "QScrollBar::handle:horizontal { background: %14; border-radius: 99px; min-width: 28px; }"
        "QScrollBar::handle:horizontal:hover { background: %15; }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; background: none; border: none; }"
        "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }")
                      .arg(rgba(divider), rgba(card), tinted(text, dark ? 0.62 : 0.68), tinted(text, 0.28), rgba(input), rgba(accent), rgba(text), rgba(accentText),
                           tinted(text, 0.08), tinted(text, 0.15), tinted(text, 0.07), tinted(text, 0.12), tinted(text, 0.18),
                           rgba(scrollHandle), rgba(scrollHandleHover), arrowDown, arrowUp, tinted(text, 0.12)));
}

// Sets "a divider below every visible row except the last one" on each card. Rows are the toggle
// switches and the rows flagged with the "settingsRow" property; rows hidden at runtime (game time
// toggles in the global page, software rendering off Windows) keep working because the hairline is
// the border of the row itself.
void MinecraftSettingsWidget::updateRowDividers()
{
    for (QGroupBox* card : findChildren<QGroupBox*>()) {
        QLayout* layout = card->layout();
        if (!layout)
            continue;

        QWidgetList rows;
        for (int i = 0; i < layout->count(); ++i) {
            QWidget* widget = layout->itemAt(i)->widget();
            if (!widget)
                continue;
            if (qobject_cast<ToggleSwitch*>(widget) || widget->property("settingsRow").toBool()) {
                widget->setAttribute(Qt::WA_StyledBackground);  // plain QWidget rows must paint their border
                if (qobject_cast<ToggleSwitch*>(widget))
                    widget->setFixedHeight(40);  // the switch has a fixed-height size policy
                else
                    widget->setMinimumHeight(40);
                rows.append(widget);
            }
        }

        QWidgetList visible;
        for (QWidget* row : rows) {
            if (!row->isHidden())
                visible.append(row);
        }

        for (QWidget* row : rows) {
            const bool divider = visible.contains(row) && visible.last() != row;
            if (row->property("rowDivider").toBool() != divider) {
                row->setProperty("rowDivider", divider);
                row->style()->unpolish(row);
                row->style()->polish(row);
            }
        }
    }
}
