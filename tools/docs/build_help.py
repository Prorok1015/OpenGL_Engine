#!/usr/bin/env python3
"""The user guide (docs/editor, docs/guides) as the HTML pages the editor opens from Help, without a network (#2300).

  build_help.py --out <folder>   write the pages (the install step of the editor, Editor/CMakeLists.txt)
  build_help.py --check          links, anchors, pictures, every page in the contents (docs/editor/README.md), and a section of
                                 docs/editor/windows.md for every window
  build_help.py --self-test

Python's own library only: packages are built where nothing may be installed. It knows the Markdown the guides use and
refuses the rest by file and line, so a page never comes out half converted.
"""
import argparse
import html
import os
import re
import shutil
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SECTIONS = ("editor", "guides")
START = "editor/README.md"
WINDOWS = "editor/windows.md"
# A page of a branch is of another version than the package.
OF_A_BRANCH = re.compile(r"https://github\.com/Prorok1015/OpenGL_Engine/(blob|tree)/(?!v[0-9])")
PICTURES = {".png", ".jpg", ".jpeg"}

STYLE = """
:root { color-scheme: light dark; --line: #8884; --soft: #8882; --link: #2563c9; }
@media (prefers-color-scheme: dark) { :root { --link: #7fb0ff; } body { background: #1c1d20; color: #dcdde0; } }
body { font: 16px/1.55 system-ui, "Segoe UI", "Noto Sans", sans-serif; margin: 0 auto; max-width: 54rem; padding: 1rem 1.25rem 4rem; }
a { color: var(--link); }
h1, h2, h3, h4 { line-height: 1.25; margin: 1.8em 0 .5em; }
h1 { margin-top: .6em; }
h2 { border-bottom: 1px solid var(--line); padding-bottom: .2em; }
:target { background: #ffd54a40; }
img { max-width: 100%; height: auto; border: 1px solid var(--line); border-radius: 4px; }
code { background: var(--soft); border-radius: 3px; padding: .1em .3em; font: .9em ui-monospace, Consolas, "DejaVu Sans Mono", monospace; }
pre { background: var(--soft); border-radius: 6px; overflow-x: auto; padding: .8rem 1rem; }
pre code { background: none; padding: 0; }
.wide { overflow-x: auto; }
table { border-collapse: collapse; }
th, td { border: 1px solid var(--line); padding: .35rem .6rem; text-align: left; vertical-align: top; }
nav { border-bottom: 1px solid var(--line); padding-bottom: .5rem; }
"""


class Problem(Exception):
    pass


def slug(title):
    """The anchor GitHub gives a heading: the links of the guides are written for it."""
    text = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", title)
    text = re.sub(r"[^\w\- ]", "", text.strip().lower())
    return text.replace(" ", "-")


