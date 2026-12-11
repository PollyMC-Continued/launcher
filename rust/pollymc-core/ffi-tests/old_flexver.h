
// VERBATIM from launcher/Version.h (pre-Phase-5), extracted via git;
// Section and both comparators are unchanged. The one addition is the
// old_sections() accessor used by the harness debug printer.


#ifndef Q_MOC_RUN
#include <compare>
#endif
#include <cstdint>

#include <QDebug>
#include <QList>
#include <QString>
#include <QStringView>

// this implements the FlexVer
// https://git.sleeping.town/exa/FlexVer
//
// NOTE(backport): replaces the old Section/m_numPart/m_stringPart comparator,
// which violated strict weak ordering on real-world version strings
// ("b1.7.3" vs "1.6.4", "13w38a" vs "1.7", ...) and made std::sort read
// out of bounds (heap-buffer-overflow / access violation 0xC0000005 in
// Packwiz::V1::getIndexForMod while parsing .pw.toml metadata).
// Upstream fix: Prism Launcher commit 5a0931d ("fix heap overflow with
// unstable version comparation", Apr 3, 2026), first shipped in Prism 11.0.1.
class Version {
   public:
    Version(QString str) : m_string(std::move(str)) { parse(); }  // NOLINT(hicpp-explicit-conversions)
    Version() = default;

   private:
    struct Section {
        enum class Type : std::uint8_t { Null, Textual, Numeric, PreRelease };
        explicit Section(Type t = Type::Null, QString value = "") : t(t), value(std::move(value)) {}
        Type t;
        QString value;
        bool operator==(const Section& other) const = default;
        std::strong_ordering operator<=>(const Section& other) const;
    };

   private:
    void parse();

   public:
    QString toString() const { return m_string; }
    bool isEmpty() const { return m_string.isEmpty(); }

    friend QDebug operator<<(QDebug debug, const Version& v);

    bool operator==(const Version& other) const { return (*this <=> other) == std::strong_ordering::equal; }
    std::strong_ordering operator<=>(const Version& other) const;

   public:
    // harness-only accessor (only deviation from the verbatim class)
    const QList<Section>& old_sections() const { return m_sections; }

   private:
    QString m_string;
    QList<Section> m_sections;
};
