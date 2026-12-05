#!/usr/bin/env python3
"""导出每个优化阶段，逐份验证并实际运行；统计是 IR 指令数，不冒充运行速度。"""
from pathlib import Path
import csv, json, os, subprocess
ROOT = Path(__file__).resolve().parent

def main():
    reports = []
    for name in ['phi_loop', 'sccp_branch', 'cse_dominance', 'licm', 'dead_after_return', 'tensor_matmul']:
        folder = ROOT / 'evidence_lab4' / 'demo' / name
        folder.mkdir(parents=True, exist_ok=True)
        source = ROOT / 'tests_lab4' / 'positive' / (name + '.sy')
        environment = dict(os.environ, LAB_DUMP_DIR=str(folder))
        subprocess.run([str(ROOT / 'bin/compiler'), '-llvm', '-O1', '-o', str(folder / 'optimized.ll'), str(source)],
                       check=True, env=environment, stdout=subprocess.DEVNULL)
        expected = source.with_suffix('.out').read_text().split()
        input_path = source.with_suffix('.in')
        stdin = input_path.read_bytes() if input_path.exists() else b''
        stages = list(csv.DictReader((folder / 'stats.csv').open()))
        for stage in stages:
            ir = folder / (stage['stage'] + '.ll')
            subprocess.run(['llvm-as', str(ir), '-o', '/dev/null'], check=True)
            executable = folder / 'demo.bin'
            subprocess.run(['clang', '-O0', '-Wno-override-module', str(ir), str(ROOT / 'lib/libsysy_x86.a'), '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], input=stdin, capture_output=True, timeout=10)
            actual = result.stdout.decode().split() + [str(result.returncode)]
            if actual != expected:
                raise AssertionError((name, stage['stage'], actual, expected))
            executable.unlink()
        reports.append(dict(example=name, stages_verified=len(stages), before=stages[0], after=stages[-1]))
        print('PASS', name, 'all', len(stages), 'stages', flush=True)
    (ROOT / 'evidence_lab4/demo/results.json').write_text(json.dumps(reports, indent=2))

if __name__ == '__main__':
    main()
