from pathlib import Path
import hashlib, json, shutil, subprocess, sys
root=Path(__file__).resolve().parent
game=Path(sys.argv[1]).resolve(strict=True)
sdk=game/'thirdparty/rexglue-sdk'
def git(repo,*args):
    return subprocess.check_output(['git','-C',str(repo),*args]).decode().strip()
for repo,rev in ((game,'efd4a5cf087fe2a33a0b4f2d07dae55aadde499d'),(sdk,'1b149f17543898d47ed6ccde1ad7b6ce35ac72b4')):
    if git(repo,'rev-parse','HEAD')!=rev or git(repo,'status','--porcelain','--ignore-submodules=all'):
        sys.exit('Use a clean checkout of the specified revision at '+str(repo))
plan=[]
for key,h in json.loads((root/'inventory.json').read_text()).items():
    side,name=key.split('/',1)
    target={'game':game,'sdk':sdk}[side]
    dest=(target/name).resolve()
    src=(root/key).resolve()
    if not dest.is_relative_to(target.resolve()) or not src.is_relative_to(root) or hashlib.sha256(src.read_bytes()).hexdigest()!=h:
        sys.exit('Unexpected file or hash for '+key)
    if dest.exists() and not git(target,'ls-files','--',name):
        sys.exit('Refusing to overwrite an untracked file at '+str(dest))
    plan.append((src,dest))
for src,dest in plan:
    dest.parent.mkdir(parents=True,exist_ok=True)
    shutil.copyfile(src,dest)
print('Overlay applied. Generate the output shaders before compiling.')
