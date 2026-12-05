#!/usr/bin/env python3
"""现场按组测试：basic / advanced 使用教师原脚本，tensor 包含自编和补充的张量用例。

例：python3 tools/check_live.py basic
本次为 Lab3 检验，默认使用 O0，只运行类型检查和 IR 生成；--opt 1 留作后续优化实验。
"""
from pathlib import Path
import argparse
import datetime
import fcntl
import json
import os
import re
import resource
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
import run_regression as regression


def teacher(group, level, folder):
    """运行不改动的教师 test.py，记录完整终端输出并检查最终通过数。"""
    command = [sys.executable, '-u', 'test.py', '--group', group, '--stage', 'llvm', '--opt', str(level)]
    print('\n执行教师原脚本：' + ' '.join(command), flush=True)
    begin = time.monotonic()
    # test.py 的所有样例共用 tmp.o/tmp.bin，必须串行运行两个组。
    child = subprocess.Popen(command, cwd=ROOT, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, bufsize=1,
                             preexec_fn=regression.stack_limit)
    lines = []
    with (folder / (group + '.log')).open('w', encoding='utf-8') as log:
        for line in child.stdout:
            # 原脚本有颜色和覆盖当前行的控制码；保存干净的纯文本。
            clean = re.sub(r'\x1b\[[0-9;]*[A-Za-z]', '', line)
            print(clean, end='', flush=True)
            log.write(clean)
            lines.append(clean)
    returncode = child.wait()
    matches = re.findall(r'Passed:\s*(\d+)\s*/\s*(\d+)', ''.join(lines))
    passed, total = map(int, matches[-1]) if matches else (0, 0)
    # 原脚本没有在用例失败时设置非零退出码，必须另外核对 Passed 行。
    success = returncode == 0 and total > 0 and passed == total
    result = dict(group=group, opt=level, status='PASS' if success else 'FAIL',
                  passed=passed, total=total, seconds=round(time.monotonic()-begin, 1))
    print(f'\n{group}: {result["status"]} {passed}/{total}，耗时 {result["seconds"]} 秒', flush=True)
    return result


def tensor(level, folder):
    """张量功能比较输出及退出码，错误样例要求编译器主动拒绝。"""
    output = folder / 'tensor'
    output.mkdir()
    for source in ('sylib', 'runtime_state'):
        subprocess.run(['clang', '-O0', '-c', str(ROOT/'lib'/(source+'.c')),
                        '-o', str(output/(source+'.o'))], check=True, timeout=30)
    records = []
    begin = time.monotonic()
    # 补充样例保持原文件名和原内容，单独存放，并与自编样例一起执行。
    provided = sorted((ROOT/'tests_lab4/provided_tensor').glob('*.sy'))
    positives = sorted((ROOT/'tests_lab4/positive').glob('tensor_*.sy')) + provided
    negatives = sorted((ROOT/'tests_lab4/negative').glob('tensor_*.sy'))
    if not positives or not negatives:
        raise RuntimeError('未找到完整的张量样例，不能报告测试通过')
    with (folder/'tensor.log').open('w', encoding='utf-8') as log:
        for source in positives:
            # 复用已验证的编译→llvm-as→链接→执行→结果对照流程，独立保存本次结果。
            record = regression.test_one((source, level, output))
            records.append(record)
            origin = '补充功能' if source in provided else '功能'
            line = f'{record["status"]} [{origin}] {source.name}'
            print(line, flush=True)
            log.write(line+'\n')
        for source in negatives:
            result = regression.run(['bin/compiler', '-llvm', f'-O{level}',
                                     '-o', str(output/(source.stem+'.ll')), str(source)], timeout=30)
            diagnostic = result.stderr.decode(errors='replace')
            # 只把带语义诊断的正常拒绝算作通过，崩溃或其他失败不算通过。
            rejected = result.returncode > 0 and 'Semantic/IR error:' in diagnostic
            record = dict(source=str(source.relative_to(ROOT)), level=level,
                          status='PASS' if rejected else 'FAIL', diagnostic=diagnostic)
            records.append(record)
            line = f'{record["status"]} [应拒绝] {source.name}'
            print(line, flush=True)
            log.write(line+'\n'+diagnostic+'\n')
    (output/'results.json').write_text(json.dumps(records, ensure_ascii=False, indent=2), encoding='utf-8')
    passed = sum(r['status']=='PASS' for r in records)
    total = len(records)
    summary = dict(group='Tensor', opt=level, status='PASS' if passed==total else 'FAIL',
                   passed=passed, total=total, positive=len(positives), negative=len(negatives),
                   provided=len(provided),
                   seconds=round(time.monotonic()-begin, 1))
    print(f'\n张量: {summary["status"]} {passed}/{total} '
          f'({len(positives)} 个功能 + {len(negatives)} 个错误诊断)，耗时 {summary["seconds"]} 秒', flush=True)
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('group', nargs='?', choices=['basic', 'advanced', 'tensor', 'all'])
    # Lab3 答辩默认关闭 Lab4 优化，避免演示内容超出本次检验范围。
    parser.add_argument('--opt', type=int, choices=[0,1], default=0)
    args = parser.parse_args()
    if not args.group:
        print('1 基础   2 进阶   3 张量   4 全部')
        answer = input('输入数字并回车：').strip()
        if answer not in ('1','2','3','4'):
            parser.error('请输入 1、2、3 或 4')
        args.group = {'1':'basic','2':'advanced','3':'tensor','4':'all'}[answer]
    os.chdir(ROOT)
    logs = ROOT/'evidence_lab4/live_checks'
    logs.mkdir(parents=True, exist_ok=True)
    # 防止两个终端同时运行此入口，争用教师脚本固定的临时文件。
    with (logs/'.lock').open('a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            parser.error('已有现场测试正在运行，请等待它结束后再启动下一组')
        folder = logs/(datetime.datetime.now().strftime('%Y%m%d_%H%M%S_%f')+'_'+args.group+f'_O{args.opt}')
        folder.mkdir()
        print(f'工程：{ROOT}\n等级：O{args.opt}\n本次日志：{folder}', flush=True)
        subprocess.run(['make','-j4'], cwd=ROOT, check=True)
        reports = []
        for group in (['basic','advanced','tensor'] if args.group=='all' else [args.group]):
            report = tensor(args.opt, folder) if group=='tensor' else teacher(group.title(), args.opt, folder)
            reports.append(report)
        (folder/'summary.json').write_text(json.dumps(reports, ensure_ascii=False, indent=2), encoding='utf-8')
        print('\n========== 本次汇总 ==========', flush=True)
        for r in reports:
            print(f'{r["group"]}: {r["status"]} {r["passed"]}/{r["total"]}', flush=True)
        print(f'日志已保存：{folder}', flush=True)
        return int(any(r['status']!='PASS' for r in reports))


if __name__ == '__main__':
    raise SystemExit(main())
