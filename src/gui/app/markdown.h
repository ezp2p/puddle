/* The markdown in a message body (issues #172 and #174). The body is plain text on the wire; this only says how the window shows it.
 *
 * Parsing is Qt's (md4c), with raw HTML off. What is shown is written here from the parsed document, never passed through: every
 * word is escaped, no picture is ever loaded, and only http, https and mailto addresses become links. */
#pragma once

#include <QList>
#include <QSet>
#include <QString>

namespace markdown {

/* Opaque colours, as "#rrggbb". */
struct Style {
    QString code;    /* behind code */
    QString bar;     /* the bar beside a quote */
    QString spoiler; /* a hidden spoiler: text and background alike */
};

/* `body` as rich text for a TextEdit, or empty when there is nothing to format: then show the body as plain text, exactly as
 * written. A hidden spoiler is a link "spoiler:N"; the numbers in `revealed` are shown. */
QString toHtml(const QString &body, const Style &style, const QSet<int> &revealed = {});

/* The words without the markup, on one line, for previews and quotes. A spoiler is never shown, not even one cut off by a
 * shortened preview. */
QString toPlain(const QString &body);

} // namespace markdown
