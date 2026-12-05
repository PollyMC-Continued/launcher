// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QAbstractItemView>
#include <QColor>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QObject>
#include <QPalette>
#include <QPoint>
#include <QScreen>
#include <QString>
#include <QTimer>
#include <QWidget>

// The card look shared by every settings page (global settings dialog and the instance settings): group boxes are
// flat rounded cards without Fusion's near-black outline, scroll areas and item views have no frame, inputs are
// rounded, tabs are pills, scroll bars are round. All colours come from the palette, so the Light theme works.
inline QString settingsPageStyleSheet(const QPalette& pal)
{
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
    const QString arrowDown = dark ? QStringLiteral(":/icons/arrows/down-light.png") : QStringLiteral(":/icons/arrows/down-dark.png");
    const QString arrowUp = dark ? QStringLiteral(":/icons/arrows/up-light.png") : QStringLiteral(":/icons/arrows/up-dark.png");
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

    return QStringLiteral(
        // rows inside a card are separated by a 1px hairline
        "QWidget[rowDivider='true'] { border-bottom: 1px solid %1; }"

        // cards: 10px radius, no border; the Fusion group box outline never shows. A card that is
        // disabled as a whole (e.g. the proxy address while "None" is selected) dims instead of
        // staying at full colour: its background becomes half-transparent over the page, its
        // heading fades, and the widgets inside grey out through the palette's disabled colours.
        "QGroupBox { background-color: %2; border: none; border-radius: 10px; margin-top: 26px; padding: 4px 14px 4px 14px; }"
        "QGroupBox:disabled { background-color: %19; }"
        "QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 14px; top: 6px; padding: 0; color: %3;"
        " font-weight: 500; }"
        "QGroupBox::title:disabled { color: %20; }"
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
        // "combobox-popup: 0" = a plain list under the box, painted by these rules. Without it Fusion shows the
        // popup as a menu (black text, focus frame, items drawn over the box) and ignores everything below.
        "QComboBox { background-color: %5; border: 1px solid %18; border-radius: 8px; padding: 4px 10px; combobox-popup: 0; }"
        "QComboBox:focus { border: 1px solid %6; }"
        "QComboBox:hover { border: 1px solid %10; }"
        "QComboBox::drop-down { border: none; width: 24px; }"
        "QComboBox::down-arrow { width: 12px; height: 8px; image: url(%16); }"
        "QComboBox QAbstractItemView { background-color: %5; color: %7; border: 1px solid %10; border-radius: 10px;"
        " padding: 8px 4px 4px 4px; selection-background-color: %6; selection-color: %8; outline: 0; }"
        "QComboBox QAbstractItemView::item { min-height: 26px; padding: 2px 8px; border: none; border-radius: 6px; }"
        "QComboBox QAbstractItemView::item:selected { background-color: %6; color: %8; }"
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

        // tool buttons bound to a QAction (the accounts page's action bar): a soft filled button by default,
        // a filled green pill when the dynamic property "settingsPrimary" is set on the button
        "QToolButton { background-color: %11; border: none; border-radius: 8px; padding: 7px 16px; color: %7; }"
        "QToolButton:hover { background-color: %12; }"
        "QToolButton:pressed { background-color: %13; }"
        "QToolButton:disabled { color: %21; }"
        "QToolButton[settingsPrimary='true'] { background-color: %6; color: %8; font-weight: 600; }"
        "QToolButton[settingsPrimary='true']:hover { background-color: %22; }"
        "QToolButton[settingsPrimary='true']:pressed { background-color: %23; }"
        "QToolButton[settingsPrimary='true']:disabled { background-color: %24; color: %25; }"

        // the accounts list: a rounded well in the input colour, roomy rows, a quiet header with a hairline under it
        "QTreeView#listView { background-color: %5; border: none; border-radius: 8px; outline: 0; alternate-background-color: transparent; }"
        "QTreeView#listView::item { padding: 7px 6px; border: none; }"
        "QTreeView#listView::item:hover:!selected { background-color: %11; }"
        "QTreeView#listView::item:selected { background-color: %6; color: %8; }"
        "QTreeView#listView QHeaderView::section { background-color: transparent; border: none; border-bottom: 1px solid %1;"
        " padding: 8px 10px; color: %3; font-weight: 500; }"
        "QTreeView#listView QHeaderView { background-color: transparent; }"

        // radio / check indicators: round, green when on
        "QRadioButton::indicator { width: 16px; height: 16px; border-radius: 8px; border: 1px solid %4; background: %5; }"
        "QRadioButton::indicator:hover { border-color: %6; }"
        "QRadioButton::indicator:checked { border-color: %6; background-color: %6; }"
        "QCheckBox::indicator { width: 16px; height: 16px; border-radius: 5px; border: 1px solid %4; background: %5; }"
        "QCheckBox::indicator:hover { border-color: %6; }"
        "QCheckBox::indicator:checked { border-color: %6; background-color: %6; }"

        // scroll areas melt into the page
        "QScrollArea { border: none; background: transparent; }"
        "QAbstractItemView { border: none; }"
        "QFrame[frameShape=\"1\"], QFrame[frameShape=\"2\"], QFrame[frameShape=\"6\"] { border: none; }"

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
             tinted(text, 0.08), tinted(text, 0.15), tinted(text, 0.07), tinted(text, 0.12), tinted(text, 0.18), rgba(scrollHandle),
             rgba(scrollHandleHover), arrowDown, arrowUp, tinted(text, 0.12),
             // 19: a disabled card shows half of its colour over the page background; 20: its heading fades
             tinted(card, 0.5), tinted(text, 0.38),
             // 21: ghost tool button text when its action is disabled
             tinted(text, 0.35),
             // 22-25: the filled green pill of a "settingsPrimary" tool button
             rgba(accent.lighter(112)), rgba(accent.darker(115)), tinted(accent, 0.35), tinted(accentText, 0.55));
}

