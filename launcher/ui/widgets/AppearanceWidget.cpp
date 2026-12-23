// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (C) 2025 TheKodeToad <TheKodeToad@proton.me>
 *  Copyright (C) 2022 Tayou <git@tayou.org>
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

#include "AppearanceWidget.h"
#include "ui_AppearanceWidget.h"

#include <DesktopServices.h>
#include "BuildConfig.h"
#include "ui/dialogs/CreateThemeDialog.h"
#include "ui/pages/global/SettingDescription.h"
#include "ui/pages/global/SettingRows.h"
#include "ui/themes/ITheme.h"
#include "ui/themes/SystemTheme.h"
#include "ui/themes/ThemeManager.h"

#include <Application.h>
#include "settings/SettingsObject.h"

AppearanceWidget::AppearanceWidget(bool themesOnly, QWidget* parent)
    : QWidget(parent), m_ui(new Ui::AppearanceWidget), m_themesOnly(themesOnly)
{
    m_ui->setupUi(this);

    styleSettingDescriptions(this);
    styleSettingRows(this);

    // No frame around the sections: it sat right against the text. The titles alone separate them.
    for (auto* box : { m_ui->themingBox, m_ui->settingsBox, m_ui->previewBox })
        box->setStyleSheet("QGroupBox { border: none; margin-top: 1.6em; padding: 0; } QGroupBox::title { subcontrol-origin: margin; left: 0; padding: 0; }");

    // Line the three drop-downs up: same width, and the row without a folder button leaves room for one.
    for (auto* combo : { m_ui->appearanceModeComboBox, m_ui->widgetStyleComboBox, m_ui->iconsComboBox })
        combo->setMinimumWidth(200);
    auto* modeRow = m_ui->appearanceModeRow->layout();
    QMargins margins = modeRow->contentsMargins();
    margins.setRight(m_ui->widgetStyleFolder->sizeHint().width() + modeRow->spacing());
    modeRow->setContentsMargins(margins);

    m_defaultFormat = QTextCharFormat(m_ui->consolePreview->currentCharFormat());

    if (themesOnly) {
        m_ui->settingsBox->hide();
        loadSettings();
        loadThemeSettings();
        updateConsolePreview();
    } else {
        loadSettings();
        loadThemeSettings();

        updateConsolePreview();
    }

    connect(m_ui->fontSizeBox, &QSpinBox::valueChanged, this, &AppearanceWidget::updateConsolePreview);
    connect(m_ui->consoleFont, &QFontComboBox::currentFontChanged, this, &AppearanceWidget::updateConsolePreview);

    connect(m_ui->iconsComboBox, &QComboBox::currentIndexChanged, this, &AppearanceWidget::applyIconTheme);
    connect(m_ui->widgetStyleComboBox, &QComboBox::currentIndexChanged, this, &AppearanceWidget::applyWidgetTheme);
    connect(m_ui->appearanceModeComboBox, &QComboBox::currentIndexChanged, this, &AppearanceWidget::applyAppearanceMode);

    connect(m_ui->iconsFolder, &QPushButton::clicked, this,
            [] { DesktopServices::openPath(APPLICATION->themeManager()->getIconThemesFolder().path()); });
    connect(m_ui->widgetStyleFolder, &QPushButton::clicked, this,
            [] { DesktopServices::openPath(APPLICATION->themeManager()->getApplicationThemesFolder().path()); });
    connect(m_ui->reloadThemesButton, &QPushButton::pressed, this, &AppearanceWidget::loadThemeSettings);
    connect(m_ui->createThemeButton, &QPushButton::clicked, this, [this] {
        if (!CreateThemeDialog::createAndApply(this).isEmpty())
            loadThemeSettings();
    });
}

AppearanceWidget::~AppearanceWidget()
{
    delete m_ui;
}

void AppearanceWidget::applySettings()
{
    SettingsObject* settings = APPLICATION->settings();
    QString consoleFontFamily = m_ui->consoleFont->currentFont().family();
    settings->set("ConsoleFont", consoleFontFamily);
    settings->set("ConsoleFontSize", m_ui->fontSizeBox->value());
    settings->set("LauncherFont", m_ui->launcherFont->currentFont().family());
    settings->set("LauncherFontSize", m_ui->launcherFontSize->value());
    APPLICATION->applyLauncherFont();
}

void AppearanceWidget::loadSettings()
{
    SettingsObject* settings = APPLICATION->settings();
    QString fontFamily = settings->get("ConsoleFont").toString();
    QFont consoleFont(fontFamily);
    m_ui->consoleFont->setCurrentFont(consoleFont);

    bool conversionOk = true;
    int fontSize = settings->get("ConsoleFontSize").toInt(&conversionOk);
    if (!conversionOk) {
        fontSize = 11;
    }
    m_ui->fontSizeBox->setValue(fontSize);

    m_ui->launcherFont->setCurrentFont(QFont(settings->get("LauncherFont").toString()));

    conversionOk = true;
    int launcherFontSize = settings->get("LauncherFontSize").toInt(&conversionOk);
    if (!conversionOk || launcherFontSize < m_ui->launcherFontSize->minimum()) {
        launcherFontSize = QApplication::font().pointSize();
    }
    m_ui->launcherFontSize->setValue(launcherFontSize);
}

void AppearanceWidget::retranslateUi()
{
    m_ui->retranslateUi(this);
    updateAppearanceModeState();
}

void AppearanceWidget::applyIconTheme(int index)
{
    auto settings = APPLICATION->settings();
    auto originalIconTheme = settings->get("IconTheme").toString();
    auto newIconTheme = m_ui->iconsComboBox->itemData(index).toString();
    if (originalIconTheme != newIconTheme) {
        settings->set("IconTheme", newIconTheme);
        APPLICATION->themeManager()->applyCurrentlySelectedThemeLater();
    }
}

