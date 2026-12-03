// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QBoxLayout>
#include <QGroupBox>
#include <QLayout>
#include <QMargins>
#include <QPalette>
#include <QScrollArea>
#include <QStyle>
#include <QWidget>

#include "ui/widgets/ToggleSwitch.h"

// The row look shared by the global settings pages: a row is a toggle switch, or a widget flagged
// with the dynamic property "settingsRow" in the page's .ui file (a row holds the label and its
// muted description on the left and the control on the right). Rows are at least 44px tall, have
// 8px of breathing room above and below their content and are separated by a 1px hairline - the
// border of the row itself, so rows hidden at runtime keep working. The visible rows of a card
// each get the hairline except the last one. Same rules as
// MinecraftSettingsWidget::updateRowDividers(), shared by the pages of the settings dialog; call
// it again if rows are hidden or shown at runtime (everything here is idempotent).
namespace SettingRowsDetail {

constexpr int RowMinHeight = 44;
constexpr int RowPadding = 8;
constexpr int PageSideMargin = 12;
constexpr int PageVerticalMargin = 8;

// Layout of a page's outermost content: the scroll area's contents when the page scrolls, else
// the page itself. Pages differ in the margin their .ui file gave them (0, 9, ...), which made the
// cards sit at a different x on every page; raise them all to at least the same minimum.
inline void normalizePageMargins(QWidget* page)
{
    QLayout* layout = page->layout();
    if (auto* scroll = page->findChild<QScrollArea*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (scroll->widget() && scroll->widget()->layout())
            layout = scroll->widget()->layout();
    }
    if (!layout)
        return;
    const QMargins m = layout->contentsMargins();
    layout->setContentsMargins(qMax(m.left(), PageSideMargin), qMax(m.top(), PageVerticalMargin), qMax(m.right(), PageSideMargin),
                               qMax(m.bottom(), PageVerticalMargin));
}

// Links (the "MCEdit Website" labels, the documentation link) use the palette's Link role, which
// is a hard blue that is unreadable on the dark card. Use the accent colour instead.
inline void applyLinkColor(QWidget* page)
{
    QPalette pal = page->palette();
    const QColor accent = pal.color(QPalette::Highlight);
    pal.setColor(QPalette::Link, accent);
    pal.setColor(QPalette::LinkVisited, accent);
    page->setPalette(pal);
}

// Space above and below the content of a row, and a tight gap between a label and its description.
inline void padRow(QWidget* row)
{
    QLayout* layout = row->layout();
    if (!layout)
        return;
    const QMargins m = layout->contentsMargins();
    layout->setContentsMargins(m.left(), qMax(m.top(), RowPadding), m.right(), qMax(m.bottom(), RowPadding));

    auto* box = qobject_cast<QBoxLayout*>(layout);
    if (!box)
        return;
    if (box->direction() == QBoxLayout::TopToBottom || box->direction() == QBoxLayout::BottomToTop) {
        if (box->spacing() < 2)
            box->setSpacing(2);
        return;
    }

    // [labels][spacer][control]: the label column only got its size hint, so long descriptions
    // wrapped into a narrow column. Give it the space the spacer would otherwise take.
    bool hasSpacer = false;
    for (int i = 0; i < box->count(); ++i)
        hasSpacer = hasSpacer || box->itemAt(i)->spacerItem();
    if (hasSpacer && box->count() > 0 && box->itemAt(0)->layout())
        box->setStretch(0, 1);
}

}  // namespace SettingRowsDetail

inline void styleSettingRows(QWidget* page)
{
    using namespace SettingRowsDetail;

    normalizePageMargins(page);
    applyLinkColor(page);

    for (QGroupBox* card : page->findChildren<QGroupBox*>()) {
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
                if (qobject_cast<ToggleSwitch*>(widget)) {
                    widget->setFixedHeight(RowMinHeight);  // the switch has a fixed-height size policy
                } else {
                    widget->setMinimumHeight(RowMinHeight);
                    padRow(widget);
                }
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
