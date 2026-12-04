#include "logi/flow/ui/StatusLine.hpp"

#include <QRegularExpression>
#include <QStringList>

#include <cmath>

namespace logi::flow::ui {

QMap<QString, QString> parseStatusLine(const QString& line) {
    static const QRegularExpression kWhitespace(QStringLiteral("\\s+"));
    QMap<QString, QString> map;
    const QString cleaned = line.startsWith("ok ") ? line.mid(3) : line;
    const QStringList parts = cleaned.split(kWhitespace);
    for (const QString& part : parts) {
        const int eq = part.indexOf('=');
        if (eq > 0) {
            map.insert(part.left(eq), part.mid(eq + 1));
        }
    }
    return map;
}

control::FlowStatus parseFlowStatus(const QMap<QString, QString>& fields) {
    control::FlowStatus status;
    bool sequenceOk = false;
    bool directionOk = false;
    bool positionOk = false;
    const auto sequence = fields.value(control::kMoveSequence).toULongLong(&sequenceOk);
    const auto direction = fields.value(control::kMoveDirection).toUInt(&directionOk);
    const auto position = fields.value(control::kMovePosition).toDouble(&positionOk);
    if (sequenceOk && sequence > 0 && directionOk && direction <= 1 && positionOk && std::isfinite(position) &&
        position >= 0 && position <= 1) {
        status.move = control::FlowMove{sequence, direction, position};
    }
    bool ackSequenceOk = false;
    bool targetOk = false;
    const auto ackSequence = fields.value(control::kAckSequence).toULongLong(&ackSequenceOk);
    const auto target = fields.value(control::kAckTarget).toUInt(&targetOk);
    if (ackSequenceOk && ackSequence > 0 && targetOk)
        status.acknowledgement = control::SwitchAcknowledgement{ackSequence, target};
    return status;
}

}  // namespace logi::flow::ui
