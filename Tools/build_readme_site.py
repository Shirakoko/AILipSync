"""Render README.md as a standalone Pages site (with local images and video).

From the repository root:
    uv run --with markdown-it-py==4.3.0 python Tools/build_readme_site.py
Pass --output-dir to stage a complete site in a separate directory.
"""

import argparse
from collections import Counter
from html import escape
from pathlib import Path
import re
import shutil
from urllib.parse import quote, unquote, urlsplit, urlunsplit

from markdown_it import MarkdownIt


ROOT = Path(__file__).resolve().parents[1]
DOCS = ROOT / "Docs"
REPOSITORY = "https://github.com/Shirakoko/AILipSync"
WEB_README_LINK = re.compile(r"^\*\*\[网页版 README\]\(https://[^()\s]+\)\*\*$", re.MULTILINE)
VIDEO_OPEN = re.compile(r'<video\b[^>]*\bsrc="([^"]+)"[^>]*>')
VIDEO_BLOCK = re.compile(VIDEO_OPEN.pattern + r'</video>\s*')

PAGE = """<!doctype html>
<!-- Generated from README.md by Tools/build_readme_site.py. -->
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>AI Lip Sync：基于 NVIDIA Audio2Face-3D Claire 的 MetaHuman 口型生成</title>
  <style>
    :root {
      color-scheme: light dark;
      --paper: #fff; --ink: #1f2328; --link: #0969da;
      --line: #d1d9e0; --muted: #59636e; --quiet: #f6f8fa;
    }
    @media (prefers-color-scheme: dark) {
      :root {
        --paper: #0d1117; --ink: #e6edf3; --link: #79c0ff;
        --line: #30363d; --muted: #a7b0bb; --quiet: #161b22;
      }
    }
    * { box-sizing: border-box; }
    body {
      margin: 0; background: var(--paper); color: var(--ink);
      font: 16px/1.65 system-ui, "Microsoft YaHei", sans-serif;
      overflow-wrap: break-word;
    }
    main { max-width: 1016px; margin: auto; padding: clamp(20px, 5vw, 52px); }
    h1, h2, h3, h4 { line-height: 1.3; margin: 1.3em 0 .65em; scroll-margin-top: 16px; }
    h1, h2 { padding-bottom: .28em; border-bottom: 1px solid var(--line); }
    h1 { margin-top: 0; font-size: clamp(1.65rem, 4.5vw, 2.1rem); }
    h2 { font-size: 1.5rem; }
    a { color: var(--link); text-underline-offset: .17em; }
    a:focus-visible, video:focus-visible { outline: 2px solid var(--link); outline-offset: 3px; }
    img { max-width: 100%; height: auto; }
    video {
      display: block; width: 100%; max-width: 768px; height: auto;
      aspect-ratio: auto 768 / 332; background: #101827; border-radius: 6px; margin-bottom: 24px;
    }
    code, pre { font-family: ui-monospace, Consolas, monospace; }
    code { font-size: .9em; background: var(--quiet); border-radius: 4px; padding: .12em .28em; }
    pre { background: var(--quiet); padding: 16px; border-radius: 6px; overflow-x: auto; }
    pre code { padding: 0; }
    blockquote { margin: 0; padding: 0 1em; border-left: 3px solid var(--line); color: var(--muted); }
    table { display: block; width: max-content; max-width: 100%; overflow-x: auto; border-collapse: collapse; }
    th, td { border: 1px solid var(--line); padding: .4em .7em; min-width: 6rem; }
    th { background: var(--quiet); }
  </style>
</head>
<body>
<main>
{content}</main>
</body>
</html>
"""


def target_url(value, assets):
    url = urlsplit(value)
    if url.scheme or url.netloc or not url.path:
        return value
    path = (ROOT / unquote(url.path)).resolve()
    if not path.is_relative_to(ROOT) or not path.exists():
        raise ValueError(f"README link does not resolve inside the repository: {value}")
    if path == ROOT / "README.md":
        return urlunsplit(("", "", "", url.query, url.fragment)) or "./"
    relative = path.relative_to(ROOT)
    if relative.parts[:2] in {("Docs", "images"), ("Docs", "videos")} and path.is_file():
        destination = path.relative_to(DOCS)
        assets[destination] = path
        return urlunsplit(("", "", quote(destination.as_posix(), safe="/"), url.query, url.fragment))
    kind = "tree" if path.is_dir() else "blob"
    dest = f"{REPOSITORY}/{kind}/main/{quote(relative.as_posix(), safe='/')}"
    return urlunsplit((*urlsplit(dest)[:3], url.query, url.fragment))


def video_open(match, assets):
    src = escape(target_url(match[1], assets), quote=True)
    width = re.search(r'\swidth="([1-9]\d*)"', match[0])
    height = re.search(r'\sheight="([1-9]\d*)"', match[0])
    if width and height:
        return (f'<video controls playsinline preload="none" width="{width[1]}" height="{height[1]}" '
                f'style="aspect-ratio: auto {width[1]} / {height[1]}" src="{src}">')
    return f'<video controls playsinline preload="none" width="768" height="332" src="{src}">'


def render(readme):
    # The repository README links to the site; the published page links back.
    readme = WEB_README_LINK.sub(f"**[GitHub 仓库]({REPOSITORY})**", readme, count=1)
    md = MarkdownIt("gfm-like", {"linkify": False})
    env = {}
    tokens = md.parse(readme, env)
    assets, headings = {}, Counter()
    for index, token in enumerate(tokens):
        if token.type == "heading_open":
            text = "".join(part.content for part in tokens[index + 1].children if part.type in {"text", "code_inline"})
            slug = re.sub(r"[^\w -]", "", text.lower()).replace(" ", "-")
            headings[slug] += 1
            token.attrSet("id", slug if headings[slug] == 1 else f"{slug}-{headings[slug] - 1}")
        elif token.type == "html_block":
            match = VIDEO_BLOCK.fullmatch(token.content.strip())
            if not match:
                raise ValueError("Unexpected HTML block in the README; review the site renderer before publishing it.")
            token.content = video_open(match, assets) + "</video>\n"
        elif token.type == "inline":
            for part in token.children:
                if part.type in {"link_open", "image"}:
                    attr = "href" if part.type == "link_open" else "src"
                    part.attrSet(attr, target_url(part.attrGet(attr), assets))
                elif part.type == "html_inline" and part.content != "</video>":
                    match = VIDEO_OPEN.fullmatch(part.content)
                    if not match:
                        raise ValueError("Unexpected inline HTML in the README.")
                    part.content = video_open(match, assets)
    return PAGE.replace("{content}", md.renderer.render(tokens, md.options, env)), assets


def build(output_dir):
    html, assets = render((ROOT / "README.md").read_text(encoding="utf-8"))
    output_dir.mkdir(parents=True, exist_ok=True)
    for relative, source in assets.items():
        target = output_dir / relative
        if target.resolve() != source:
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
    (output_dir / "index.html").write_text(html, encoding="utf-8", newline="\n")
    print(f"Rendered README with {len(assets)} media files: {output_dir / 'index.html'}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, default=DOCS)
    build(parser.parse_args().output_dir)
