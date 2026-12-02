#include "LanguageSelectionWidget.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDesktopServices>
#include <QEvent>
#include <QFrame>
#include <QHeaderView>
#include <QLineEdit>
#include <QLocale>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>
#include "Application.h"
#include "settings/SettingsObject.h"
#include "BuildConfig.h"
#include "settings/Setting.h"
#include "translations/TranslationsModel.h"
#include "ui/widgets/DialogButton.h"
#include "ui/widgets/ToggleSwitch.h"

namespace {
// Completeness at which a language counts as "Complete" (the chip's tooltip says so).
constexpr qreal CompleteThreshold = 95.0;
// Below this the little progress bar switches from green to amber.
constexpr qreal AmberThreshold = 50.0;

// "de", "ja_KANJI" -> the English name of the language ("German"); empty when unknown.
QString englishLanguageName(const QString& key)
{
    const QLocale locale(key.section('_', 0, 0));
    if (locale.language() == QLocale::C)
        return {};
    const QString name = QLocale::languageToString(locale.language());
    if (name.isEmpty() || name.compare(QLatin1String("C"), Qt::CaseInsensitive) == 0)
        return {};
    return name;
}

// The percentage shown by the model ("97.3%") as a number.
qreal completenessPercent(const QAbstractItemModel* model, const QModelIndex& index)
{
    QString text = model->data(index.sibling(index.row(), 1), Qt::DisplayRole).toString();
    bool ok = false;
    const qreal percent = text.remove('%').toFloat(&ok);
    return ok ? percent : 100.0;
}

// The magnifier of the search field, drawn by hand so it follows the palette (no icon asset).
QIcon magnifierIcon(const QPalette& palette)
{
    QColor color = palette.color(QPalette::Active, QPalette::WindowText);
    color.setAlpha(170);

    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QPen pen(color, 5);
    pen.setCapStyle(Qt::RoundCap);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(12, 12, 34, 34);  // the lens
    painter.drawLine(46, 46, 54, 54);     // the handle
    painter.end();

    return QIcon(pixmap);
}
}  // namespace

LanguageFilterProxyModel::LanguageFilterProxyModel(QObject* parent) : QSortFilterProxyModel(parent) {}

void LanguageFilterProxyModel::setFilterMode(LanguageFilter mode)
{
    if (m_mode == mode)
        return;
    m_mode = mode;
    invalidateFilter();
}

void LanguageFilterProxyModel::setSearchText(const QString& text)
{
    const QStringList tokens = text.simplified().split(' ', Qt::SkipEmptyParts);
    if (tokens == m_tokens)
        return;
    m_tokens = tokens;
    invalidateFilter();
}

bool LanguageFilterProxyModel::filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const
{
    const QAbstractItemModel* model = sourceModel();
    const QModelIndex nameIndex = model->index(sourceRow, 0, sourceParent);

    // the filter chips
    if (m_mode != LanguageFilter::All) {
        const qreal percent = completenessPercent(model, nameIndex);
        if (m_mode == LanguageFilter::Complete ? percent < CompleteThreshold : percent >= CompleteThreshold)
            return false;
    }

    // the search field: every word must appear in the native name, the English name or the key
    if (!m_tokens.isEmpty()) {
        const QString key = model->data(nameIndex, Qt::UserRole).toString();
        const QString haystack =
            (model->data(nameIndex, Qt::DisplayRole).toString() + ' ' + englishLanguageName(key) + ' ' + key).toLower();
        for (const QString& token : m_tokens) {
            if (!haystack.contains(token, Qt::CaseInsensitive))
                return false;
        }
    }
    return true;
}

LanguageItemDelegate::LanguageItemDelegate(QObject* parent) : QStyledItemDelegate(parent) {}

QSize LanguageItemDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    const QFontMetrics metrics(option.font);
    const QString key = index.data(Qt::UserRole).toString();
    const QString englishName = englishLanguageName(key);
    const bool hasEnglishLine = !englishName.isEmpty() && englishName.compare(index.data(Qt::DisplayRole).toString(), Qt::CaseInsensitive) != 0;
    // two text lines when the English name differs, otherwise one
    const int height = hasEnglishLine ? 2 * metrics.height() + 16 : metrics.height() + 20;
    return QSize(200, height);
}

void LanguageItemDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    if (index.column() != 0)  // everything lives in the (stretched) first column
        return;

    const QPalette& palette = option.palette;
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);

    // row background: the selected row is a green tint with rounded corners, hover a subtle lighter tint
    if (selected || hovered) {
        QColor fill = palette.color(QPalette::Active, QPalette::Highlight);
        fill.setAlphaF(0.14);
        if (!selected) {
            fill = palette.color(QPalette::Active, QPalette::Text);
            fill.setAlphaF(0.06);
        }
        painter->setPen(Qt::NoPen);
        painter->setBrush(fill);
        painter->drawRoundedRect(option.rect.adjusted(2, 2, -2, -2), 8, 8);
    }

    const QFontMetrics metrics(option.font);
    const QString name = index.data(Qt::DisplayRole).toString();
    const QString key = index.data(Qt::UserRole).toString();
    const QString englishName = englishLanguageName(key);
    const QString percentText = index.sibling(index.row(), 1).data(Qt::DisplayRole).toString();
    const qreal percent = completenessPercent(index.model(), index);

    const QColor textColor = palette.color(QPalette::Active, QPalette::Text);
    QColor mutedColor = palette.color(QPalette::PlaceholderText);
    if (mutedColor == textColor) {
        mutedColor = textColor;
        mutedColor.setAlphaF(0.6);
    }

    // the percentage at the right edge
    QFont smallFont = option.font;
    if (smallFont.pointSizeF() > 1)
        smallFont.setPointSizeF(smallFont.pointSizeF() - 1);
    const QFontMetrics smallMetrics(smallFont);
    const int percentWidth = smallMetrics.horizontalAdvance(percentText);
    const QRect percentRect(option.rect.right() - 10 - percentWidth, option.rect.top(), percentWidth, option.rect.height());

    // the radio-style circle: a ring, or filled green with a dark check on the selected row
    const int circleDiameter = 18;
    const int circleY = option.rect.top() + (option.rect.height() - circleDiameter) / 2;
    const QRectF circle(option.rect.left() + 12, circleY, circleDiameter, circleDiameter);
    const QColor accent = palette.color(QPalette::Active, QPalette::Highlight);
    if (selected) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(accent);
        painter->drawEllipse(circle);
        // the check mark takes a dark tone on bright accents, white on dark ones - like the pill text
        const QColor mark = accent.lightness() > 128 ? QColor(0x11, 0x11, 0x11) : QColor(0xff, 0xff, 0xff);
        QPen pen(mark, 2.2);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(pen);
        painter->setBrush(Qt::NoBrush);
        const QPointF center = circle.center();
        QPainterPath check;
        check.moveTo(center.x() - 3.6, center.y());
        check.lineTo(center.x() - 1.0, center.y() + 2.8);
        check.lineTo(center.x() + 3.9, center.y() - 2.9);
        painter->drawPath(check);
    } else {
        QPen pen(mutedColor);
        pen.setWidthF(1.4);
        painter->setPen(pen);
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(circle.adjusted(0.5, 0.5, -0.5, -0.5));
    }

    // the names; the muted English line only shows when it differs from the native name
    const int textLeft = circle.right() + 10;
    const int textRight = percentRect.left() - 12 - 90 - 12;  // keep room for the progress bar
    const bool hasEnglishLine = !englishName.isEmpty() && englishName.compare(name, Qt::CaseInsensitive) != 0;

    if (hasEnglishLine) {
        const QRect nameRect(textLeft, option.rect.top() + 6, textRight - textLeft, metrics.height());
        painter->setFont(option.font);
        painter->setPen(textColor);
        painter->drawText(nameRect, Qt::AlignTop | Qt::AlignLeft, metrics.elidedText(name, Qt::ElideRight, nameRect.width()));

        const QRect englishRect(textLeft, nameRect.bottom() + 2, textRight - textLeft, smallMetrics.height());
        painter->setFont(smallFont);
        painter->setPen(mutedColor);
        painter->drawText(englishRect, Qt::AlignTop | Qt::AlignLeft,
                          smallMetrics.elidedText(englishName, Qt::ElideRight, englishRect.width()));
    } else {
        const QRect nameRect(textLeft, option.rect.top(), textRight - textLeft, option.rect.height());
        painter->setFont(option.font);
        painter->setPen(textColor);
        painter->drawText(nameRect, Qt::AlignVCenter | Qt::AlignLeft, metrics.elidedText(name, Qt::ElideRight, nameRect.width()));
    }

    // the progress bar: 90x4 and fully rounded; green, amber below 50%
    const QRectF bar(percentRect.left() - 12 - 90, option.rect.top() + option.rect.height() / 2 - 2, 90, 4);
    QColor track = textColor;
    track.setAlphaF(0.14);
    painter->setPen(Qt::NoPen);
    painter->setBrush(track);
    painter->drawRoundedRect(bar, 2, 2);
    if (percent > 0) {
        QColor fill = accent;
        if (percent < AmberThreshold)
            fill = QColor(0xc9, 0xa2, 0x4a);
        painter->setBrush(fill);
        painter->drawRoundedRect(QRectF(bar.left(), bar.top(), qMax<qreal>(4.0, bar.width() * percent / 100.0), 4), 2, 2);
    }

    painter->setFont(smallFont);
    painter->setPen(mutedColor);
    painter->drawText(percentRect, Qt::AlignVCenter | Qt::AlignRight, percentText);

    // keyboard focus ring on the current row
    if (option.state & QStyle::State_HasFocus) {
        QColor ring = accent;
        ring.setAlphaF(0.55);
        painter->setPen(QPen(ring, 1.5));
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(QRectF(option.rect).adjusted(2.5, 2.5, -2.5, -2.5), 8, 8);
    }

    painter->restore();
}

