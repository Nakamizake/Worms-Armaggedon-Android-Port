"""Add files to an APK made by aapt2 link: apk_zip.py <in.apk> <out.apk> <name=path>...
Native libraries are stored deflated (the manifest asks for them to be extracted);
assets/ are stored as they are, so the app reads them straight from the APK."""
import shutil
import sys
import zipfile

src, dst = sys.argv[1], sys.argv[2]
shutil.copyfile(src, dst)
with zipfile.ZipFile(dst, 'a', zipfile.ZIP_DEFLATED, allowZip64=True) as z:
    for arg in sys.argv[3:]:
        name, path = arg.split('=', 1)
        mode = zipfile.ZIP_STORED if name.startswith('assets/') else zipfile.ZIP_DEFLATED
        z.write(path, name, compress_type=mode)
