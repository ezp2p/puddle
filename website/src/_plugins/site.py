"""What this site needs on top of Lanyon."""
import sys


def register(lanyon):
    lanyon.front_matter("permalink", _permalink)


def _permalink(value, page, site):
    page["url"] = "/" + str(value).lstrip("/")


def before_build(site):
    # Markdown pages are laid out as wiki pages under wiki/, and as plain pages elsewhere.
    for page in site["all_pages"]:
        if page["path"].endswith(".md"):
            page.setdefault("layout", "wiki" if page["path"].startswith("wiki/") else "page")


def register_filters(env):
    # markdownify, for the Markdown kept in front matter (the roadmap and the terminology).
    markdown = next(m for name, m in sys.modules.items() if name == "lanyon_plugin.markdown-mistune.markdown")
    env.filters["markdownify"] = lambda value: markdown.to_html(str(value or ""), {}, {})
