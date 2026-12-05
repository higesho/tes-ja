# 配布物を作る: dist/Daggerfall_JP.zip（GOG 版、DOSBOX/winmm.dll）と
# dist/Daggerfall_JP_Steam.zip（Steam 版、DOSBox-0.74/winmm.dll）。中身は同じで、DLL を入れる先のフォルダだけが違う
import os, zipfile, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
JP = os.path.join(HERE, '..')
dll = os.path.join(JP, 'dll', 'winmm.dll')
readme = os.path.join(JP, 'dist_src', '日本語化MOD_はじめにお読みください.txt')
os.makedirs(os.path.join(JP, 'dist'), exist_ok=True)
for DB, ZIP in (('DOSBOX', 'Daggerfall_JP.zip'), ('DOSBox-0.74', 'Daggerfall_JP_Steam.zip')):
    out = os.path.join(JP, 'dist', ZIP)
    # 説明書の {DB} は入れる先のフォルダ名（元の文書は BOM なし UTF-8・CRLF のまま）
    txt = open(readme, 'rb').read().decode('utf-8').replace('{DB}', DB)
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('日本語化MOD_はじめにお読みください.txt', txt.encode('utf-8'))
        z.write(dll, DB + '/winmm.dll')
    print(ZIP, os.path.getsize(out), hashlib.md5(open(out, 'rb').read()).hexdigest())
print('winmm.dll', os.path.getsize(dll), hashlib.md5(open(dll, 'rb').read()).hexdigest())
