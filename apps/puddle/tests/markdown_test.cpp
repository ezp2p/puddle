/* A message's markdown (src/gui/app/markdown.h): what is formatted, that what other people send is made harmless, and that a
 * spoiler never reaches a preview. */
#include "markdown.h"

#include <QGuiApplication>
#include <cstdio>

static int failures;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); failures++; } } while (0)

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const markdown::Style style{ "#111111", "#222222", "#333333" };
    auto html = [&](const char *s) { return markdown::toHtml(QString::fromUtf8(s), style); };
    auto plain = [](const char *s) { return markdown::toPlain(QString::fromUtf8(s)); };

    /* nothing to format: shown as written */
    CHECK(html("hello there").isEmpty());
    CHECK(html("two\nlines, and #1 of them").isEmpty());
    CHECK(html("# not a heading in a message").isEmpty());
    CHECK(html("not a heading either\n---").isEmpty());

    CHECK(html("**bold**").contains("<b>bold</b>"));
    CHECK(html("*it*").contains("<i>it</i>"));
    CHECK(html("~~gone~~").contains("<s>gone</s>"));
    CHECK(html("`a<b>`").contains("a&lt;b&gt;</span>"));
    CHECK(html("```\n**x**\n```").contains("**x**</pre>"));
    CHECK(html("> said\nnot quoted").contains("</table><p"));
    CHECK(html("- one\n- two").count("•") == 2);
    CHECK(!html("- one\n- two").contains('\\'));
    CHECK(html("**a**\nb").count("<p ") == 2);
    CHECK(html("**a**\n\nb").count("<p ") == 3); /* the blank line stays */

    /* safety: raw HTML is text, no picture is loaded, only web and mail addresses are links */
    CHECK(html("**x** <img src=\"http://t.example/p.png\">").contains("&lt;img"));
    CHECK(!html("![p](http://t.example/p.png)").contains("<img"));
    CHECK(!html("[w](javascript:alert(1))").contains("<a "));
    CHECK(!html("[w](file:///etc/passwd)").contains("<a "));
    CHECK(html("[w](https://a.example)").contains("<a href=\"https://a.example\">w</a>"));

    /* spoilers: hidden until revealed, never in a preview */
    CHECK(!html("||secret||").contains(">secret</span></p>") && html("||secret||").contains("spoiler:0"));
    CHECK(!markdown::toHtml("||secret||", style, { 0 }).contains("spoiler:0"));
    CHECK(plain("a ||secret|| b") == "a Spoiler b");
    CHECK(plain("a ||cut off sec") == "a Spoiler");
    CHECK(plain("`a || b`") == "a || b");

    CHECK(plain("**bold** [words](https://a.example)\n> q") == "bold words q");
    CHECK(plain("# 1") == "# 1");

    return failures ? 1 : 0;
}