void AppearanceWidget::applyWidgetTheme(int index)
{
    updateAppearanceModeState();
    auto settings = APPLICATION->settings();
    auto originalAppTheme = settings->get("ApplicationTheme").toString();
    auto newAppTheme = m_ui->widgetStyleComboBox->itemData(index).toString();
    if (originalAppTheme != newAppTheme) {
        settings->set("ApplicationTheme", newAppTheme);
        APPLICATION->themeManager()->applyCurrentlySelectedThemeLater();
    }

    updateConsolePreview();
}

void AppearanceWidget::applyAppearanceMode(int index)
{
    const QString mode = m_ui->appearanceModeComboBox->itemData(index).toString();
    if (mode.isEmpty())
        return;
    APPLICATION->themeManager()->applyAppearanceMode(mode);
    updateConsolePreview();
}

void AppearanceWidget::updateAppearanceModeState()
{
    // Native styles follow the OS; the dropdown stays visible but
    // disabled so the saved value survives a round-trip back to a
    // non-native theme.
    const bool native = SystemTheme::isNativeStyle(m_ui->widgetStyleComboBox->currentData().toString());
    m_ui->appearanceModeComboBox->setEnabled(!native);
    m_ui->appearanceModeDescription->setText(native ? tr("Set by your system for this theme.")
                                                    : tr("Light, dark, or whatever the operating system uses."));
}

void AppearanceWidget::loadThemeSettings()
{
    APPLICATION->themeManager()->refresh();

    m_ui->iconsComboBox->blockSignals(true);
    m_ui->widgetStyleComboBox->blockSignals(true);
    m_ui->appearanceModeComboBox->blockSignals(true);

    m_ui->iconsComboBox->clear();
    m_ui->widgetStyleComboBox->clear();

    SettingsObject* settings = APPLICATION->settings();

    const QString currentIconTheme = settings->get("IconTheme").toString();
    const auto iconThemes = APPLICATION->themeManager()->getValidIconThemes();

    for (int i = 0; i < iconThemes.count(); ++i) {
        const IconTheme* theme = iconThemes[i];

        QIcon iconForComboBox = QIcon(theme->path() + "/scalable/settings");
        m_ui->iconsComboBox->addItem(iconForComboBox, theme->name(), theme->id());

        if (currentIconTheme == theme->id())
            m_ui->iconsComboBox->setCurrentIndex(i);
    }

    const QString currentTheme = settings->get("ApplicationTheme").toString();
    auto themes = APPLICATION->themeManager()->getValidApplicationThemes();
    for (int i = 0; i < themes.count(); ++i) {
        ITheme* theme = themes[i];

        m_ui->widgetStyleComboBox->addItem(theme->name(), theme->id());

        if (!theme->tooltip().isEmpty())
            m_ui->widgetStyleComboBox->setItemData(i, theme->tooltip(), Qt::ToolTipRole);

        if (currentTheme == theme->id())
            m_ui->widgetStyleComboBox->setCurrentIndex(i);
    }

    const QString appearanceMode = settings->get("AppearanceMode").toString();
    m_ui->appearanceModeComboBox->clear();
    m_ui->appearanceModeComboBox->addItem(tr("Light"), "Light");
    m_ui->appearanceModeComboBox->addItem(tr("Dark"), "Dark");
    m_ui->appearanceModeComboBox->addItem(tr("System"), "System");
    const int modeIndex = m_ui->appearanceModeComboBox->findData(appearanceMode);
    m_ui->appearanceModeComboBox->setCurrentIndex(modeIndex >= 0 ? modeIndex : 0);  // default Light

    m_ui->iconsComboBox->blockSignals(false);
    m_ui->widgetStyleComboBox->blockSignals(false);
    m_ui->appearanceModeComboBox->blockSignals(false);
    updateAppearanceModeState();
}

void AppearanceWidget::updateConsolePreview()
{
    const LogColors& colors = APPLICATION->themeManager()->getLogColors();

    int fontSize = m_ui->fontSizeBox->value();
    QString fontFamily = m_ui->consoleFont->currentFont().family();
    m_ui->consolePreview->clear();
    m_defaultFormat.setFont(QFont(fontFamily, fontSize));

    auto print = [this, colors](const QString& message, MessageLevel level) {
        QTextCharFormat format(m_defaultFormat);

        QColor bg = colors.background.value(level);
        QColor fg = colors.foreground.value(level);

        if (bg.isValid())
            format.setBackground(bg);

        if (fg.isValid())
            format.setForeground(fg);

        // append a paragraph/line
        auto workCursor = m_ui->consolePreview->textCursor();
        workCursor.movePosition(QTextCursor::End);
        workCursor.insertText(message, format);
        workCursor.insertBlock();
    };

    print(QString("%1 version: %2\n").arg(BuildConfig.LAUNCHER_DISPLAYNAME, BuildConfig.printableVersionString()), MessageLevel::Launcher);

    QDate today = QDate::currentDate();

if (today.month() == 10 && today.day() == 31)
        print(tr("[ERROR] OOoooOOOoooo! A spooky error!"), MessageLevel::Error);
    else
        print(tr("[ERROR] A spooky error!"), MessageLevel::Error);

    print(tr("[INFO] A harmless message..."), MessageLevel::Info);
    print(tr("[WARN] A not so spooky warning."), MessageLevel::Warning);
    print(tr("[DEBUG] A secret debugging message..."), MessageLevel::Debug);
    print(tr("[FATAL] A terrifying fatal error!"), MessageLevel::Fatal);
}
