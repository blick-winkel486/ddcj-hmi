"""共享 Markdown → HTML 渲染器（无第三方依赖）。

支持：h1~h4、表格（首行升 th）、代码块、引用、有序/无序列表、行内 **粗体** 与 `代码`。
用法：
    from md2html import render, page
    body, toc = render(open(src, encoding="utf-8").read())
    open(out, "w", encoding="utf-8").write(page(TITLE, body, toc, cover))
"""
import re
import html


def inline(s: str) -> str:
    """先转义再套行内标记，避免 ** 与 ` 被当成正文渲染出来。"""
    s = html.escape(s)
    s = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", s)
    s = re.sub(r"`(.+?)`", r"<code>\1</code>", s)
    return s


def render(raw: str, toc_h1: bool = False):
    lines = raw.split("\n")
    out = []
    toc = []
    in_code = False
    used = {}

    def anchor_of(txt):
        a = re.sub(r"[^\w一-鿿-]", "", txt)
        n = used.get(a, 0)
        used[a] = n + 1
        return a if n == 0 else f"{a}-{n}"

    for ln in lines:
        if ln.strip().startswith("```"):
            out.append('<pre class="code">' if not in_code else "</pre>")
            in_code = not in_code
            continue
        if in_code:
            out.append(html.escape(ln))
            continue

        m = re.match(r"^(#{1,4})\s+(.*)", ln)
        if m:
            lvl = len(m.group(1))
            txt = m.group(2).strip()
            anchor = anchor_of(txt)
            if lvl == 1:
                out.append(f'<h1 id="{anchor}">{inline(txt)}</h1>')
                if toc_h1:
                    toc.append(f'<li class="part"><a href="#{anchor}">{inline(txt)}</a></li>')
            else:
                out.append(f'<h{lvl} id="{anchor}">{inline(txt)}</h{lvl}>')
                if lvl == 2:
                    toc.append(f'<li><a href="#{anchor}">{inline(txt)}</a></li>')
            continue

        if re.match(r"^\|.*\|$", ln):
            cells = [c.replace("\\|", "|").strip() for c in re.split(r"(?<!\\)\|", ln.strip().strip("|"))]
            if all(set(c) <= {"-", " ", ":"} for c in cells) and any(c for c in cells):
                continue
            out.append("<tr>" + "".join(f"<td>{inline(c)}</td>" for c in cells) + "</tr>")
            continue

        if ln.strip() == "":
            continue

        if ln.startswith("> "):
            out.append(f"<blockquote>{inline(ln[2:])}</blockquote>")
            continue

        if re.match(r"^\s*[-*]\s+", ln):
            out.append(f"<li>{inline(ln.strip()[2:].strip())}</li>")
            continue

        if re.match(r"^\s*\d+\.\s+", ln):
            out.append(f"<li class='ol'>{inline(re.sub(r'^\s*\d+\.\s+', '', ln))}</li>")
            continue

        out.append(f"<p>{inline(ln)}</p>")

    # 连续 <tr> 包成 table，首行升为表头
    body_lines, buf = [], []

    def flush(b):
        if not b:
            return
        rows = "".join(b)
        rows = re.sub(
            r"<tr>(.*?)</tr>",
            lambda m: "<tr>" + re.sub(r"<td>(.*?)</td>", r"<th>\1</th>", m.group(1)) + "</tr>",
            rows,
            count=1,
        )
        body_lines.append("<table>" + rows + "</table>")

    for line in out:
        if line.startswith("<tr>"):
            buf.append(line)
        else:
            flush(buf)
            buf = []
            body_lines.append(line)
    flush(buf)

    # 连续 <li> 包成 <ul>
    packed, lbuf = [], []
    for line in body_lines:
        if line.startswith("<li"):
            lbuf.append(line)
        else:
            if lbuf:
                packed.append("<ul>" + "".join(lbuf) + "</ul>")
                lbuf = []
            packed.append(line)
    if lbuf:
        packed.append("<ul>" + "".join(lbuf) + "</ul>")

    return "\n".join(packed), toc


