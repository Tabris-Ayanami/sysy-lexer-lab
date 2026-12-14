"""在工程根目录 make 后运行 python3 tests_lab5/check.py，需将交叉编译器和 QEMU 加入 PATH。"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


# 李易洲2414107
def check(source, level, work):
    """生成 RV64 汇编、链接课程库并实际运行，同时检查标准输出和退出码。"""
    assembly = work / "program.s"
    program = work / "program"
    subprocess.run([ROOT / "bin/compiler", source, "-S", level, "-o", assembly],
                   check=True, capture_output=True, timeout=60)
    subprocess.run(["riscv64-unknown-elf-gcc", assembly, "-o", program, "-static",
                    "-mcmodel=medany", "-Wl,--no-relax,-Ttext=0x90000000",
                    ROOT / "lib/libsysy_riscv.a"], check=True, capture_output=True, timeout=60)

    # .out 的最后一行是退出码。运行库会把计时信息写到 stderr，不属于程序输出。
    stdin = source.with_suffix(".in")
    result = subprocess.run(["qemu-riscv64", program], capture_output=True, timeout=60,
                            input=stdin.read_bytes() if stdin.exists() else b"")
    actual = result.stdout.decode().splitlines() + [str(result.returncode)]
    expected = source.with_suffix(".out").read_text().splitlines()
    if actual != expected:
        print(source.name, "expected", expected, "got", actual)
        return False
    return True


# 李易洲2414107
def main():
    """复用已有样例和标准答案。全部中间文件写入临时目录，避免覆盖教师脚本的文件。"""
    cases = []
    for folder in ["tests_lab5", "tests_lab4/positive", "tests_lab4/provided_tensor",
                   "tests_lab3_demo", "testcase/optimize"]:
        cases.extend(sorted((ROOT / folder).rglob("*.sy")))

    passed = 0
    with tempfile.TemporaryDirectory() as directory:
        for level in ["-O0", "-O1"]:
            for source in cases:
                try:
                    success = check(source, level, Path(directory))
                except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                    print(error, (error.stderr or b"").decode(errors="replace"))
                    success = False
                print("PASS" if success else "FAIL", level, source.name, flush=True)
                passed += int(success)
    print(f"RV64 {passed}/{len(cases) * 2}")
    return int(passed != len(cases) * 2)


if __name__ == "__main__":
    raise SystemExit(main())