LanguageSelectionWidget::LanguageSelectionWidget(QWidget* parent) : QWidget(parent)
{
    verticalLayout = new QVBoxLayout(this);
    verticalLayout->setObjectName(QStringLiteral("verticalLayout"));
    verticalLayout->setContentsMargins(0, 0, 0, 0);
    verticalLayout->setSpacing(8);

    // the search field, with a magnifier and a clear button
    searchEdit = new QLineEdit(this);
    searchEdit->setObjectName(QStringLiteral("searchEdit"));
    searchEdit->setClearButtonEnabled(true);
    searchEdit->addAction(magnifierIcon(palette()), QLineEdit::LeadingPosition);
    verticalLayout->addWidget(searchEdit);

    // the filter chips: All / Complete / Needs work
    auto* chipsRow = new QHBoxLayout;
    chipsRow->setSpacing(6);
    chipAll = new QPushButton(this);
    chipAll->setObjectName(QStringLiteral("chipAll"));
    chipAll->setCheckable(true);
    chipAll->setChecked(true);
    chipAll->setProperty("langChip", true);
    chipComplete = new QPushButton(this);
    chipComplete->setObjectName(QStringLiteral("chipComplete"));
    chipComplete->setCheckable(true);
    chipComplete->setProperty("langChip", true);
    chipNeedsWork = new QPushButton(this);
    chipNeedsWork->setObjectName(QStringLiteral("chipNeedsWork"));
    chipNeedsWork->setCheckable(true);
    chipNeedsWork->setProperty("langChip", true);
    chipGroup = new QButtonGroup(this);
    chipGroup->addButton(chipAll, static_cast<int>(LanguageFilter::All));
    chipGroup->addButton(chipComplete, static_cast<int>(LanguageFilter::Complete));
    chipGroup->addButton(chipNeedsWork, static_cast<int>(LanguageFilter::NeedsWork));
    chipsRow->addWidget(chipAll);
    chipsRow->addWidget(chipComplete);
    chipsRow->addWidget(chipNeedsWork);
    chipsRow->addStretch(1);
    verticalLayout->addLayout(chipsRow);

    // the language list
    languageView = new QTreeView(this);
    languageView->setObjectName(QStringLiteral("languageView"));
    languageView->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    languageView->setAlternatingRowColors(false);
    languageView->setRootIsDecorated(false);
    languageView->setItemsExpandable(false);
    languageView->setWordWrap(false);
    languageView->setIndentation(0);
    languageView->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    languageView->setMouseTracking(true);  // hover highlight of the rows
    languageView->header()->hide();
    languageView->header()->setStretchLastSection(false);
    languageView->setItemDelegate(new LanguageItemDelegate(languageView));
    languageProxy = new LanguageFilterProxyModel(this);
    verticalLayout->addWidget(languageView);

    loadingLabel = new QLabel(this);
    loadingLabel->setObjectName(QStringLiteral("loadingLabel"));
    loadingLabel->setWordWrap(true);
    loadingLabel->setForegroundRole(QPalette::PlaceholderText);
    verticalLayout->addWidget(loadingLabel);
    autoDetectLabel = new QLabel(this);
    autoDetectLabel->setObjectName(QStringLiteral("autoDetectLabel"));
    autoDetectLabel->setWordWrap(true);
    autoDetectLabel->setForegroundRole(QPalette::PlaceholderText);
    autoDetectLabel->hide();
    verticalLayout->addWidget(autoDetectLabel);

    // the "help translate" card at the bottom
    helpCard = new QFrame(this);
    helpCard->setObjectName(QStringLiteral("helpCard"));
    auto* helpLayout = new QHBoxLayout(helpCard);
    helpLayout->setContentsMargins(14, 10, 12, 10);
    helpLayout->setSpacing(12);
    helpUsLabel = new QLabel(helpCard);
    helpUsLabel->setObjectName(QStringLiteral("helpUsLabel"));
    helpUsLabel->setWordWrap(true);
    helpLayout->addWidget(helpUsLabel, 1);
    translateButton = new DialogButton(QString(), DialogButtonRole::Primary, helpCard);
    translateButton->setObjectName(QStringLiteral("translateButton"));
    helpLayout->addWidget(translateButton, 0, Qt::AlignVCenter);
    verticalLayout->addWidget(helpCard);

    formatCheckbox = new ToggleSwitch(this);
    formatCheckbox->setObjectName(QStringLiteral("formatCheckbox"));
    formatCheckbox->setCheckState(APPLICATION->settings()->get("UseSystemLocale").toBool() ? Qt::Checked : Qt::Unchecked);
    connect(formatCheckbox, &QCheckBox::stateChanged,
            [this]() { APPLICATION->translations()->setUseSystemLocale(formatCheckbox->isChecked()); });
    verticalLayout->addWidget(formatCheckbox);

    // opens the same link the old rich-text label pointed at
    connect(translateButton, &QPushButton::clicked, this,
            [] { QDesktopServices::openUrl(QUrl(BuildConfig.TRANSLATIONS_URL)); });

    // live filtering
    connect(searchEdit, &QLineEdit::textChanged, this, [this](const QString& text) { languageProxy->setSearchText(text); });
    connect(chipGroup, &QButtonGroup::idClicked, this,
            [this](int id) { languageProxy->setFilterMode(static_cast<LanguageFilter>(id)); });

    auto translations = APPLICATION->translations();
    auto index = translations->selectedIndex();
    languageProxy->setSourceModel(translations);
    languageView->setModel(languageProxy);
    // the first column must span the whole view for the row list; the header resets its section
    // settings when a model is attached, so this has to happen after setModel()
    languageView->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    languageView->setColumnHidden(1, true);  // the completeness number is drawn by the delegate
    languageView->setCurrentIndex(languageProxy->mapFromSource(index));
    connect(languageView->selectionModel(), &QItemSelectionModel::currentRowChanged, this, &LanguageSelectionWidget::languageRowChanged);
    // First run: the language list fills in as soon as the index download lands. Until then,
    // the widget is usable in English - say so instead of looking silently broken.
    connect(translations, &QAbstractItemModel::rowsInserted, this, &LanguageSelectionWidget::updateLoadingHint);
    connect(translations, &QAbstractItemModel::rowsRemoved, this, &LanguageSelectionWidget::updateLoadingHint);
    updateLoadingHint();
    // The language can be guessed from the IP shortly after the page opens; show it when it happens.
    connect(translations, &TranslationsModel::languageAutoDetected, this, &LanguageSelectionWidget::updateAutoDetectHint);
    updateAutoDetectHint();
    // A hand-made choice (click or keyboard) always wins over a late guess.
    connect(languageView, &QTreeView::clicked, this, [this, translations] {
        translations->cancelAutoDetect();
        autoDetectLabel->hide();
    });
    connect(languageView, &QTreeView::activated, this, [this, translations] {
        translations->cancelAutoDetect();
        autoDetectLabel->hide();
    });

    auto language_setting = APPLICATION->settings()->getSetting("Language");
    connect(language_setting.get(), &Setting::SettingChanged, this, &LanguageSelectionWidget::languageSettingChanged);

    applyTheme();
}

