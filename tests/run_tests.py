from pathlib import Path
import os, shutil, subprocess, tempfile
root=Path(__file__).resolve().parents[1]
cc=os.environ.get('CC') or shutil.which('clang') or shutil.which('gcc')
if not cc: raise SystemExit('Install a C compiler or set CC')
src=root/'src/core'
with tempfile.TemporaryDirectory() as tmp:
 for name in ('test_retry','test_gap','test_timer'):
  out=Path(tmp)/name
  cmd=[cc,'-std=c11','-Wall','-Wextra','-Werror','-I'+str(src),str(root/'tests'/ (name+'.c'))]
  if name!='test_timer':cmd += [str(src/n) for n in ('alignment.c','stream.c','window.c')]
  subprocess.run(cmd+['-o',str(out)],check=True)
  subprocess.run([str(out)],check=True)
print('All selected synthetic host tests passed.')
