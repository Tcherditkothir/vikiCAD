#include "doc/SheetInfo.h"

namespace viki {

bool SheetInfo::isEmpty() const
{
    return title.isEmpty() && revision.isEmpty() && date.isEmpty() && author.isEmpty()
           && company.isEmpty() && comment.isEmpty() && number == 0 && total == 0
           && pageW <= 0.0 && pageH <= 0.0;
}

QString SheetInfo::sheetOfTotal() const
{
    if (number <= 0)
        return QString();
    if (total > 0)
        return QStringLiteral("%1/%2").arg(number).arg(total);
    return QString::number(number);
}

QJsonObject SheetInfo::toJson() const
{
    QJsonObject o;
    if (!title.isEmpty())
        o.insert(QStringLiteral("title"), title);
    if (!revision.isEmpty())
        o.insert(QStringLiteral("revision"), revision);
    if (!date.isEmpty())
        o.insert(QStringLiteral("date"), date);
    if (!author.isEmpty())
        o.insert(QStringLiteral("author"), author);
    if (!company.isEmpty())
        o.insert(QStringLiteral("company"), company);
    if (!comment.isEmpty())
        o.insert(QStringLiteral("comment"), comment);
    if (number > 0)
        o.insert(QStringLiteral("number"), number);
    if (total > 0)
        o.insert(QStringLiteral("total"), total);
    if (pageW > 0.0)
        o.insert(QStringLiteral("page_w"), pageW);
    if (pageH > 0.0)
        o.insert(QStringLiteral("page_h"), pageH);
    return o;
}

SheetInfo SheetInfo::fromJson(const QJsonObject& o)
{
    SheetInfo s;
    s.title = o.value(QStringLiteral("title")).toString();
    s.revision = o.value(QStringLiteral("revision")).toString();
    s.date = o.value(QStringLiteral("date")).toString();
    s.author = o.value(QStringLiteral("author")).toString();
    s.company = o.value(QStringLiteral("company")).toString();
    s.comment = o.value(QStringLiteral("comment")).toString();
    s.number = o.value(QStringLiteral("number")).toInt();
    s.total = o.value(QStringLiteral("total")).toInt();
    s.pageW = o.value(QStringLiteral("page_w")).toDouble();
    s.pageH = o.value(QStringLiteral("page_h")).toDouble();
    return s;
}

} // namespace viki