QString LanguageSelectionWidget::getSelectedLanguageKey() const
{
    auto translations = APPLICATION->translations();
    const QModelIndex current = languageView->currentIndex();
    if (!current.isValid())
        return translations->selectedLanguage();
    // the view works on the filtered model: map the row back before asking the source model
    return translations->data(languageProxy->mapToSource(current), Qt::UserRole).toString();
}

void LanguageSelectionWidget::retranslate()
{
    helpUsLabel->setText(tr("Don't see your language or the quality is poor?"));
    translateButton->setText(tr("Help translate"));
    formatCheckbox->setText(tr("Use system regional standards"));
    searchEdit->setPlaceholderText(tr("Search languages..."));
    chipAll->setText(tr("All"));
    chipComplete->setText(tr("Complete"));
    chipNeedsWork->setText(tr("Needs work"));
    chipAll->setToolTip(tr("Show every language"));
    chipComplete->setToolTip(tr("Languages that are 95% translated or more"));
    chipNeedsWork->setToolTip(tr("Languages below 95% translated"));
    updateLoadingHint();
    updateAutoDetectHint();
}

void LanguageSelectionWidget::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
    QWidget::changeEvent(event);
}

// The colours come from the palette so the Light theme keeps working; only the "pill" scroll bar
// handle is a fixed grey, exactly like the settings sidebar.
void LanguageSelectionWidget::applyTheme()
{
    const QPalette pal = palette();
    const QColor window = pal.color(QPalette::Window);
    const bool dark = window.lightness() < 128;
    const QColor card = dark ? window.lighter(115) : window.darker(104);
    const QColor input = dark ? QColor(0x26, 0x26, 0x26) : pal.color(QPalette::Base);
    const QColor accent = pal.color(QPalette::Active, QPalette::Highlight);
    const QColor accentText = pal.color(QPalette::Active, QPalette::HighlightedText);
    const QColor text = pal.color(QPalette::Active, QPalette::WindowText);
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
        // the search field: rounded, flat
        "QLineEdit#searchEdit { background-color: %1; border: 1px solid transparent; border-radius: 9px; padding: 6px 10px;"
        " selection-background-color: %2; selection-color: %3; }"
        "QLineEdit#searchEdit:focus { border: 1px solid %2; }"

        // filter chips: the selected one is a green pill with dark text, like the settings sidebar
        "QPushButton[langChip='true'] { background-color: %1; border: none; border-radius: 9px; padding: 5px 14px; font-weight: 400; }"
        "QPushButton[langChip='true']:hover { background-color: %4; }"
        "QPushButton[langChip='true']:checked { background-color: %2; color: %3; font-weight: 500; }"

        // the row list: no grid, no header, just the rows painted by the delegate
        "QTreeView#languageView { background: transparent; border: none; outline: 0; }"
        "QTreeView#languageView::item { border: none; }"

        // the "help translate" card
        "QFrame#helpCard { background-color: %5; border: none; border-radius: 10px; }"

        // scroll bars: 6px, fully round, no arrows (same as the settings sidebar)
        "QScrollBar:vertical { background: transparent; width: 6px; margin: 2px 2px 2px 0px; border: none; }"
        "QScrollBar::handle:vertical { background: %6; border-radius: 99px; min-height: 28px; }"
        "QScrollBar::handle:vertical:hover { background: %7; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; background: none; border: none; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }")
                      .arg(rgba(input), rgba(accent), rgba(accentText), tinted(text, 0.08), rgba(card), rgba(scrollHandle),
                           rgba(scrollHandleHover)));

    // keep the magnifier readable in both themes
    for (QAction* action : searchEdit->actions())
        action->setIcon(magnifierIcon(pal));
}

