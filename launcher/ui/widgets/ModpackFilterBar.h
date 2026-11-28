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

#pragma once

#include <QWidget>

#include "modplatform/ModIndex.h"

class ModFilterWidget;
class PillButton;

/**
 * Filter chip row for the modpack browse pages. It shows a compact chip for every
 * ACTIVE filter (Minecraft version, loader, category, open source) - nothing else,
 * so the loaders are not permanently listed - plus a "+ Filters" chip that opens the
 * full ModFilterWidget (versions, categories, loaders, open source, ...) in a popup.
 * Clicking an active chip removes that filter again. All chip changes are written
 * through to the ModFilterWidget, which emits filterChanged exactly as before, so
 * pages keep their existing search flow.
 */
class ModpackFilterBar : public QWidget {
    Q_OBJECT
   public:
    /**
     * @param filterWidget the page's ModFilterWidget; it is reparented into the popup opened
     *        by "+ Filters". The page keeps ownership.
     */
    ModpackFilterBar(ModFilterWidget* filterWidget, QWidget* parent = nullptr);

   private:
    void rebuildChips();
    void showMoreFilters();

    ModFilterWidget* m_filterWidget = nullptr;
    PillButton* m_moreButton = nullptr;
    QList<PillButton*> m_chips;
    QWidget* m_popup = nullptr;
};
