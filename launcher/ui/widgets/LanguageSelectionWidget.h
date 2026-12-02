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

#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QWidget>

class QVBoxLayout;
class QTreeView;
class QLabel;
class QLineEdit;
class QPushButton;
class QButtonGroup;
class QFrame;
class Setting;
class QCheckBox;
class DialogButton;

// How the filter chips narrow the language list down.
enum class LanguageFilter { All, Complete, NeedsWork };

// Hides rows that do not match the search field and the active filter chip. Lives between the
// TranslationsModel and the view; all indexes handed to the model are mapped back to the source.
class LanguageFilterProxyModel : public QSortFilterProxyModel {
   public:
    explicit LanguageFilterProxyModel(QObject* parent = nullptr);

    void setFilterMode(LanguageFilter mode);
    void setSearchText(const QString& text);

   protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;

   private:
    LanguageFilter m_mode = LanguageFilter::All;
    QStringList m_tokens;
};

// One language row: a radio-style circle, the language name with the muted English name below it,
// a 90x4 rounded progress bar and the percentage on the right. All colours come from the palette.
class LanguageItemDelegate : public QStyledItemDelegate {
   public:
    explicit LanguageItemDelegate(QObject* parent = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
};

class LanguageSelectionWidget : public QWidget {
    Q_OBJECT
   public:
    explicit LanguageSelectionWidget(QWidget* parent = 0);
    virtual ~LanguageSelectionWidget() {};

    QString getSelectedLanguageKey() const;
    void retranslate();

   protected slots:
    void languageRowChanged(const QModelIndex& current, const QModelIndex& previous);
    void languageSettingChanged(const Setting&, const QVariant&);

   protected:
    void changeEvent(QEvent* event) override;

   private:
    // Shows "still downloading" feedback while only the built-in language is available (first run).
    void updateLoadingHint();
    // Tells the user the language was picked from their region and that they can change it.
    void updateAutoDetectHint();
    // Visuals only: palette-derived stylesheets (search field, chips, rows, scroll bar).
    void applyTheme();
    // Drops the search text and the chip so the selected language is visible again.
    void resetFilters();

    QVBoxLayout* verticalLayout = nullptr;
    QLineEdit* searchEdit = nullptr;
    QButtonGroup* chipGroup = nullptr;
    QPushButton* chipAll = nullptr;
    QPushButton* chipComplete = nullptr;
    QPushButton* chipNeedsWork = nullptr;
    QTreeView* languageView = nullptr;
    LanguageFilterProxyModel* languageProxy = nullptr;
    QLabel* helpUsLabel = nullptr;
    DialogButton* translateButton = nullptr;
    QFrame* helpCard = nullptr;
    QLabel* loadingLabel = nullptr;
    QLabel* autoDetectLabel = nullptr;
    QCheckBox* formatCheckbox = nullptr;
};
