#!/usr/bin/env python3
"""答辩演示：打印源码，现场编译 O0/O1，校验 IR，再比较输出和退出码。

只在 evidence_lab4/defense/ 下写演示产物，不修改编译器、原测试或旧日志。
运行例：python3 tools/defense_demo.py --case mem2reg
"""
from pathlib import Path
import argparse
import json
import os
import shlex
import subprocess

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "evidence_lab4" / "defense"

# 每个手册例子同时给出预期输出或预期诊断，避免只展示“程序能运行”。
GLOBAL = "2 3 0 6 7 " + "0 " * 7 + "7 8 11 " + "0 " * 45
LOCAL = "2 3 0 1 " + "0 " * 56
MANUAL = [
    ("q1_global", "int a[5][4][3] = {{{2,3},6,7},7,8,11};\n"
     "int main(){ putarray(60,a); return 0; }\n", "60: " + GLOBAL, "", None),
    ("q2_overflow", "int a[5][4][3] = {{{2,3},6,7,5,4,3,2,11,2,4,5},7,8,11};\n"
     "int main(){return 0;}\n", "", "", "too many initializer elements"),
    ("q3_scope", "int a=1;\nint main(){int a=2; {int a=3; putint(a);} putint(a); return 0;}\n",
     "32", "", None),
    ("q3_undefined", "int main(){putint(missing); return 0;}\n", "", "", "undefined variable"),
    ("q3_const", "int main(){const int a=5; a=6; return 0;}\n", "", "", "cannot assign to const"),
    ("q4_cast", "int main(){const int a=5; int b=a+3.5+!a; putint(b); return 0;}\n", "8", "", None),
    ("q5_local", "int main(){int a[5][4][3]={{{2,3},1}}; putarray(60,a); return 0;}\n",
     "60: " + LOCAL, "", None),
    ("q6_constant_zero", "int main(){int a=getint(); return a/(5-4-1);}\n",
     "", "", "integer division by constant zero"),
    ("q6_dynamic", "int main(){int d=getint(); putint(10/d); return 0;}\n", "5", "2\n", None),
    ("q6_float", "int main(){putfloat(1.0/0.0); return 0;}\n", "inf", "", None),
    ("q7_count", "int main(){putint(); return 0;}\n", "", "", "argument count mismatch"),
    ("q7_array", "int main(){float a[2]={1,2}; putarray(2,a); return 0;}\n",
     "", "", "array/tensor parameter type mismatch"),
    ("q8_short_circuit", "int g;\nint touch(){g=g+1; return 1;}\n"
     "int main(){if(0&&touch()){} if(1||touch()){} putint(g); return 0;}\n", "0", "", None),
]

# 优化例子直接使用工程已有的 SysY 文件；阶段快照由编译器本身生成。
EXAMPLES = {
    "mem2reg": "phi_loop", "sccp": "sccp_branch", "cse": "cse_dominance",
    "licm": "licm", "cleanup": "dead_after_return", "tensor": "tensor_matmul",
}


def command(args, **kwargs):
    """显式展示真正执行的命令；每一步超时，出错时保留输出。"""
    print("$ " + shlex.join([str(x) for x in args]), flush=True)
    return subprocess.run([str(x) for x in args], capture_output=True, text=True,
                          timeout=60, cwd=ROOT, **kwargs)


def check(result):
    """命令失败就停止，不把失败样例打印成通过。"""
    if result.returncode:
        raise RuntimeError(result.stdout + result.stderr)


def demonstrate(name, source, expected, stdin="", error=None, stages=False):
    """一个例子运行两个优化等级，并把源码、IR、实际结果分别保存。"""
    folder = OUT / name
    folder.mkdir(parents=True, exist_ok=True)
    print("\n===== " + name + " =====\n" + source.read_text(), flush=True)
    records = []
    for level in (0, 1):
        ir = folder / f"O{level}.ll"
        env = dict(os.environ)
        # 防止终端残留的环境变量把快照写入别人的目录。
        env.pop("LAB_DUMP_DIR", None)
        if stages and level == 1:
            env["LAB_DUMP_DIR"] = str(folder / "stages")
        compiled = command([ROOT / "bin/compiler", "-llvm", f"-O{level}", "-o", ir, source], env=env)
        (folder / f"O{level}.compile.txt").write_text(compiled.stdout + compiled.stderr)
        if error:
            assert compiled.returncode != 0 and error in compiled.stdout + compiled.stderr, compiled
            print("PASS: 按预期拒绝；" + error, flush=True)
            records.append({"level": level, "status": "PASS", "diagnostic": error})
            continue
        check(compiled)
        check(command(["llvm-as", ir, "-o", "/dev/null"]))
        exe = folder / f"O{level}.bin"
        # clang 的 -O0 仅负责链接执行，不用其优化替代本工程的优化。
        check(command(["clang", "-O0", "-Wno-override-module", ir, ROOT / "lib/libsysy_x86.a", "-o", exe]))
        result = command([exe], input=stdin)
        actual = {"stdout": result.stdout, "stderr": result.stderr, "returncode": result.returncode}
        (folder / f"O{level}.run.json").write_text(json.dumps(actual, ensure_ascii=False, indent=2))
        assert result.stdout.split() == expected.split() and result.returncode == 0, actual
        print(f"PASS O{level}: stdout={result.stdout.strip()!r}; exit={result.returncode}", flush=True)
        records.append({"level": level, "status": "PASS", **actual})
    return {"name": name, "source": str(source), "checks": records}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=["manual", *EXAMPLES, "all"], default="mem2reg")
    options = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    reports = []
    if options.case in ("manual", "all"):
        sources = OUT / "manual_sources"
        sources.mkdir(exist_ok=True)
        for name, text, expected, stdin, error in MANUAL:
            source = sources / (name + ".sy")
            source.write_text(text)
            reports.append(demonstrate(name, source, expected, stdin, error))
    for key, name in EXAMPLES.items():
        if options.case not in (key, "all"):
            continue
        source = ROOT / "tests_lab4/positive" / (name + ".sy")
        expected = source.with_suffix(".out").read_text().split()
        assert expected[-1] == "0", "本演示例子的预期退出码必须为 0"
        input_file = source.with_suffix(".in")
        stdin = input_file.read_text() if input_file.exists() else ""
        reports.append(demonstrate(name, source, " ".join(expected[:-1]), stdin, stages=True))
    (OUT / (options.case + "_results.json")).write_text(json.dumps(reports, ensure_ascii=False, indent=2))
    print(f"\n完成：{len(reports)} 个例子 × O0/O1；结果保存在 {OUT}", flush=True)


if __name__ == "__main__":
    main()