void LanguageSelectionWidget::resetFilters()
{
    searchEdit->clear();
    languageProxy->setSearchText(QString());
    if (auto* button = chipGroup->button(static_cast<int>(LanguageFilter::All)))
        button->setChecked(true);
    languageProxy->setFilterMode(LanguageFilter::All);
}

void LanguageSelectionWidget::updateAutoDetectHint()
{
    const QString country = APPLICATION->translations()->autoDetectedCountry();
    if (country.isEmpty()) {
        autoDetectLabel->hide();
        return;
    }
    const QString name = QLocale::territoryToString(QLocale::codeToTerritory(country));
    autoDetectLabel->setText(tr("Language picked automatically from your region (%1). Not right? Choose another one above.").arg(name));
    autoDetectLabel->show();
}

void LanguageSelectionWidget::updateLoadingHint()
{
    const bool downloading = APPLICATION->translations()->rowCount() <= 1;
    loadingLabel->setVisible(downloading);
    if (downloading) {
        loadingLabel->setText(tr("Downloading the list of languages… You can continue in English now and "
                                 "switch languages at any time - the list fills in by itself."));
    } else {
        loadingLabel->clear();
    }
}

void LanguageSelectionWidget::languageRowChanged(const QModelIndex& current, const QModelIndex& previous)
{
    if (current == previous) {
        return;
    }
    auto translations = APPLICATION->translations();
    if (languageView->hasFocus())  // arrow keys; programmatic changes don't have focus
        translations->cancelAutoDetect();
    if (!current.isValid())
        return;
    // the view works on the filtered model: map the row back before asking the source model
    const QString key = translations->data(languageProxy->mapToSource(current), Qt::UserRole).toString();
    translations->selectLanguage(key);
    translations->updateLanguage(key);
}

void LanguageSelectionWidget::languageSettingChanged(const Setting&, const QVariant&)
{
    auto translations = APPLICATION->translations();
    auto index = translations->selectedIndex();
    QModelIndex current = languageProxy->mapFromSource(index);
    if (!current.isValid()) {
        // the language is hidden by the current search / chip - drop the filters so it shows again
        resetFilters();
        current = languageProxy->mapFromSource(index);
    }
    languageView->setCurrentIndex(current);
}
