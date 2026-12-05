#!/usr/bin/env python3
"""独立复验：不改教师测试，比较程序输出和退出码，Clang 只负责编译/链接 IR。"""
from pathlib import Path
import argparse, concurrent.futures, json, resource, subprocess, time

ROOT = Path(__file__).resolve().parent

def run(command, **kwargs):
    """每一步设超时，出错后保留输出，避免测试卡死且无从定位。"""
    return subprocess.run(command, cwd=ROOT, capture_output=True, **kwargs)

def stack_limit():
    # 教师大数组用例需要较大栈；仅影响测试子进程。
    resource.setrlimit(resource.RLIMIT_STACK, (256 * 1024 * 1024, resource.RLIM_INFINITY))

def test_one(item):
    source, level, directory = item
    name = str(source.relative_to(ROOT)).replace('/', '__') + f'.O{level}'
    ir, exe = directory / (name + '.ll'), directory / (name + '.bin')
    record = dict(source=str(source.relative_to(ROOT)), level=level)
    start = time.monotonic()
    try:
        compile_result = run(['bin/compiler', '-llvm', f'-O{level}', '-o', str(ir), str(source)], timeout=60)
        record['compiler_stderr'] = compile_result.stderr.decode(errors='replace')
        if compile_result.returncode:
            record['status'] = 'COMPILE_FAIL'
            return record
        # 不使用 opt 或 clang -O1，避免把 LLVM 自带优化算成我们实现的效果。
        verify = run(['llvm-as', str(ir), '-o', '/dev/null'], timeout=30)
        if verify.returncode:
            record.update(status='IR_INVALID', error=verify.stderr.decode(errors='replace'))
            return record
        link = run(['clang', '-O0', '-Wno-override-module', str(ir), str(directory / 'sylib.o'), str(directory / 'runtime_state.o'), '-o', str(exe)], timeout=60)
        if link.returncode:
            record.update(status='LINK_FAIL', error=link.stderr.decode(errors='replace'))
            return record
        inp = source.with_suffix('.in')
        result = run([str(exe)], input=inp.read_bytes() if inp.exists() else b'', timeout=20, preexec_fn=stack_limit)
        actual = result.stdout.decode(errors='replace')
        if actual and not actual.endswith('\n'):
            actual += '\n'
        actual += str(result.returncode) + '\n'
        expected = source.with_suffix('.out').read_text()
        record.update(status='PASS' if actual.split() == expected.split() else 'WRONG_ANSWER',
                      expected=expected if actual.split() != expected.split() else '',
                      actual=actual if actual.split() != expected.split() else '')
        (directory / (name + '.actual.txt')).write_text(actual)
    except subprocess.TimeoutExpired as error:
        record.update(status='TIMEOUT', command=error.cmd)
    finally:
        record['seconds'] = round(time.monotonic() - start, 3)
        if exe.exists():
            exe.unlink()
    return record

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--suite', default='functional', choices=['functional', 'optimize', 'custom', 'semant'])
    ap.add_argument('--levels', default='0,1')
    ap.add_argument('--filter', default='')
    args = ap.parse_args()
    directory = ROOT / 'evidence_lab4' / args.suite
    directory.mkdir(parents=True, exist_ok=True)
    if args.suite == 'custom':
        sources = sorted((ROOT / 'tests_lab4' / 'positive').glob('*.sy'))
        # 用户补充的综合张量样例原样保存，也纳入以后进行的完整功能回归。
        sources += sorted((ROOT / 'tests_lab4' / 'provided_tensor').glob('*.sy'))
    else:
        sources = sorted((ROOT / 'testcase' / args.suite).rglob('*.sy'))
    sources = [s for s in sources if args.filter in str(s)]
    records = []
    if args.suite == 'semant':
        sources += sorted((ROOT / 'tests_lab4' / 'negative').glob('*.sy'))
        for source in sources:
            result = run(['bin/compiler', '-llvm', '-o', '/tmp/negative.ll', str(source)], timeout=30)
            record = dict(source=str(source.relative_to(ROOT)), status='PASS' if result.returncode == 1 and b'Semantic/IR error:' in result.stderr else 'UNEXPECTED_RESULT',
                          diagnostic=result.stderr.decode(errors='replace'))
            records.append(record)
            print(record['status'], record['source'], flush=True)
    else:
        build = run(['clang', '-O0', '-c', 'lib/sylib.c', '-o', str(directory / 'sylib.o')], timeout=30)
        if build.returncode:
            raise RuntimeError(build.stderr.decode())
        state = run(['clang', '-O0', '-c', 'lib/runtime_state.c', '-o', str(directory / 'runtime_state.o')], timeout=30)
        if state.returncode:
            raise RuntimeError(state.stderr.decode())
        jobs = [(s, int(level), directory) for s in sources for level in args.levels.split(',')]
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            for record in pool.map(test_one, jobs):
                records.append(record)
                print(record['status'], 'O'+str(record['level']), record['source'], flush=True)
    (directory / 'results.json').write_text(json.dumps(records, indent=2, ensure_ascii=False))
    passed = sum(r['status'] == 'PASS' for r in records)
    print(f'RESULT {passed}/{len(records)}', flush=True)
    return int(passed != len(records))

if __name__ == '__main__':
    raise SystemExit(main())
