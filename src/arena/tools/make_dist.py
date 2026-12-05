"""配布物を dist/ に組み立てる: python -I tools/make_dist.py
dist/Arena_JP.zip（GOG 版）と dist/Arena_JP_Steam.zip（Steam 版）を作る（DLL は dll/out、訳は test/arenajp の物を使う）
zip の一番上は DOSBox のフォルダ（GOG 版は DOSBOX、Steam 版は DOSBox-0.74）と説明書なので、
ゲームのフォルダにそのまま展開すればよい"""
import os, shutil, zipfile, glob

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
os.chdir(ROOT)
NAME = 'アリーナ日本語化MOD'
README = '日本語化MOD_はじめにお読みください.txt'
OUT = os.path.join('dist', NAME)
SRC = 'test/arenajp'

# GOG 版は DOSBOX、Steam 版は DOSBox-0.74 のフォルダに入れる（中身は同じ）
for DB, ZIP in (('DOSBOX', 'Arena_JP.zip'), ('DOSBox-0.74', 'Arena_JP_Steam.zip')):
    if os.path.exists(OUT):
        shutil.rmtree(OUT)
    os.makedirs(os.path.join(OUT, DB, 'ARENAJP', 'data'))
    shutil.copyfile('dll/out/winmm.dll', os.path.join(OUT, DB, 'winmm.dll'))
    for f in ['exe_ja.bin', 'dict.bin', 'inf.bin', 'spells.bin', 'pics.bin', 'names.bin', 'jpfont8.bin', 'jpfont16.bin']:
        shutil.copyfile(os.path.join(SRC, f), os.path.join(OUT, DB, 'ARENAJP', f))
    for p in sorted(glob.glob(os.path.join(SRC, 'data', '*'))):
        shutil.copyfile(p, os.path.join(OUT, DB, 'ARENAJP', 'data', os.path.basename(p)))
    # 設定（配布用は Enable だけ）
    with open(os.path.join(OUT, DB, 'ARENAJP', 'arenajp.ini'), 'wb') as f:
        f.write(b'[Main]\r\nEnable=1\r\n')
    # 説明書（メモ帳で読めるよう BOM 付き UTF-8、改行は CRLF）。{DB} は入れる先のフォルダ名
    txt = open('dist_src/はじめにお読みください.txt', encoding='utf-8').read().replace('\r\n', '\n').replace('{DB}', DB)
    with open(os.path.join(OUT, README), 'wb') as f:
        f.write(b'\xef\xbb\xbf' + txt.replace('\n', '\r\n').encode('utf-8'))

    zp = os.path.join('dist', ZIP)
    with zipfile.ZipFile(zp, 'w', zipfile.ZIP_DEFLATED) as z:
        for base, dirs, files in os.walk(OUT):
            dirs.sort()
            for fn in sorted(files):
                p = os.path.join(base, fn)
                z.write(p, os.path.relpath(p, OUT).replace(os.sep, '/'))
    for i in zipfile.ZipFile(zp).infolist():
        if '/data/' not in i.filename: print(f'{i.file_size:9d}  {i.filename}')
    print(zp, os.path.getsize(zp), 'バイト')
