// Probe: how does Qt 6 QJsonObject iterate keys - insertion or sorted?
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <iostream>
int main()
{
    const char* json = R"({"zeta":1,"alpha":2,"mike":3,"bravo":4,"echo":{"y":1,"x":2}})";
    QJsonDocument doc = QJsonDocument::fromJson(QByteArray(json));
    const QJsonObject obj = doc.object();
    std::cout << "keys order:";
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        std::cout << " " << it.key().toStdString();
    }
    std::cout << std::endl;
    const QJsonObject inner = obj.value("echo").toObject();
    std::cout << "inner keys:";
    for (auto k : inner.keys()) {
        std::cout << " " << k.toStdString();
    }
    std::cout << std::endl;
    // QJsonValue::toString behavior on odd types
    QJsonDocument odd = QJsonDocument::fromJson(R"({"n":123,"b":true,"nul":null,"arr":[],"obj":{},"s":"x"})");
    const QJsonObject o = odd.object();
    std::cout << "toString of number: '" << o.value("n").toString().toStdString() << "'" << std::endl;
    std::cout << "toInt of string '42': " << o.value("s").toInt(99) << " (99 = default)" << std::endl;
    QJsonDocument num = QJsonDocument::fromJson(R"({"schemaVersion":1})");
    std::cout << "toInt of number 1: " << num.object().value("schemaVersion").toInt(0) << std::endl;
    QJsonDocument numstr = QJsonDocument::fromJson(R"({"schemaVersion":"1"})");
    std::cout << "toInt of string '1': " << numstr.object().value("schemaVersion").toInt(0) << " (0 = not a number)" << std::endl;
    // trailing garbage / comments / control chars - what does Qt accept?
    struct { const char* s; } cases[] = {
        R"({"a":1} trailing)",
        R"({"a":1,})",  // trailing comma
        R"(// comment
{"a":1})",
        R"({"a":"nl
tab"})",  // raw newline in string
        "\xEF\xBB\xBF{\"a\":1}",  // BOM
    };
    const char* names[] = {"trailing garbage", "trailing comma", "comment", "raw newline in string", "BOM"};
    for (int i = 0; i < 5; i++) {
        QJsonParseError err;
        QJsonDocument d = QJsonDocument::fromJson(QByteArray(cases[i].s), &err);
        std::cout << names[i] << ": error=" << err.errorString().toStdString()
                  << " isObject=" << d.isObject() << std::endl;
    }
    return 0;
}
