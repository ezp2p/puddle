#include "markdown.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextList>
#include <QUrl>

namespace markdown {
namespace {

/* Stand-ins for "||" through the parser (private use characters, which a message has no business holding). */
constexpr char16_t Open = 0xE000, Close = 0xE001, Bar = 0xE002; /* Bar: a "|" in code, while looking for a lone "||" */

struct Source {
    QString text;
    bool spoilers = false;
};

/* A chat message before the parser sees it, outside code: a new line is a new line, "#" does not make a heading, a quote
 * ends with its last ">" line, and paired "||" mark a spoiler. */
Source prepare(const QString &body)
{
    static const QRegularExpression fenceLine(QStringLiteral("^ {0,3}(```|~~~)"));
    static const QRegularExpression heading(QStringLiteral("^( {0,3})(#{1,6})(\\s|$)"));
    static const QRegularExpression underline(QStringLiteral("^( {0,3})(=+|-+)\\s*$"));
    /* a line that starts a list item, quote, code block or table row needs no break before it */
    static const QRegularExpression blockStart(QStringLiteral("^\\s*([-+*]\\s|\\d{1,9}[.)]\\s|>|```|~~~|\\|)"));
    QString clean = body;
    clean.remove(QChar(Open)).remove(QChar(Close)).remove(u'\r');
    const QStringList lines = clean.split(u'\n');
    Source out;
    QString fence; /* the mark that opened the code block we are in */
    for (int i = 0; i < lines.size(); i++) {
        QString line = lines.at(i);
        const QRegularExpressionMatch f = fenceLine.match(line);
        if (!fence.isEmpty() || f.hasMatch()) {
            if (fence.isEmpty())
                fence = f.captured(1);
            else if (f.hasMatch() && f.captured(1) == fence)
                fence.clear();
            out.text += line + u'\n';
            continue;
        }
        /* a blank line between two others stays one: the parser would only end a paragraph, shown like any new line */
        if (line.trimmed().isEmpty()) {
            if (i > 0 && i + 1 < lines.size() && !lines.at(i - 1).trimmed().isEmpty())
                out.text += QStringLiteral("\n\u00A0\n\n");
            continue;
        }
        line.replace(heading, QStringLiteral("\\1\\\\2\\3"));
        if (i > 0 && !lines.at(i - 1).trimmed().isEmpty())
            line.replace(underline, QStringLiteral("\\1\\\\2"));
        /* "||" outside backticks, in pairs */
        QList<qsizetype> marks;
        bool code = false;
        for (qsizetype c = 0; c < line.size(); c++) {
            if (line.at(c) == u'`')
                code = !code;
            else if (!code && line.at(c) == u'|' && c + 1 < line.size() && line.at(c + 1) == u'|')
                marks << c++;
        }
        for (qsizetype m = marks.size() / 2 * 2 - 1; m >= 0; m--) {
            line.replace(marks.at(m), 2, QChar(m % 2 ? Close : Open));
            out.spoilers = true;
        }
        const bool more = i + 1 < lines.size() && !lines.at(i + 1).trimmed().isEmpty();
        const bool quote = line.trimmed().startsWith(u'>');
        if (quote && more && !lines.at(i + 1).trimmed().startsWith(u'>'))
            line += QStringLiteral("\n"); /* or the next line would be drawn into the quote */
        else if (more && !blockStart.match(lines.at(i + 1)).hasMatch())
            line += u'\\'; /* a hard break */
        out.text += line + u'\n';
    }
    return out;
}

bool linkable(const QString &href)
{
    const QString scheme = QUrl(href).scheme().toLower();
    return scheme == QLatin1String("http") || scheme == QLatin1String("https") || scheme == QLatin1String("mailto");
}

QString escaped(const QString &s)
{
    QString out = s.toHtmlEscaped();
    out.replace(QChar(QChar::LineSeparator), QStringLiteral("<br>")).replace(u'\n', QStringLiteral("<br>"));
    return out;
}

void parse(QTextDocument &doc, const QString &text)
{
    doc.setMarkdown(text, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) | QTextDocument::MarkdownNoHTML);
}

bool isCode(const QTextBlock &b)
{
    return b.blockFormat().hasProperty(QTextFormat::BlockCodeFence) || b.blockFormat().hasProperty(QTextFormat::BlockCodeLanguage)
           || b.blockFormat().nonBreakableLines();
}

} // namespace

