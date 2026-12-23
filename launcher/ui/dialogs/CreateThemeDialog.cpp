#include "CreateThemeDialog.h"

#include <QColorDialog>
#include <QComboBox>
#include <QDir>
#include <QDialogButtonBox>
#include <QFile>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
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
}  // namespace

CreateThemeDialog::CreateThemeDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Create Theme"));
    setModal(true);

    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout();

    m_name = new QLineEdit(this);
    m_name->setPlaceholderText(tr("My Theme"));
    form->addRow(tr("Theme name:"), m_name);

    m_base = new QComboBox(this);
    m_base->addItem(tr("Light"), "Light");
    m_base->addItem(tr("Dark"), "Dark");
    form->addRow(tr("Start from:"), m_base);

    for (const auto& row : kColorRows) {
        auto* button = new QPushButton(this);
        button->setMinimumWidth(140);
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
    layout->addLayout(form);

    m_preview = new QLabel(tr("Sample text — how the launcher will look."), this);
    m_preview->setAlignment(Qt::AlignCenter);
    m_preview->setMinimumHeight(48);
    layout->addWidget(m_preview);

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

void CreateThemeDialog::updateColorButton(const QString& key)
{
    auto* button = m_buttons[key];
    const QColor color = m_colors[key];
    button->setText(color.name());
    button->setStyleSheet(QStringLiteral("background-color: %1;").arg(color.name()));
}

void CreateThemeDialog::updatePreview()
{
    const QColor bg = m_colors["background"];
    const QColor fg = m_colors["text"];
    const QColor accent = m_colors["accent"];
    m_preview->setStyleSheet(
        QStringLiteral("background-color: %1; color: %2; border: 1px solid %3; border-radius: 4px;")
            .arg(bg.name(), fg.name(), accent.name()));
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
    const double luma = (0.299 * accent.red() + 0.587 * accent.green() + 0.114 * accent.blue()) / 255.0;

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
    colors["HighlightedText"] = luma > 0.6 ? QStringLiteral("#000000") : QStringLiteral("#ffffff");
    colors["PlaceholderText"] = text.name();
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
