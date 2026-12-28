"""CPU 보고서(render-optimizer-report.txt)에 적힌 함수들을 어셈블리로 풀어 쓴다.

사용법: pip install capstone
        python tools/read_report.py <보고서> [함수 이름의 일부...]
이름을 주지 않으면 요약과 함수 목록만 보여 준다. 줄 앞의 숫자는 그 명령에서 찍힌 표본 수다.
"""
import base64
import re
import sys


def parse(path):
    summary, functions, tables, current, table = [], [], {}, None, None
    code = False
    for line in open(path, encoding="utf-8"):
        line = line.rstrip("\n")
        if line in ("[code]", "[called]", "[tables]", "[end]"):
            code = True
            current = table = None
        elif not code:
            summary.append(line)
        elif m := re.match(r"fn (\w+) (\d+) patched (\d+) (\S+)$", line):
            current = {"offset": int(m[1], 16), "size": int(m[2]), "patched": int(m[3]), "name": m[4], "hot": {}, "notes": {}}
            functions.append(current)
            table = None
        elif line.startswith("vtable "):
            table = tables.setdefault(line[7:], {})
        elif table is not None and " -> " in line:
            at, name = line.split(" -> ")
            table[int(at, 16)] = name
        elif current is None:
            pass
        elif line.startswith("code "):
            current["code"] = base64.b64decode(line[5:])
        elif line.startswith("hot"):
            current["hot"] = {int(a, 16): int(n) for a, n in (x.split(":") for x in line.split()[1:])}
        elif line:
            at, note = line.split(" ", 1)
            current["notes"].setdefault(int(at, 16), []).append(note)
    return "\n".join(summary), functions, tables


def disassemble(function, is64):
    import capstone

    if is64:
        engine = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    else:
        engine = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB)
    engine.skipdata = True
    for ins in engine.disasm(function["code"], function["offset"]):
        at = ins.address - function["offset"]
        hot = sum(function["hot"].get(at + i, 0) for i in range(ins.size))
        notes = "  ; " + " | ".join(function["notes"][at]) if at in function["notes"] else ""
        yield f"{hot or '':>7} {ins.address:8x} {ins.mnemonic:8} {ins.op_str}{notes}"


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sys.stdout.reconfigure(encoding="utf-8")
    summary, functions, tables = parse(sys.argv[1])
    is64 = "android64" in summary.lower()
    wanted = sys.argv[2:]
    if not wanted:
        print(summary)
        for f in functions:
            print(f"{sum(f['hot'].values()):7} {f['offset']:8x} {f['size']:6} {f['name']}")
        return
    for f in functions:
        if any(w in f["name"] or w == f"{f['offset']:x}" for w in wanted):
            print(f"\n== {f['name']}  +{f['offset']:x}  {f['size']} bytes")
            print("\n".join(disassemble(f, is64)))
    for name, slots in tables.items():
        if name in wanted:
            print(f"\n== {name}")
            for at, target in slots.items():
                # 객체는 표의 세 번째 칸을 가리킨다. 여기 적는 숫자가 코드에 나오는 숫자다.
                print(f"{at - (16 if is64 else 8):6x} {target}")


if __name__ == "__main__":
    main()
