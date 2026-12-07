"""Add files to an APK made by aapt2 link: apk_zip.py <in.apk> <out.apk> <name=path>...
Everything is stored deflated: native libraries (the manifest asks for them to be
extracted) and assets (a bundled game.tar is streamed through the inflater when
unpacked, and deflated it stays under file-size limits for sending)."""
import shutil
import sys
import zipfile

src, dst = sys.argv[1], sys.argv[2]
shutil.copyfile(src, dst)
with zipfile.ZipFile(dst, 'a', zipfile.ZIP_DEFLATED, compresslevel=6, allowZip64=True) as z:
    for arg in sys.argv[3:]:
        name, path = arg.split('=', 1)
        z.write(path, name)