// The popup of a QComboBox is a separate top-level window that QComboBox positions itself on every show; QSS
// cannot move it, and padding on the QAbstractItemView only insets the list inside the popup. This filter places the
// window at an absolute spot: exactly `gap` below the box, or exactly `gap` above it if there is no room below (or Qt
// already flipped it). It is absolute rather than "Qt's position + gap" on purpose: Qt, the style or the window
// system can still shift the popup after it is shown, which used to leave only part of the gap. So the position is
// applied on Show, once more right after the event loop settles, and again whenever something moves the popup.
class ComboPopupInsetFilter final : public QObject
{
public:
    ComboPopupInsetFilter(QComboBox* combo, int gap)
        : QObject(combo), m_combo(combo), m_gap(gap) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        auto* popup = qobject_cast<QWidget*>(watched);
        if (popup) {
            if (event->type() == QEvent::Show) {
                place(popup);
                // Qt may still reposition the popup once it is visible; settle it after that
                QTimer::singleShot(0, popup, [this, popup] { place(popup); });
            } else if (event->type() == QEvent::Move && popup->isVisible()) {
                place(popup);
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void place(QWidget* popup)
    {
        if (m_placing || !popup->isVisible())
            return;
        m_placing = true;

        const QPoint boxTop = m_combo->mapToGlobal(QPoint(0, 0));
        const int boxBottom = boxTop.y() + m_combo->height();
        const int height = popup->height();

        // did Qt put the popup above the box? (its centre is above the box centre)
        bool above = popup->y() + height / 2 < boxTop.y() + m_combo->height() / 2;

        // no room below with the gap included: flip above, as Qt does when it runs out of screen
        if (!above) {
            if (const QScreen* screen = m_combo->screen()) {
                if (boxBottom + m_gap + height > screen->availableGeometry().bottom() + 1)
                    above = true;
            }
        }

        const int y = above ? boxTop.y() - m_gap - height : boxBottom + m_gap;
        if (popup->y() != y)
            popup->move(popup->x(), y);

        m_placing = false;
    }

    QComboBox* m_combo;
    int m_gap;
    bool m_placing = false;
};

// The popup of a QComboBox is a separate top-level frame with its own bevel. Flatten it, so the list in it is the
// only thing that is drawn (one border, the item highlight inside it). Safe to call again after a theme change.
inline void polishComboPopups(QWidget* root)
{
    const auto combos = root->findChildren<QComboBox*>();
    for (auto* combo : combos) {
        if (auto* popup = qobject_cast<QFrame*>(combo->view()->window())) {
            popup->setFrameShape(QFrame::NoFrame);
            // The popup is its own top-level window, so the list's border-radius only shows if the window itself is
            // transparent around it; otherwise square window corners poke out behind the rounded list.
            popup->setWindowFlag(Qt::FramelessWindowHint, true);
            popup->setWindowFlag(Qt::NoDropShadowWindowHint, true);
            popup->setAttribute(Qt::WA_TranslucentBackground, true);
            popup->setObjectName(QStringLiteral("comboPopupFrame"));
            popup->setStyleSheet(QStringLiteral("QFrame#comboPopupFrame { background: transparent; border: none; }"));

            // 10px gap between the combo box and its dropdown; the property guard stops a second polishComboPopups()
            // pass after a theme change stacking another filter on the same popup.
            if (!popup->property("comboPopupInset").toBool()) {
                popup->installEventFilter(new ComboPopupInsetFilter(combo, 10));
                popup->setProperty("comboPopupInset", true);
            }
        }
        combo->setMaxVisibleItems(12);
    }
}
