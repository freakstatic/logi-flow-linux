#include "logi/flow/ui/StatusLine.hpp"

#include <QRegularExpression>
#include <QStringList>

namespace logi::flow::ui {

QMap<QString, QString> parseStatusLine(const QString& line) {
    QMap<QString, QString> map;
    const QString cleaned = line.startsWith("ok ") ? line.mid(3) : line;
    const QStringList parts = cleaned.split(QRegularExpression("\\s+"));
    for (const QString& part : parts) {
        const int eq = part.indexOf('=');
        if (eq > 0) {
            map.insert(part.left(eq), part.mid(eq + 1));
        }
    }
    return map;
}

}  // namespace logi::flow::ui
