"""Build the offline Windows x64 viewer installer from the Release SDK."""

import argparse
from datetime import date
from importlib.metadata import distribution
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[3]
SDK = ROOT / 'sdk/session'
BUILD = ROOT / 'build/Release'
APP = 'VaporViewSessionViewer'


def build(args):
    if sys.platform != 'win32' or struct.calcsize('P') != 8:
        raise SystemExit('Build with Windows x64 Python (including tkinter).')
    version = re.search(r'^VERSION = "([\d.]+)"', (SDK / 'viewer/session_viewer.py').read_text('utf-8'), re.M)[1]
    notice = (BUILD / 'sdk/session/QtRuntimeNotice.md').read_text('utf-8')
    if args.qt_source.name not in notice or not args.qt_source.name.endswith('.tar.xz'):
        raise SystemExit('Supply the matching unmodified Qt Base source archive named in QtRuntimeNotice.md.')
    qt_cmake = re.search(r'^Qt6_DIR:PATH=(.+)$', (BUILD / 'CMakeCache.txt').read_text('utf-8'), re.M)[1]
    qt_bin = Path(qt_cmake).parents[2] / 'bin'
    icon = ROOT / 'resources/VaproViewLOGO/VaporViewLOGO_black.ico'
    name = f'{APP}-{version}-Windows-x64-Setup.exe'
    with TemporaryDirectory(prefix='viewer-package-', dir=BUILD) as tmp:
        stage = Path(tmp)
        component = stage / 'packages/com.vaporview.sessionviewer'
        meta = component / 'meta'
        meta.mkdir(parents=True)
        subprocess.run([sys.executable, '-m', 'PyInstaller', '--noconfirm', '--noupx', '--windowed',
                        '--onedir', '--name', APP, '--icon', str(icon), '--paths', str(SDK / 'python'),
                        '--specpath', str(stage), '--workpath', str(stage / 'work'), '--distpath', str(stage / 'dist'),
                        str(SDK / 'viewer/session_viewer.py')], cwd=stage, check=True)
        data = component / 'data'
        (stage / 'dist' / APP).rename(data)
        dlls = data / 'bin'
        dlls.mkdir()
        shutil.copy2(BUILD / 'vaporview_session_sdk.dll', dlls)
        shutil.copy2(qt_bin / 'Qt6Core.dll', dlls)
        for path in ('msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'):
            if not (args.crt / path).is_file():
                raise SystemExit(f'Missing x64 MSVC redistributable: {path}')
        for path in args.crt.glob('*.dll'):
            shutil.copy2(path, dlls)
        licenses = data / 'licenses'
        licenses.mkdir()
        shutil.copy2(ROOT / 'LICENSE', licenses / 'VaporView-GPL-3.0.txt')
        shutil.copy2(SDK / 'licenses/LGPL-3.0.txt', licenses)
        shutil.copy2(Path(sys.base_prefix) / 'LICENSE.txt', licenses / 'Python.txt')
        pyinstaller_license = next(p.locate() for p in distribution('pyinstaller').files if p.name == 'COPYING.txt')
        shutil.copy2(pyinstaller_license, licenses / 'PyInstaller.txt')
        shutil.copytree(args.binarycreator.resolve().parents[1] / 'Licenses', licenses / 'QtInstallerFramework')
        shutil.copy2(args.qt_source, licenses)
        (licenses / 'QtRuntimeNotice.md').write_text(notice.replace('`qtcore/`', f'同目录的 `{args.qt_source.name}` 源码包'), encoding='utf-8')
        (stage / 'config.xml').write_text(f'''<Installer>
<Name>VaporView Session Viewer</Name><Version>{version}</Version><Title>VaporView Session 查看器</Title>
<Publisher>VaporView</Publisher><StartMenuDir>VaporView Session Viewer</StartMenuDir>
<TargetDir>@HomeDir@/AppData/Local/Programs/{APP}</TargetDir><RemoveTargetDir>false</RemoveTargetDir>
<AllowNonAsciiCharacters>true</AllowNonAsciiCharacters><AllowSpaceInPath>true</AllowSpaceInPath>
<InstallerApplicationIcon>viewer</InstallerApplicationIcon></Installer>''', encoding='utf-8')
        shutil.copy2(icon, stage / 'viewer.ico')
        (meta / 'package.xml').write_text(f'''<Package><DisplayName>VaporView Session 查看器</DisplayName>
<Description>Python 图形查看器及 Session SDK 运行库</Description><Version>{version}</Version>
<ReleaseDate>{date.today().isoformat()}</ReleaseDate><Default>true</Default><Script>install.qs</Script></Package>''', encoding='utf-8')
        (meta / 'install.qs').write_text(f'''function Component() {{}}
Component.prototype.createOperations = function() {{
    component.createOperations();
    component.addOperation("CreateShortcut", "@TargetDir@/{APP}.exe", "@StartMenuDir@/VaporView Session Viewer.lnk", "workingDirectory=@TargetDir@");
}}''', encoding='utf-8')
        subprocess.run([args.binarycreator.resolve(), '--offline-only', '-c', stage / 'config.xml', '-p', stage / 'packages', stage / name], cwd=stage, check=True)
        (stage / name).replace(BUILD / name)
    print(BUILD / name)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binarycreator', type=Path, required=True, help='Qt IFW binarycreator.exe')
    parser.add_argument('--crt', type=Path, required=True, help='MSVC redistributable x64/Microsoft.VC143.CRT directory')
    parser.add_argument('--qt-source', type=Path, required=True, help='Matching Qt Base source archive')
    build(parser.parse_args())
