# -*- coding: utf-8 -*-
"""Route B 桥接助手：向本地 easyeda-bridge (49620) 发 /execute，返回解析结果。
用法:
  python bridge_exec.py 'JS代码'           # 直接传代码
  python bridge_exec.py @code.js            # 从文件读代码
"""
import sys, json, urllib.request

PORT = 49620
URL = "http://127.0.0.1:%d/execute" % PORT
OP = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def run(code, timeout=180):
    body = json.dumps({"code": code}).encode("utf-8")
    req = urllib.request.Request(URL, data=body,
                                 headers={"Content-Type": "application/json"})
    try:
        raw = urllib.request.urlopen(req, timeout=timeout).read().decode("utf-8")
    except Exception as e:
        return {"EXC": str(e)[:200]}
    try:
        return json.loads(raw)
    except Exception as e:
        return {"RAW": raw[:600], "PARSE_EXC": str(e)[:120]}


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("usage: bridge_exec.py '<js>' | @file.js")
        sys.exit(1)
    code = sys.argv[1]
    if code.startswith("@"):
        code = open(code[1:], encoding="utf-8").read()
    res = run(code)
    print(json.dumps(res, ensure_ascii=False))
