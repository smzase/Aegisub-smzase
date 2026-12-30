import json
from pathlib import Path
import subprocess
import sys


source = Path(__file__).resolve().parents[1]
build, destination = map(Path, sys.argv[1:])
project = json.loads((build / 'meson-info/intro-projectinfo.json').read_text(encoding='utf-8'))
wx = next((p['name'] for p in project['subprojects'] if p['name'] in ('wxWidgets', 'wxWidgets-master')), None)
if wx:
    catalogs = source / 'subprojects' / wx / 'locale'
    aliases = {'fa': 'fa_IR', 'gl': 'gl_ES', 'ko': 'ko_KR'}
    for lang in (source / 'po/LINGUAS').read_text(encoding='utf-8').split():
        po = catalogs / (lang + '.po')
        if not po.is_file():
            po = catalogs / (aliases.get(lang, lang.split('_')[0]) + '.po')
        if po.is_file():
            target = destination / lang / 'LC_MESSAGES' / 'wxstd.mo'
            target.parent.mkdir(parents=True, exist_ok=True)
            subprocess.run(['msgfmt', '-o', target, po], check=True)
