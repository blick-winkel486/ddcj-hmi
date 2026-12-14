#include "path_safety.h"

#include <QLatin1Char>
#include <QLatin1String>

QString safeDirName(const QString& name)
{
    QString s = name.trimmed();
    s.remove(QLatin1Char('/'));
    s.remove(QLatin1Char('\\'));
    s.remove(QLatin1Char(':'));
    while (s.contains(QLatin1String("..")))
        s.replace(QLatin1String(".."), QLatin1String("."));
    if (s.isEmpty() || s == QLatin1String(".")) return QString();
    return s;
}