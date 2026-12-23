#include "CreateThemeDialog.h"

#include <QColorDialog>
#include <QComboBox>
#include <QDir>
#include <QDialogButtonBox>
#include <QFile>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QStyleFactory>
#include <QVBoxLayout>
#include <QWidget>

#include "Application.h"
#include "settings/SettingsObject.h"
#include "ui/themes/ThemeManager.h"

namespace {
// Friendly colour rows: dialog key -> palette role it fills.
const struct {
    const char* key;
    const char* label;
    QPalette::ColorRole role;
} kColorRows[] = {
    { "background", QT_TR_NOOP("Background"), QPalette::Window },
    { "panel", QT_TR_NOOP("Panel"), QPalette::Base },
    { "altPanel", QT_TR_NOOP("Alt. panel"), QPalette::AlternateBase },
    { "text", QT_TR_NOOP("Text"), QPalette::Text },
    { "button", QT_TR_NOOP("Button"), QPalette::Button },
    { "accent", QT_TR_NOOP("Accent (selection)"), QPalette::Highlight },
    { "link", QT_TR_NOOP("Link"), QPalette::Link },
};

QString slugify(const QString& name)
{
    QString slug = name.trimmed().toLower();
    slug.replace(QRegularExpression("[^a-z0-9]+"), "-");
    while (slug.startsWith('-'))
        slug.remove(0, 1);
    while (slug.endsWith('-'))
        slug.chop(1);
    return slug.isEmpty() ? QStringLiteral("my-theme") : slug;
}

QString contrastText(const QColor& background)
{
    const double luma = (0.299 * background.red() + 0.587 * background.green() + 0.114 * background.blue()) / 255.0;
    return luma > 0.6 ? QStringLiteral("#000000") : QStringLiteral("#ffffff");
}

QColor mix(const QColor& a, const QColor& b, double amount)
{
    return QColor::fromRgbF(a.redF() * amount + b.redF() * (1 - amount), a.greenF() * amount + b.greenF() * (1 - amount),
                            a.blueF() * amount + b.blueF() * (1 - amount));
}
}  // namespace

CreateThemeDialog::CreateThemeDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Create Theme"));
    setModal(true);

    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    auto* columns = new QHBoxLayout();
    columns->setSpacing(16);
    auto* form = new QFormLayout();
    form->setVerticalSpacing(8);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_name = new QLineEdit(this);
    m_name->setPlaceholderText(tr("My Theme"));
    form->addRow(tr("Theme name:"), m_name);

    m_base = new QComboBox(this);
    m_base->addItem(tr("Light"), "Light");
    m_base->addItem(tr("Dark"), "Dark");
    form->addRow(tr("Start from:"), m_base);

    for (const auto& row : kColorRows) {
        auto* button = new QPushButton(this);
        button->setMinimumWidth(150);
        button->setToolTip(tr("Click to pick a colour"));
        m_buttons[row.key] = button;
        form->addRow(tr(row.label), button);
        connect(button, &QPushButton::clicked, this, [this, key = QString(row.key)] {
            auto picked = QColorDialog::getColor(m_colors[key], this, tr("Pick a colour"));
            if (picked.isValid()) {
                m_colors[key] = picked;
                updateColorButton(key);
                updatePreview();
            }
        });
    }

    m_widgets = new QComboBox(this);
    m_widgets->addItem(tr("Fusion (default)"), "fusion");
    for (const auto& key : QStyleFactory::keys()) {
        if (key != "fusion")
            m_widgets->addItem(key, key);
    }
    form->addRow(tr("Widget style:"), m_widgets);
    columns->addLayout(form);
    columns->addWidget(createPreview(), 1);
    layout->addLayout(columns);

    m_status = new QLabel(this);
    layout->addWidget(m_status);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Save)->setText(tr("Create Theme"));
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (save())
            accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    connect(m_base, &QComboBox::currentTextChanged, this, [this](const QString&) { resetColors(m_base->currentData().toString()); });

    QString mode = APPLICATION->settings()->get("AppearanceMode").toString();
    m_base->setCurrentIndex(mode == "Dark" ? 1 : 0);
    resetColors(m_base->currentData().toString());
}

QString CreateThemeDialog::createAndApply(QWidget* parent)
{
    CreateThemeDialog dlg(parent);
    if (dlg.exec() != QDialog::Accepted || dlg.themeId().isEmpty())
        return {};
    auto* themeManager = APPLICATION->themeManager();
    themeManager->refresh();
    APPLICATION->settings()->set("ApplicationTheme", dlg.themeId());
    themeManager->applyCurrentlySelectedThemeLater();
    return dlg.themeId();
}

void CreateThemeDialog::resetColors(const QString& mode)
{
    m_basePalette = ThemeManager::paletteFor(mode);
    for (const auto& row : kColorRows) {
        m_colors[row.key] = m_basePalette.color(QPalette::Active, row.role);
        updateColorButton(row.key);
    }
    updatePreview();
}

