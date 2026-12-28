#!/usr/bin/env python3
"""hooks.txt 의 모든 함수가 GD 2.2091에서 실제로 후킹 가능한지 바인딩으로 확인한다.

사용법: verify_hooks.py <bindings 저장소> <geode SDK 저장소> [llvm-nm]
 - GD 함수    : 'win 0x...' 오프셋이 있어야 한다 (inline / 누락이면 실패)
 - cocos 함수 : win 오프셋이 있거나, 클래스에 link(win)이 있고 libcocos2d.lib가 export 해야 한다
 - 안드로이드 : SDK의 libcocos2dcpp.so (32/64비트) 심볼 목록에 있어야 한다
"""
import pathlib
import re
import subprocess
import sys

here = pathlib.Path(__file__).parent
bindings = pathlib.Path(sys.argv[1]) / "bindings" / "2.2091"
sdk = pathlib.Path(sys.argv[2])
nm = sys.argv[3] if len(sys.argv) > 3 else "llvm-nm"

norm = lambda s: re.sub(r"\s+", " ", s).strip()

exports = set(subprocess.run(
    [nm, "--just-symbol-name", str(sdk / "loader/include/link/win64/libcocos2d.lib")],
    capture_output=True, text=True).stdout.split())
if not exports:
    sys.exit("libcocos2d.lib 심볼을 읽지 못했습니다 (llvm-nm 경로를 확인하세요)")

android = {
    bits: set(re.findall(rb"_ZN[\w]+", (sdk / f"loader/include/link/android{bits}/libcocos2dcpp.so").read_bytes()))
    for bits in (32, 64)
}


def android_symbol(cls, sig):
    """두 아키텍처 모두에 있는 심볼 이름. 인자 형식은 단순한 것만 끝까지 대조한다."""
    fn = re.search(r"(\w+)\(", sig)[1]
    args = re.search(r"\((.*)\)", sig)[1]
    tail = {"": "v", "float": "f", "float dt": "f", "unsigned int, unsigned int": "jj"}.get(args)
    prefix = "_ZN" + "".join(f"{len(p)}{p}" for p in [*cls.split("::"), fn]) + "E" + (tail or "")
    found = [{s for s in android[b] if (s == prefix.encode() if tail else s.startswith(prefix.encode()))} for b in (32, 64)]
    return prefix if all(found) else None


funcs = {}  # (class, signature) -> (rest, linked)
for name in ("GeometryDash.bro", "Cocos2d.bro"):
    cls, attr, linked = None, "", False
    for line in (bindings / name).read_text(encoding="utf-8").splitlines():
        if m := re.match(r"class\s+([\w:]+)", line):
            cls, linked = m[1], bool(re.search(r"link\([^)]*\bwin\b", attr))
        elif line.startswith("}"):
            cls = None
        elif cls and (m := re.match(r"\s+([^/\[].*?\))\s*(?:const)?\s*(=.*|;|\{.*)$", line)):
            funcs[cls, norm(m[1])] = (m[2], linked)
        attr = line if line.startswith("[[") else ""

failed = 0
for line in (here / "hooks.txt").read_text(encoding="utf-8").splitlines():
    if not line.strip() or line.startswith("#"):
        continue
    group, platform, cls, sig = (norm(p) for p in line.split("|"))
    fn = re.search(r"(\w+)\(", sig)[1]
    results = {}
    if platform in ("all", "win"):
        where = None
        if (cls, sig) in funcs:
            rest, linked = funcs[cls, sig]
            if m := re.search(r"win (0x[0-9a-f]+)", rest):
                where = m[1]
            elif linked:
                # 오버로드는 인자 개수까지 구분: unsigned int 의 맹글링은 I
                args = re.search(r"\((.*)\)", sig)[1]
                tail = {"": "XXZ", "float": "XM@Z", "unsigned int, unsigned int": "XII@Z"}.get(args)
                pre = f"?{fn}@{cls.removeprefix('cocos2d::')}@cocos2d@@"
                where = "export" if any(s.startswith(pre) and tail and s.endswith(tail) for s in exports) else None
        results["win"] = where
    if platform in ("all", "android"):
        results["android"] = android_symbol(cls, sig) and (cls, sig) in funcs and "symbol"
    ok = all(results.values())
    failed += not ok
    detail = "  ".join(f"{k}={v or '없음'}" for k, v in results.items())
    print(f"{'OK  ' if ok else 'FAIL'} {group:8}{cls + '::' + fn:48} {detail}")
print(f"\n실패 {failed}개")
sys.exit(failed > 0)
