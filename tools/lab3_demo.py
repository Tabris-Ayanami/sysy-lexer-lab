#!/usr/bin/env python3
"""Lab3 专用单程序演示，固定 O0：源码 -> IR -> 校验 -> 链接 -> 执行。

用法：python3 tools/lab3_demo.py overview / tensor / errors / all
所有产物保存在 evidence_lab3/demo/，不会执行 Lab4 优化。
"""
from pathlib import Path
import argparse
import json
import shlex
import subprocess

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT/'evidence_lab3/demo'


def run(args):
    """打印真实命令并设置超时，让现场操作与讲义中的步骤一致。"""
    print('$ ' + shlex.join([str(x) for x in args]), flush=True)
    result = subprocess.run([str(x) for x in args], cwd=ROOT, text=True,
                            capture_output=True, timeout=60)
    return result


def require_success(result):
    """任一步失败就停止，避免继续展示无效程序。"""
    if result.returncode:
        raise RuntimeError(result.stdout+result.stderr)


def demonstrate(source, error=False):
    """合法程序核对输出和退出码；错误程序必须产生语义诊断。"""
    name = source.stem
    ir = OUT/(name+'.ll')
    print('\n=== '+name+' ===', flush=True)
    result = run([ROOT/'bin/compiler','-llvm','-O0','-o',ir,source])
    (OUT/(name+'.compile.txt')).write_text(result.stdout+result.stderr, encoding='utf-8')
    if error:
        print(result.stderr, end='', flush=True)
        assert result.returncode > 0 and 'Semantic/IR error:' in result.stderr, result
        print('PASS：编译器正确拒绝了这个错误程序。', flush=True)
        return dict(source=str(source), status='PASS', diagnostic=result.stderr)
    require_success(result)
    require_success(run(['llvm-as',ir,'-o','/dev/null']))
    exe = OUT/(name+'.bin')
    require_success(run(['clang','-O0','-Wno-override-module',ir,
                         ROOT/'lib/libsysy_x86.a','-o',exe]))
    result = run([exe])
    expected = source.with_suffix('.out').read_text().split()
    assert result.stdout.split()+[str(result.returncode)] == expected, result
    print(f'PASS：stdout={result.stdout.strip()!r}，退出码={result.returncode}', flush=True)
    print(f'请在编辑器打开 IR：{ir}', flush=True)
    record = dict(source=str(source), status='PASS', stdout=result.stdout, returncode=result.returncode)
    (OUT/(name+'.run.json')).write_text(json.dumps(record,ensure_ascii=False,indent=2), encoding='utf-8')
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('case', nargs='?', default='all', choices=['overview','tensor','errors','all'])
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    require_success(run(['make','-j4']))
    reports = []
    if args.case in ('overview','all'):
        reports.append(demonstrate(ROOT/'tests_lab3_demo/overview.sy'))
    if args.case in ('tensor','all'):
        reports.append(demonstrate(ROOT/'tests_lab4/provided_tensor/111_tensor_comprehensive.sy'))
    if args.case in ('errors','all'):
        reports.append(demonstrate(ROOT/'testcase/semant/undef1.sy',error=True))
        reports.append(demonstrate(ROOT/'tests_lab4/negative/tensor_matmul_shape.sy',error=True))
    (OUT/(args.case+'_results.json')).write_text(json.dumps(reports,ensure_ascii=False,indent=2),encoding='utf-8')


if __name__ == '__main__':
    main()