class Page:
    def __init__(self, name, text):
        self.name = name
        self.lines = text.split("\n")
        self.anchors = set()
        self.links = []  # (line, target, is a picture)
        self.windows = {}  # id of a window -> (title, anchor)
        self.title = name
        self.body = self.blocks(self.lines, 1)

    def fail(self, line, why):
        raise Problem(f"docs/{self.name}:{line}: {why}")

    def anchor_of(self, title):
        base = slug(title)
        anchor, copy = base, 0
        while anchor in self.anchors:
            copy += 1
            anchor = f"{base}-{copy}"
        self.anchors.add(anchor)
        return anchor

    def inline(self, text, line):
        kept = []

        def keep(piece):
            kept.append(piece)
            return f"\0{len(kept) - 1}\0"

        def code(found):
            return keep(f"<code>{html.escape(found.group(2).strip(), quote=False)}</code>")

        def link(found):
            picture, shown, target = found.group(1) == "!", found.group(2), found.group(3)
            self.links.append((line, target, picture))
            address = html.escape(self.address(target))
            if picture:
                return keep(f'<img src="{address}" alt="{html.escape(shown)}">')
            return keep(f'<a href="{address}">') + shown + keep("</a>")

        text = re.sub(r"(`+)(.+?)\1", code, text)
        text = re.sub(r"\\([\\`*_{}\[\]()#+\-.!|<>])", lambda found: keep(html.escape(found.group(1))), text)
        text = re.sub(r"(!?)\[([^\[\]]*)\]\(([^()\s]+)\)", link, text)
        if "](" in text:
            self.fail(line, "a link that is not [text](address)")
        if re.search(r"</?[a-zA-Z][^>]*>|<!--", text):
            self.fail(line, "raw HTML is not supported")
        text = html.escape(text, quote=False)
        text = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", text)
        text = re.sub(r"(?<![\w*])\*([^\s*][^*]*?)\*(?![\w*])", r"<em>\1</em>", text)
        if "**" in text:
            self.fail(line, "a ** without its pair")
        while "\0" in text:
            text = re.sub(r"\0(\d+)\0", lambda found: kept[int(found.group(1))], text)
        return text

    def address(self, target):
        if re.match(r"[a-z]+:", target) or target.startswith("#"):
            return target
        path, _, anchor = target.partition("#")
        if path.endswith(".md"):
            path = path[:-3] + ".html"
        return path + (f"#{anchor}" if anchor else "")

    def heading(self, level, text, line):
        window = re.search(r"\s*<!-- window: ([\w/]+) -->$", text)
        if window:
            text = text[:window.start()]
        anchor = self.anchor_of(text)
        if window:
            if window.group(1) in self.windows:
                self.fail(line, f"the window '{window.group(1)}' has a section already")
            self.windows[window.group(1)] = (text, anchor)
        if level == 1:
            self.title = text
        return f'<h{level} id="{anchor}">{self.inline(text, line)}</h{level}>'

    def table(self, rows, first):
        def cells(row, line):
            row = row.strip()
            if not row.endswith("|"):
                self.fail(line, "a table row without its last |")
            # A | inside code is part of the cell on neither side: GitHub wants it as \|.
            return [cell.strip() for cell in re.split(r"(?<!\\)\|", row[1:-1])]

        head = cells(rows[0], first)
        if len(rows) < 2 or not all(re.fullmatch(r":?-+:?", cell) for cell in cells(rows[1], first + 1)):
            self.fail(first, "a table without the line of dashes")
        out = ["<thead><tr>"] + [f"<th>{self.inline(cell, first)}</th>" for cell in head] + ["</tr></thead><tbody>"]
        for number, row in enumerate(rows[2:], first + 2):
            found = cells(row, number)
            if len(found) != len(head):
                self.fail(number, f"{len(found)} cells under {len(head)} headings")
            out += ["<tr>"] + [f"<td>{self.inline(cell, number)}</td>" for cell in found] + ["</tr>"]
        return '<div class="wide"><table>' + "".join(out) + "</tbody></table></div>"

    ITEM = re.compile(r"( *)([-*]|\d+\.) +(.*)")

    def list(self, lines, at, first):
        """The list that starts at lines[at]; returns its HTML and where it ends."""
        indent, mark, _ = self.ITEM.match(lines[at]).groups()
        ordered = mark[0].isdigit()
        out = []
        start = int(mark[:-1]) if ordered else 1
        while at < len(lines):
            found = self.ITEM.match(lines[at])
            if not found or found.group(1) != indent or found.group(2)[0].isdigit() != ordered:
                break
            inside = len(indent) + len(found.group(2)) + 1
            item, item_first = [found.group(3)], first + at
            at += 1
            while at < len(lines):
                line = lines[at]
                if not line.strip():
                    after = next((i for i in range(at, len(lines)) if lines[i].strip()), len(lines))
                    if after == len(lines) or len(lines[after]) - len(lines[after].lstrip()) < inside:
                        break
                    item.append("")
                elif len(line) - len(line.lstrip()) >= inside:
                    item.append(line[inside:])
                elif self.ITEM.match(line) or self.starts_block(line):
                    break
                elif item[-1]:
                    item.append(line.strip())
                else:
                    break
                at += 1
            body = self.blocks(item, item_first)
            # A one-paragraph item is no paragraph of its own.
            single = re.fullmatch(r"<p>((?:(?!</?p>).)*)</p>(.*)", body, re.S)
            out.append("<li>" + (single.group(1) + single.group(2) if single else body) + "</li>")
            blank = at
            while blank < len(lines) and not lines[blank].strip():
                blank += 1
            next_item = self.ITEM.match(lines[blank]) if blank < len(lines) else None
            if next_item and next_item.group(1) == indent and next_item.group(2)[0].isdigit() == ordered:
                at = blank
        tag = "ol" if ordered else "ul"
        begins = f' start="{start}"' if ordered and start != 1 else ""
        return f"<{tag}{begins}>" + "".join(out) + f"</{tag}>", at

    @staticmethod
    def starts_block(line):
        return bool(re.match(r"#{1,6} |```|\||> ?|---+$", line.lstrip() if line.startswith("```") else line))

    def blocks(self, lines, first):
        out, at = [], 0
        while at < len(lines):
            line, number = lines[at], first + at
            if not line.strip():
                at += 1
            elif line.startswith("```"):
                end = next((i for i in range(at + 1, len(lines)) if lines[i].strip() == "```"), None)
                if end is None:
                    self.fail(number, "a code block that does not end")
                out.append("<pre><code>" + html.escape("\n".join(lines[at + 1:end]), quote=False) + "</code></pre>")
                at = end + 1
            elif found := re.match(r"(#{1,6}) +(.+?)\s*$", line):
                out.append(self.heading(len(found.group(1)), found.group(2), number))
                at += 1
            elif line.startswith("|"):
                end = at
                while end < len(lines) and lines[end].startswith("|"):
                    end += 1
                out.append(self.table(lines[at:end], number))
                at = end
            elif line.startswith(">"):
                end = at
                while end < len(lines) and lines[end].startswith(">"):
                    end += 1
                out.append("<blockquote>" + self.blocks([re.sub(r"^> ?", "", quoted) for quoted in lines[at:end]], number) + "</blockquote>")
                at = end
            elif re.fullmatch(r"---+\s*", line):
                out.append("<hr>")
                at += 1
            elif self.ITEM.match(line):
                made, at = self.list(lines, at, first)
                out.append(made)
            elif line.startswith("    "):
                self.fail(number, "a code block by indent: use ```")
            else:
                end = at
                while end < len(lines) and lines[end].strip() and (end == at or not (self.starts_block(lines[end]) or self.ITEM.match(lines[end]))):
                    end += 1
                out.append("<p>" + "\n".join(self.inline(text, first + i) for i, text in enumerate(lines[at:end], at)) + "</p>")
                at = end
        return "\n".join(out)


