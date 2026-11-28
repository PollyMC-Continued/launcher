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

#include <QIcon>
#include <QPainter>
#include <QPalette>
#include <QString>
#include <QWidget>

/**
 * The 48px pack tile of the details pane header: the pack's logo when it is available,
 * or a coloured tile with the pack's initial while there is no image. The fallback
 * colour is deterministic per pack name, so a pack keeps its colour, and it only comes
 * from palette roles, so every theme matches. ModpackItemDelegate uses the same helper
 * for the list rows, so the row tile and the details tile never disagree.
 */
class ModpackTile : public QWidget {
   public:
    explicit ModpackTile(QWidget* parent = nullptr) : QWidget(parent)
    {
        setFixedSize(TileSize, TileSize);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    /** Sets the pack shown by the tile. A null icon shows the coloured initial fallback. */
    void setPack(const QString& name, const QIcon& icon = {})
    {
        m_name = name;
        m_icon = icon;
        update();
    }

    /** The deterministic palette colour for a pack without an image. */
    static QColor fallbackColor(const QString& name, const QPalette& pal)
    {
        static const QPalette::ColorRole tileRoles[] = { QPalette::Highlight, QPalette::Link, QPalette::LinkVisited, QPalette::Mid };
        QColor tile = pal.color(tileRoles[qHash(name) % (sizeof(tileRoles) / sizeof(tileRoles[0]))]);
        tile.setAlpha(70);
        return tile;
    }

   protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const QRectF tile = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QColor border = palette().color(QPalette::Text);
        border.setAlpha(60);

        if (m_icon.isNull()) {
            // no image yet (or none at all): coloured tile with the pack's initial
            painter.setPen(QPen(border, 1));
            painter.setBrush(fallbackColor(m_name, palette()));
            painter.drawRoundedRect(tile, Radius, Radius);
            if (!m_name.isEmpty()) {
                painter.setPen(palette().color(QPalette::WindowText));
                painter.drawText(rect(), Qt::AlignCenter, m_name.left(1).toUpper());
            }
            return;
        }

        // the pack logo, once it arrives
        painter.setPen(QPen(border, 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(tile, Radius, Radius);
        m_icon.paint(&painter, rect().adjusted(4, 4, -4, -4), Qt::AlignCenter, QIcon::Normal, QIcon::Off);
    }

   private:
    static constexpr int TileSize = 48;
    static constexpr qreal Radius = 8;

    QString m_name;
    QIcon m_icon;
};
