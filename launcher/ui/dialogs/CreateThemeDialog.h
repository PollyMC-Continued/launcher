#pragma once

#include <QColor>
#include <QDialog>
#include <QMap>
#include <QPalette>

class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;

// Lets a user make a custom theme by picking a few colours. Writes a
// Prism-style themes/<id>/theme.json colour manifest (no QSS needed),
// which CustomTheme already knows how to load.
class CreateThemeDialog : public QDialog {
    Q_OBJECT

   public:
    explicit CreateThemeDialog(QWidget* parent = nullptr);

    // Runs the dialog; on save, refreshes themes, selects the new one and
    // applies it. Returns the new theme id, or an empty string if cancelled.
    static QString createAndApply(QWidget* parent);

    QString themeId() const { return m_themeId; }

   private:
    QWidget* createPreview();
    void resetColors(const QString& mode);
    void updateColorButton(const QString& key);
    void updatePreview();
    bool save();

    QLineEdit* m_name = nullptr;
    QComboBox* m_base = nullptr;
    QComboBox* m_widgets = nullptr;
    QFrame* m_preview = nullptr;
    QLabel* m_previewLink = nullptr;
    QLabel* m_status = nullptr;
    QMap<QString, QPushButton*> m_buttons;
    QMap<QString, QColor> m_colors;
    QPalette m_basePalette;
    QString m_themeId;
};