def read_pages(docs):
    pages = {}
    for section in SECTIONS:
        for file in sorted((docs / section).rglob("*.md")):
            name = file.relative_to(docs).as_posix()
            pages[name] = Page(name, file.read_text(encoding="utf-8").replace("\r\n", "\n"))
    return pages


def link_problems(docs, pages):
    out = []
    for page in pages.values():
        for line, target, picture in page.links:
            where = f"docs/{page.name}:{line}"
            if re.match(r"[a-z]+:", target):
                if picture:
                    out.append(f"{where}: the picture {target} needs a network")
                elif OF_A_BRANCH.match(target):
                    out.append(f"{where}: {target} is a page of a branch, another version than the package")
                continue
            path, _, anchor = target.partition("#")
            full = Path(os.path.normpath((docs / page.name).parent / path)) if path else docs / page.name
            name = Path(os.path.relpath(full, docs)).as_posix()
            if not name.startswith(tuple(f"{section}/" for section in SECTIONS)):
                out.append(f"{where}: {target} leads out of the user guide")
            elif not full.is_file():
                out.append(f"{where}: {target} does not exist")
            elif picture and full.suffix.lower() not in PICTURES:
                out.append(f"{where}: {target} is not a picture ({', '.join(sorted(PICTURES))})")
            elif not picture and name not in pages:
                out.append(f"{where}: {target} is not a page")
            elif anchor and anchor not in pages[name].anchors:
                out.append(f"{where}: {target}: no such heading")
    return out