QString toHtml(const QString &body, const Style &style, const QSet<int> &revealed)
{
    const Source src = prepare(body);
    QTextDocument doc;
    parse(doc, src.text);

    static const QRegularExpression escapes(QStringLiteral("\\\\[!-/:-@\\[-`{-~]|&(#\\d+|#x[0-9a-fA-F]+|[a-zA-Z]+);"));
    bool formatted = src.spoilers || escapes.match(body).hasMatch();
    QString out, code;
    int spoiler = -1, spoilers = 0; /* the one we are inside, and how many so far */
    QHash<QTextList *, int> numbers;

    auto endCode = [&] {
        if (code.isEmpty())
            return;
        code.chop(1);
        out += QStringLiteral("<table width=\"100%\" cellspacing=\"0\" cellpadding=\"6\" style=\"margin:2px 0\"><tr><td bgcolor=\"%1\">"
                              "<pre style=\"margin:0; white-space:pre-wrap\">%2</pre></td></tr></table>")
                   .arg(style.code, code.toHtmlEscaped());
        code.clear();
    };

    for (QTextBlock b = doc.begin(); b.isValid(); b = b.next()) {
        if (QTextCursor(b).currentTable())
            return {}; /* tables are not for chat: as written */
        if (isCode(b)) {
            formatted = true;
            code += b.text() + u'\n';
            continue;
        }
        endCode();

        QString line;
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextCharFormat f = it.fragment().charFormat();
            QString text = it.fragment().text();
            if (f.isImageFormat()) { /* never loaded: its words and address, as text */
                const QTextImageFormat img = f.toImageFormat();
                const QString alt = img.stringProperty(QTextFormat::ImageAltText);
                line += escaped(alt.isEmpty() ? img.name() : alt + QStringLiteral(" (") + img.name() + u')');
                formatted = true;
                continue;
            }
            const QString href = f.isAnchor() && linkable(f.anchorHref()) ? f.anchorHref() : QString();
            const bool mono = f.fontFixedPitch();
            const bool bold = f.fontWeight() > QFont::Normal, italic = f.fontItalic() || f.fontUnderline(), strike = f.fontStrikeOut();
            formatted = formatted || mono || bold || italic || strike || f.isAnchor();

            /* one piece for each stretch between spoiler marks */
            qsizetype from = 0;
            for (qsizetype i = 0; i <= text.size(); i++) {
                const bool mark = i < text.size() && (text.at(i) == QChar(Open) || text.at(i) == QChar(Close));
                if (i < text.size() && !mark)
                    continue;
                if (i > from) {
                    QString piece = escaped(text.mid(from, i - from));
                    if (mono)
                        piece = QStringLiteral("<span style=\"font-family:monospace; background-color:%1\">%2</span>").arg(style.code, piece);
                    if (strike)
                        piece = QStringLiteral("<s>%1</s>").arg(piece);
                    if (italic)
                        piece = QStringLiteral("<i>%1</i>").arg(piece);
                    if (bold)
                        piece = QStringLiteral("<b>%1</b>").arg(piece);
                    if (spoiler >= 0 && !revealed.contains(spoiler))
                        piece = QStringLiteral("<a href=\"spoiler:%1\" style=\"text-decoration:none; color:%2; background-color:%2\">"
                                               "<span style=\"color:%2; background-color:%2\">%3</span></a>")
                                    .arg(QString::number(spoiler), style.spoiler, escaped(text.mid(from, i - from)));
                    else {
                        if (spoiler >= 0)
                            piece = QStringLiteral("<span style=\"background-color:%1\">%2</span>").arg(style.code, piece);
                        if (!href.isEmpty())
                            piece = QStringLiteral("<a href=\"%1\">%2</a>").arg(href.toHtmlEscaped(), piece);
                    }
                    line += piece;
                }
                if (mark)
                    spoiler = text.at(i) == QChar(Open) ? spoilers++ : -1;
                from = i + 1;
            }
        }

        if (QTextList *list = b.textList()) {
            formatted = true;
            const QTextListFormat lf = list->format();
            const int n = numbers[list]++;
            const bool ordered = lf.style() <= QTextListFormat::ListDecimal;
            const QString bullet = b.blockFormat().marker() == QTextBlockFormat::MarkerType::Checked     ? QStringLiteral("☑")
                                   : b.blockFormat().marker() == QTextBlockFormat::MarkerType::Unchecked ? QStringLiteral("☐")
                                   : ordered ? QString::number(lf.start() + n) + u'.'
                                             : QStringLiteral("•");
            line = QStringLiteral("<p style=\"margin:0 0 0 %1px\">%2&nbsp;%3</p>").arg(8 + 16 * (lf.indent() - 1)).arg(bullet, line);
        } else if (b.blockFormat().headingLevel() > 0) {
            formatted = true;
            line = QStringLiteral("<p style=\"margin:4px 0\"><b>%1</b></p>").arg(line);
        } else if (b.blockFormat().hasProperty(QTextFormat::BlockTrailingHorizontalRulerWidth)) {
            formatted = true;
            line = QStringLiteral("<hr>");
        } else {
            line = QStringLiteral("<p style=\"margin:0\">%1</p>").arg(line);
        }
        if (const int depth = b.blockFormat().intProperty(QTextFormat::BlockQuoteLevel)) {
            formatted = true;
            QString bars;
            for (int d = 0; d < depth; d++)
                bars += QStringLiteral("<td width=\"3\" bgcolor=\"%1\"></td><td width=\"8\"></td>").arg(style.bar);
            line = QStringLiteral("<table cellspacing=\"0\" cellpadding=\"0\"><tr>%1<td>%2</td></tr></table>").arg(bars, line);
        }
        out += line;
    }
    endCode();
    return formatted ? out : QString();
}

QString toPlain(const QString &body)
{
    const Source src = prepare(body);
    QTextDocument doc;
    parse(doc, src.text);
    QString text;
    for (QTextBlock b = doc.begin(); b.isValid(); b = b.next()) {
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextCharFormat f = it.fragment().charFormat();
            if (isCode(b))
                text += it.fragment().text().replace(u'|', QChar(Bar));
            else if (f.isImageFormat())
                text += f.toImageFormat().stringProperty(QTextFormat::ImageAltText);
            else if (f.fontFixedPitch())
                text += it.fragment().text().replace(u'|', QChar(Bar));
            else
                text += it.fragment().text();
        }
        text += u' ';
    }
    const QString hidden = QCoreApplication::translate("Markdown", "Spoiler");
    static const QRegularExpression paired(QStringLiteral("\uE000[^\uE001]*\uE001"));
    text.replace(paired, hidden);
    /* a "||" with no partner: a preview cut short, so what follows stays hidden */
    const qsizetype open = text.indexOf(QStringLiteral("||"));
    if (open >= 0)
        text = text.left(open) + hidden;
    return text.replace(QChar(Bar), u'|').simplified();
}

} // namespace markdown
