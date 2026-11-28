/* Copyright 2026 PollyMC-Continued Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "ModpackFilterBar.h"

#include <QVBoxLayout>

#include <functional>

#include "ui/widgets/FlowLayout.h"
#include "ui/widgets/ModFilterWidget.h"
#include "ui/widgets/PillButton.h"

namespace {
// readable loader names for the chips ("fabric" -> "Fabric"), the same wording as
// the loader checkboxes in the full filter widget
QString loaderDisplayName(ModPlatform::ModLoaderType loader)
{
    switch (loader) {
        case ModPlatform::ModLoaderType::NeoForge:
            return ModpackFilterBar::tr("NeoForge");
        case ModPlatform::ModLoaderType::Forge:
            return ModpackFilterBar::tr("Forge");
        case ModPlatform::ModLoaderType::Cauldron:
            return ModpackFilterBar::tr("Cauldron");
        case ModPlatform::ModLoaderType::LiteLoader:
            return ModpackFilterBar::tr("LiteLoader");
        case ModPlatform::ModLoaderType::Fabric:
            return ModpackFilterBar::tr("Fabric");
        case ModPlatform::ModLoaderType::Quilt:
            return ModpackFilterBar::tr("Quilt");
        case ModPlatform::ModLoaderType::DataPack:
            return ModpackFilterBar::tr("Data Pack");
        case ModPlatform::ModLoaderType::Babric:
            return ModpackFilterBar::tr("Babric");
        case ModPlatform::ModLoaderType::BTA:
            return ModpackFilterBar::tr("BTA Babric");
        case ModPlatform::ModLoaderType::LegacyFabric:
            return ModpackFilterBar::tr("Legacy Fabric");
        case ModPlatform::ModLoaderType::Ornithe:
            return ModpackFilterBar::tr("Ornithe");
        case ModPlatform::ModLoaderType::Rift:
            return ModpackFilterBar::tr("Rift");
    }
    return {};
}

// "technology" -> "Technology", the same wording as the category checkboxes
QString categoryDisplayName(const ModPlatform::Category& category)
{
    QString name = category.name;
    name.replace("-", " ");
    if (!name.isEmpty())
        name[0] = name[0].toUpper();
    return name;
}
}  // namespace

ModpackFilterBar::ModpackFilterBar(ModFilterWidget* filterWidget, QWidget* parent) : QWidget(parent), m_filterWidget(filterWidget)
{
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    m_moreButton = new PillButton(tr("+ Filters"), this);
    m_moreButton->setChipStyle(true);
    connect(m_moreButton, &PillButton::clicked, this, &ModpackFilterBar::showMoreFilters);

    auto* layout = new FlowLayout(this, 0, 6, 4);
    layout->addWidget(m_moreButton);

    // the full filter widget lives in a popup below "+ Filters" - it holds every
    // filter (versions, categories, open source, side, all loaders)
    m_popup = new QWidget(this, Qt::Popup);
    auto* popupLayout = new QVBoxLayout(m_popup);
    popupLayout->setContentsMargins(8, 8, 8, 8);
    m_filterWidget->setParent(m_popup);
    m_filterWidget->show();
    popupLayout->addWidget(m_filterWidget);
    m_popup->setMinimumWidth(420);

    // chips mirror the filter; the popup (and the chips) can change it
    connect(m_filterWidget, &ModFilterWidget::filterChanged, this, &ModpackFilterBar::rebuildChips);
    rebuildChips();
}

void ModpackFilterBar::rebuildChips()
{
    // the chip that was clicked is deleted while its own signal is still being
    // delivered, so detach + hide first and deleteLater
    for (PillButton* chip : m_chips) {
        chip->hide();
        chip->setParent(nullptr);
        chip->deleteLater();
    }
    m_chips.clear();

    const auto& filter = m_filterWidget->currentFilter();
    const auto addChip = [this](const QString& label, const std::function<void()>& remove) {
        auto* chip = new PillButton(this);
        chip->setChipStyle(true);
        chip->setCheckable(true);
        chip->setChecked(true);  // active filters render in the accent colour
        chip->setText(label);
        chip->setToolTip(tr("Remove this filter"));
        m_chips.append(chip);
        connect(chip, &PillButton::toggled, this, [remove](bool checked) {
            if (!checked)
                remove();
        });
    };

    // Minecraft versions
    QStringList versions;
    for (const auto& version : filter.versions)
        versions << version.toString();
    for (const QString& version : versions)
        addChip(version, [this, version, versions] {
            QStringList keep = versions;
            keep.removeAll(version);
            m_filterWidget->setVersionsChecked(keep);
        });

    // mod loaders
    const auto loaders = ModPlatform::modLoaderTypesToList(filter.loaders);
    for (const auto loader : loaders)
        addChip(loaderDisplayName(loader), [this, loader] { m_filterWidget->setLoaderChecked(loader, false); });

    // categories
    for (const auto& id : filter.categoryIds) {
        for (const auto& category : m_filterWidget->categories()) {
            if (category.id == id) {
                addChip(categoryDisplayName(category), [this, id] { m_filterWidget->setCategoryChecked(id, false); });
                break;
            }
        }
    }

    // open source
    if (filter.openSource)
        addChip(tr("Open source"), [this] { m_filterWidget->setOpenSourceChecked(false); });

    // the active chips come first, "+ Filters" always last
    auto* layout = static_cast<FlowLayout*>(this->layout());
    layout->removeWidget(m_moreButton);
    for (PillButton* chip : m_chips)
        layout->addWidget(chip);
    layout->addWidget(m_moreButton);
}

void ModpackFilterBar::showMoreFilters()
{
    m_popup->move(m_moreButton->mapToGlobal(QPoint(0, m_moreButton->height() + 2)));
    m_popup->show();
    m_popup->activateWindow();
}