def contents_problems(pages):
    if START not in pages:
        return [f"docs/{START} is missing: Help opens it"]
    listed = {os.path.normpath(os.path.join(os.path.dirname(START), target.partition("#")[0])).replace("\\", "/")
              for _, target, _ in pages[START].links}
    return [f"docs/{START}: no link to docs/{name}" for name in pages if name != START and name not in listed]


def windows_of_the_editor(code):
    """Id -> title of every window with a fixed id: what the panel_base constructors get. A window of a document has an id made
    at run time and none here."""
    out = {}
    for file in sorted(code.rglob("*.cpp")):
        text = file.read_text(encoding="utf-8")
        for given in re.findall(r":\s*panel_base\(((?:[^()]|\([^()]*\))*)\)", text):
            literal = re.fullmatch(r'\s*"([^"]+)"\s*,\s*"([^"]+)"\s*', given)
            if literal:
                out[literal.group(1)] = literal.group(2)
            elif re.fullmatch(r"\s*k_id\s*,\s*k_title\s*", given):
                near = text + (file.with_suffix(".h").read_text(encoding="utf-8") if file.with_suffix(".h").exists() else "")
                named = [re.search(rf'\b{name}\s*=\s*"([^"]+)"', near) for name in ("k_id", "k_title")]
                if not all(named):
                    raise Problem(f"{file}: cannot read k_id and k_title of the window")
                out[named[0].group(1)] = named[1].group(1)
            elif re.search(r'^\s*"|\bk_', given):
                raise Problem(f"{file}: cannot read the id of the window in panel_base({given})")
    return out


def window_problems(pages, windows):
    described = pages[WINDOWS].windows if WINDOWS in pages else {}
    out = []
    for name, title in sorted(windows.items()):
        if name not in described:
            out.append(f"docs/{WINDOWS}: no section for the window '{title}': add '### {title} <!-- window: {name} -->'")
        elif described[name][0] != title:
            out.append(f"docs/{WINDOWS}: the window '{name}' is called '{title}', its section '{described[name][0]}'")
    out += [f"docs/{WINDOWS}: the editor has no window '{name}'" for name in sorted(described) if name not in windows]
    return out


def write_page(file, title, body, home):
    file.parent.mkdir(parents=True, exist_ok=True)
    head = f'<!DOCTYPE html>\n<html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">'
    file.write_text(f'{head}<title>{html.escape(title)}</title><link rel="stylesheet" href="{home}help.css"></head>\n<body>'
                    f'<nav><a href="{home}editor/README.html">Оглавление</a> · <a href="{home}editor/windows.html">Окна</a></nav>\n'
                    f"{body}\n</body></html>\n", encoding="utf-8", newline="\n")


def write_jump(file, target):
    """A system opens a file, not a place in it: this one leads there."""
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(f'<!DOCTYPE html>\n<html lang="ru"><head><meta charset="utf-8"><meta http-equiv="refresh" content="0; url={target}">'
                    f'<title>Snake</title></head><body><a href="{target}">{target}</a></body></html>\n', encoding="utf-8", newline="\n")