CSS = """
*{box-sizing:border-box}
body{font-family:-apple-system,'Segoe UI','Microsoft YaHei',sans-serif;color:#1f2329;line-height:1.7;margin:0}
.cover{background:linear-gradient(135deg,#1b3a5b,#2e6da4);color:#fff;padding:64px 56px;margin-bottom:0}
.cover .kicker{letter-spacing:3px;opacity:.8;font-size:13px}
.cover h1{font-size:32px;margin:12px 0 8px;border:none;color:#fff}
.cover .sub{opacity:.9;font-size:15px}
.cover .meta{opacity:.7;font-size:13px;margin-top:18px}
.layout{display:flex;align-items:flex-start}
.toc{position:sticky;top:0;width:250px;min-width:250px;height:100vh;overflow:auto;padding:28px 18px;background:#f6f8fa;border-right:1px solid #e6e9ed}
.toc h4{font-size:12px;color:#8a94a6;letter-spacing:1px;margin:0 0 10px}
.toc ul{list-style:none;margin:0;padding:0;font-size:13px}
.toc li{margin:6px 0}
.toc li.part{margin:14px 0 4px;font-weight:700;border-top:1px solid #e6e9ed;padding-top:10px}
.toc li.part:first-child{border-top:none;padding-top:0}
.toc a{color:#3a4558;text-decoration:none}
.toc a:hover{color:#2e6da4}
.content{flex:1;padding:40px 56px;max-width:1080px}
h1{font-size:27px;border-bottom:3px solid #2e6da4;padding-bottom:10px;scroll-margin-top:16px}
h2{font-size:21px;margin-top:42px;color:#1b3a5b;border-left:4px solid #2e6da4;padding-left:12px;scroll-margin-top:16px}
h3{font-size:17px;margin-top:28px;color:#2e6da4}
h4{font-size:15px;margin-top:20px;color:#2c3e50}
table{border-collapse:collapse;width:100%;margin:16px 0;font-size:13.5px}
th,td{border:1px solid #dde3ea;padding:8px 11px;text-align:left;vertical-align:top}
th{background:#eef3f8;font-weight:600;color:#1b3a5b}
tr:nth-child(even) td{background:#fafbfc}
pre.code{background:#1e2733;color:#d6e2f0;padding:16px 18px;border-radius:8px;overflow:auto;font-size:12.5px;line-height:1.55;font-family:'SFMono-Regular',Consolas,monospace}
blockquote{background:#fff8e6;border-left:4px solid #f0b400;padding:10px 16px;margin:14px 0;color:#6b5a18;font-size:14px}
ul{margin:10px 0;padding-left:24px}
li{margin:5px 0}
p{margin:10px 0}
code{background:#eef1f4;padding:1px 5px;border-radius:4px;font-size:13px;font-family:'SFMono-Regular',Consolas,monospace}
strong{color:#1b3a5b}
@media print{body{font-size:11px}.toc{display:none}.cover{page-break-after:always}.content{padding:0;max-width:none}h2{page-break-before:auto}}
"""


def page(title: str, body: str, toc, cover_kicker="", cover_sub="", cover_meta=""):
    return f"""<!doctype html><html lang="zh"><head><meta charset="utf-8"><title>{html.escape(title)}</title>
<style>{CSS}</style></head><body>
<div class="cover"><div class="kicker">{html.escape(cover_kicker)}</div>
<h1>{html.escape(title)}</h1><div class="sub">{html.escape(cover_sub)}</div>
<div class="meta">{html.escape(cover_meta)}</div></div>
<div class="layout"><nav class="toc"><h4>目录</h4><ul>{''.join(toc)}</ul></nav>
<div class="content">{body}</div></div></body></html>"""
