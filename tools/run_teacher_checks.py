#!/usr/bin/env python3
"""原教师脚本保持不变，临时把 clang-15 命令转发给本机 Clang 18。"""
from pathlib import Path
import os,re,subprocess,tempfile

root=Path(__file__).resolve().parents[1]
(root/'test_output').mkdir(exist_ok=True)
# 临时工具放 Linux 文件系统，避免 Windows 文件 ACL 导致脚本无法执行。
with tempfile.TemporaryDirectory(prefix='compiler_lab4_toolchain_') as folder:
    shim=Path(folder)/'clang-15'
    shim.write_text('#!/bin/sh\nexec clang "$@"\n')
    shim.chmod(0o700)
    environment=dict(os.environ,PATH=folder+os.pathsep+os.environ['PATH'])
    result=subprocess.run(['python3','optimize_test.py'],cwd=root,env=environment,capture_output=True,text=True,timeout=120)
    output=result.stdout+result.stderr
    plain=re.sub(r'\x1b\[[0-9;]*m','',output)
    (root/'evidence_lab4/teacher_optimize.log').write_text('Toolchain compatibility: clang-15 -> installed Clang 18\n'+plain)
    print(plain)
    failed=result.returncode or any(word in plain for word in ['Failed','Error','Wrong Answer','Execced'])
    raise SystemExit(int(bool(failed)))