def build(docs, out):
    pages = read_pages(docs)
    problems = link_problems(docs, pages)
    if problems:
        raise Problem("\n".join(problems))
    if out.exists():
        # The pages of the last build go; a folder that is not one is somebody's.
        if any(out.iterdir()) and not (out / "help.css").is_file():
            raise Problem(f"{out} is not empty and holds no help built before")
        shutil.rmtree(out)
    for page in pages.values():
        write_page(out / (page.name[:-3] + ".html"), page.title, page.body, "../" * page.name.count("/"))
        for _, target, picture in page.links:
            if picture:
                source = Path(os.path.normpath((docs / page.name).parent / target))
                copy = out / os.path.relpath(source, docs)
                copy.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, copy)
    (out / "help.css").write_text(STYLE.lstrip(), encoding="utf-8", newline="\n")
    write_jump(out / "index.html", START[:-3] + ".html")
    for name, (_, anchor) in pages[WINDOWS].windows.items():
        write_jump(out / "window" / f"{name}.html", f"../{WINDOWS[:-3]}.html#{anchor}")
    return len(pages)


def check(repo):
    try:
        pages = read_pages(repo / "docs")
        problems = link_problems(repo / "docs", pages)
        problems += window_problems(pages, windows_of_the_editor(repo / "Editor" / "code"))
        problems += contents_problems(pages)
    except Problem as error:
        problems = [str(error)]
    for problem in problems:
        print(f"::error::{problem}" if os.environ.get("GITHUB_ACTIONS") else problem, file=sys.stderr)
    if not problems:
        print(f"the user guide is whole: {len(pages)} pages, {len(pages[WINDOWS].windows)} windows")
    return 1 if problems else 0