QWidget* CreateThemeDialog::createPreview()
{
    m_preview = new QFrame(this);
    m_preview->setObjectName("themePreview");
    m_preview->setMinimumWidth(240);

    auto* box = new QVBoxLayout(m_preview);
    box->setContentsMargins(12, 12, 12, 12);
    box->setSpacing(8);

    box->addWidget(new QLabel(tr("Preview"), m_preview));

    auto* list = new QFrame(m_preview);
    list->setObjectName("previewList");
    auto* rows = new QVBoxLayout(list);
    rows->setContentsMargins(1, 1, 1, 1);
    rows->setSpacing(0);
    const QString names[] = { tr("Vanilla 1.21"), tr("Fabric survival"), tr("Modded pack") };
    const char* ids[] = { "previewRow", "previewSelected", "previewAlt" };
    for (int i = 0; i < 3; ++i) {
        auto* item = new QLabel(names[i], list);
        item->setObjectName(ids[i]);
        item->setContentsMargins(8, 6, 8, 6);
        rows->addWidget(item);
    }
    box->addWidget(list);

    m_previewLink = new QLabel(m_preview);
    box->addWidget(m_previewLink);
    box->addStretch();

    auto* launch = new QLabel(tr("Launch"), m_preview);
    launch->setObjectName("previewButton");
    launch->setAlignment(Qt::AlignCenter);
    launch->setMinimumHeight(30);
    box->addWidget(launch);
    return m_preview;
}

void CreateThemeDialog::updateColorButton(const QString& key)
{
    auto* button = m_buttons[key];
    const QColor color = m_colors[key];

    // A swatch next to the hex code: the text keeps the dialog's own colours, so it is always readable.
    QPixmap swatch(16, 16);
    swatch.fill(color);
    QPainter painter(&swatch);
    painter.setPen(palette().color(QPalette::Mid));
    painter.drawRect(0, 0, 15, 15);
    painter.end();

    button->setIcon(QIcon(swatch));
    button->setText(color.name().toUpper());
}

void CreateThemeDialog::updatePreview()
{
    const QColor accent = m_colors["accent"];
    const QString highlightedText = contrastText(accent);
    const QString border = mix(m_colors["text"], m_colors["background"], 0.2).name();

    m_preview->setStyleSheet(
        QStringLiteral("#themePreview { background: %1; border: 1px solid %2; border-radius: 6px; }"
                       "QLabel { color: %3; }"
                       "#previewList { background: %4; border: 1px solid %2; }"
                       "#previewAlt { background: %5; }"
                       "#previewSelected { background: %6; color: %7; }"
                       "#previewButton { background: %8; border: 1px solid %2; border-radius: 4px; }")
            .arg(m_colors["background"].name(), border, m_colors["text"].name(), m_colors["panel"].name(),
                 m_colors["altPanel"].name(), accent.name(), highlightedText, m_colors["button"].name()));

    m_previewLink->setText(QStringLiteral("<a href=\"#\" style=\"color:%1\">%2</a>")
                               .arg(m_colors["link"].name(), tr("View changelog").toHtmlEscaped()));
}

bool CreateThemeDialog::save()
{
    const QString name = m_name->text().trimmed();
    if (name.isEmpty()) {
        m_status->setText(tr("Please give your theme a name."));
        m_name->setFocus();
        return false;
    }

    const QDir themesDir = APPLICATION->themeManager()->getApplicationThemesFolder();
    QString id = slugify(name);
    QString uniqueId = id;
    for (int n = 2; themesDir.exists(uniqueId); ++n)
        uniqueId = QStringLiteral("%1-%2").arg(id).arg(n);

    const QColor& background = m_colors["background"];
    const QColor& panel = m_colors["panel"];
    const QColor& altPanel = m_colors["altPanel"];
    const QColor& text = m_colors["text"];
    const QColor& button = m_colors["button"];
    const QColor& accent = m_colors["accent"];
    const QColor& link = m_colors["link"];

    QJsonObject colors;
    colors["Window"] = background.name();
    colors["WindowText"] = text.name();
    colors["Base"] = panel.name();
    colors["AlternateBase"] = altPanel.name();
    colors["ToolTipBase"] = panel.name();
    colors["ToolTipText"] = text.name();
    colors["Text"] = text.name();
    colors["Button"] = button.name();
    colors["ButtonText"] = text.name();
    colors["BrightText"] = m_basePalette.color(QPalette::Active, QPalette::BrightText).name();
    colors["Link"] = link.name();
    colors["Highlight"] = accent.name();
    colors["HighlightedText"] = contrastText(accent);
    colors["PlaceholderText"] = mix(text, background, 0.65).name();
    colors["fadeColor"] = background.name();
    colors["fadeAmount"] = 0.5;

    QJsonObject root;
    root["name"] = name;
    root["widgets"] = m_widgets->currentData().toString();
    root["colors"] = colors;

    const QString themeDirPath = themesDir.absoluteFilePath(uniqueId);
    if (!QDir().mkpath(themeDirPath)) {
        m_status->setText(tr("Could not create the theme folder."));
        return false;
    }
    QFile file(QDir(themeDirPath).absoluteFilePath("theme.json"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0) {
        m_status->setText(tr("Could not write the theme file."));
        return false;
    }
    m_themeId = uniqueId;
    return true;
}
