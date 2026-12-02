// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (c) 2022 Jamie Mansfield <jmansfield@cadixdev.org>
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

#pragma once

#include <QEvent>
#include <QWidget>
#include <QComboBox>
#include "JavaSettingsWidget.h"
#include "minecraft/MinecraftInstance.h"

namespace Ui {
class MinecraftSettingsWidget;
}

class MinecraftSettingsWidget : public QWidget {
   public:
    MinecraftSettingsWidget(MinecraftInstance* instance, QWidget* parent = nullptr);
    ~MinecraftSettingsWidget() override;

    void loadSettings();
    void saveSettings();

   private:
    void openGlobalSettings();
    void updateAccountsMenu(SettingsObject& settings);
    bool isQuickPlaySupported();
    // Visuals only: palette-derived stylesheets (cards, pill tabs, rounded controls, scroll bars).
    void applyTheme();
    // Puts the 1px hairline between the visible rows of every card.
    void updateRowDividers();
   private slots:
    void saveSelectedLoaders();
    void saveDataPacksPath();
    void selectDataPacksFolder();

   protected:
    void changeEvent(QEvent* event) override;
    MinecraftInstance* m_instance;

   public:
    Ui::MinecraftSettingsWidget* m_ui;
    JavaSettingsWidget* m_javaSettings = nullptr;
    QComboBox* m_resolutionPresets = nullptr;
    bool m_quickPlaySingleplayer = false;
};