def self_test():
    def page(text, name="guides/a.md"):
        return Page(name, text)

    def refused(text, why):
        try:
            page(text)
        except Problem as error:
            assert why in str(error), error
            return
        raise AssertionError(f"not refused: {text!r}")

    assert slug("Где логи?") == "где-логи"
    assert slug("3. Своя модель") == "3-своя-модель"
    assert slug("Как прочитать `crash.log`") == "как-прочитать-crashlog"
    assert page("# A\n\n## B\n\n## B").anchors == {"a", "b", "b-1"}
    assert page("a **b** `c<d>` *e* 2*3").body == "<p>a <strong>b</strong> <code>c&lt;d&gt;</code> <em>e</em> 2*3</p>"
    assert page("`**x**` and **`y`**").body == "<p><code>**x**</code> and <strong><code>y</code></strong></p>"
    assert page("[b](b.md#c) [e](https://e.org)").body == '<p><a href="b.html#c">b</a> <a href="https://e.org">e</a></p>'
    assert page("`[x](nowhere.md)`\n\n```cpp\nauto f = [&](int x) {};\n// [y](../out.md)\n```").links == []
    assert page("![p](images/p.jpg)").body == '<p><img src="images/p.jpg" alt="p"></p>'
    assert page("- a\n- b\n  c\n\n  ```\n  x\n  ```\n- d\n\ne").body == (
        "<ul><li>a</li><li>b\nc\n<pre><code>x</code></pre></li><li>d</li></ul>\n<p>e</p>")
    assert page("1. a\n   - b\n\n2. c").body == "<ol><li>a\n<ul><li>b</li></ul></li><li>c</li></ol>"
    assert "<td><code>a|b</code></td>" not in page("| x |\n|---|\n| `ab` |").body
    assert page("| x | y |\n|---|---|\n| 1 | 2 |").body.count("<td>") == 2
    assert page("```cpp\na < b\n# c\n```").body == "<pre><code>a &lt; b\n# c</code></pre>"
    assert page("### W <!-- window: w -->").windows == {"w": ("W", "w")}
    refused("<b>x</b>", "raw HTML")
    refused("**x", "without its pair")
    refused('[x](b.md "title")', "a link that is not")
    refused("```\nx", "does not end")
    refused("| x | y |\n|---|---|\n| 1 |", "1 cells under 2")
    refused("### W <!-- window: w -->\n### V <!-- window: w -->", "has a section already")

    with tempfile.TemporaryDirectory() as folder:
        docs, out = Path(folder) / "docs", Path(folder) / "out"
        for name, text in {
            START: "# Help\n\n[w](windows.md#game-view) [a](../guides/a.md)",
            WINDOWS: "# Windows\n\n### Game view <!-- window: game_view -->",
            "guides/a.md": "# A\n\n![p](images/p.png)",
            "guides/images/p.png": "x",
        }.items():
            (docs / name).parent.mkdir(parents=True, exist_ok=True)
            (docs / name).write_text(text, encoding="utf-8")
        assert build(docs, out) == 3
        assert "url=../editor/windows.html#game-view" in (out / "window/game_view.html").read_text(encoding="utf-8")
        assert (out / "guides/images/p.png").exists() and (out / "index.html").exists()
        pages = read_pages(docs)
        assert contents_problems(pages) == []
        assert contents_problems({**pages, "guides/b.md": page("# B")}) == [f"docs/{START}: no link to docs/guides/b.md"]
        assert "is missing" in contents_problems({})[0]
        assert window_problems(pages, {"game_view": "Game view"}) == []
        assert "no section for the window 'Git'" in window_problems(pages, {"game_view": "Game view", "git": "Git"})[0]
        assert "is called 'Game'" in window_problems(pages, {"game_view": "Game"})[0]
        assert "has no window 'game_view'" in window_problems(pages, {})[0]
        of_repository = "https://github.com/Prorok1015/OpenGL_Engine/blob/"
        for text, expected in (
            (f"[x](#a) [y](../editor/windows.md#game-view) [z]({of_repository}v0.4.0/docs/x.md)", None),
            ("[x](b.md)", "b.md does not exist"),
            ("[x](images/)", "does not exist"),
            ("![x](images/q.png)", "does not exist"),
            ("[x](images/p.png)", "is not a page"),
            ("[x](../editor/windows.md#z)", "no such heading"),
            ("[x](#z)", "no such heading"),
            ("![x](https://p.org/p.png)", "network"),
            ("[x](../releases/)", "leads out"),
            ("[x](../../README.md)", "leads out"),
            ("[x](/etc/passwd)", "leads out"),
            (f"[x]({of_repository}main/docs/x.md)", "page of a branch"),
        ):
            (docs / "guides/a.md").write_text(f"# A\n\n{text}", encoding="utf-8")
            found = link_problems(docs, read_pages(docs))
            assert len(found) == (1 if expected else 0) and (not expected or expected in found[0]), (text, found)

        code = Path(folder) / "code"
        code.mkdir()
        (code / "a.cpp").write_text('a::a() : panel_base("a", "A"), m_x(1) {}\nb::b(int id) : panel_base(name(id), title(id)) {}', encoding="utf-8")
        (code / "c.cpp").write_text("c::c()\n\t: panel_base(k_id, k_title)\n{}", encoding="utf-8")
        (code / "c.h").write_text('constexpr const char* k_id = "c";\nconstexpr const char* k_title = "C";', encoding="utf-8")
        assert windows_of_the_editor(code) == {"a": "A", "c": "C"}
        (code / "c.h").write_text("", encoding="utf-8")
        try:
            windows_of_the_editor(code)
        except Problem:
            pass
        else:
            raise AssertionError("a window that cannot be read is let through")
    print("self-test passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    what = parser.add_mutually_exclusive_group(required=True)
    what.add_argument("--out", type=Path)
    what.add_argument("--check", action="store_true")
    what.add_argument("--self-test", action="store_true")
    parser.add_argument("--repo", type=Path, default=REPO)
    options = parser.parse_args()
    if options.self_test:
        self_test()
        return 0
    if options.check:
        return check(options.repo)
    try:
        print(f"{build(options.repo / 'docs', options.out)} pages of help: {options.out}")
    except Problem as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
