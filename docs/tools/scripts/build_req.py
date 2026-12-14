import markdown

src = r'D:\it\实习\电卫士\docs\03_Linux显控模块\md\需求确认文档.md'
out = r'D:\it\实习\电卫士\docs\03_Linux显控模块\html\需求确认文档.html'

with open(src, 'r', encoding='utf-8') as f:
    text = f.read()

body = markdown.markdown(text, extensions=['tables', 'fenced_code'])

html = f"""<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>七寸 Linux 显控模块・需求确认文档</title>
<style>
body{{font-family:-apple-system,"Microsoft YaHei",sans-serif;max-width:900px;margin:0 auto;padding:30px;line-height:1.7;color:#333}}
h1{{color:#1a3a5c;border-bottom:2px solid #1a3a5c;padding-bottom:10px}}
h2{{color:#1a3a5c;margin-top:35px;border-left:4px solid #1a3a5c;padding-left:10px}}
h3{{color:#334155}}
table{{border-collapse:collapse;width:100%;margin:15px 0}}
th,td{{border:1px solid #ddd;padding:8px 12px;text-align:left}}
th{{background:#f1f5f9}}
tr:nth-child(even){{background:#f8fafc}}
blockquote{{border-left:4px solid #94a3b8;margin:15px 0;padding:10px 20px;background:#f8fafc;color:#555}}
code{{background:#f1f5f9;padding:2px 6px;border-radius:3px}}
</style>
</head>
<body>
{body}
</body>
</html>"""

with open(out, 'w', encoding='utf-8') as f:
    f.write(html)

print('OK:', out)
