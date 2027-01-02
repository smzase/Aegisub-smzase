"""Generate the same weekly Aegisub version for every Meson target."""

import os
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path


WEEKLY_TAG = re.compile(r'v?([0-9]{2}w(?:0[1-9]|[1-4][0-9]|5[0-4]))([a-z]+)')
LAST_SVN = '16cd907fe7482cb54a7374cd28b8501f138116be'


def weekly_version(day, exact_tags, releases):
    # Week 01 includes January 1, then a new week starts each Monday.
    jan1 = day.replace(month=1, day=1)
    week = ((day - jan1).days + jan1.weekday()) // 7 + 1
    prefix = f'{day:%y}w{week:02d}'
    tagged = [m.group(1) + m.group(2) for tag in exact_tags
              if (m := WEEKLY_TAG.fullmatch(tag))]
    if tagged:
        return max(tagged, key=lambda tag: (tag[:5], len(tag), tag))

    # Increment published versions only. Rebuilding a working tree is stable.
    last = 0
    for tag in releases:
        match = WEEKLY_TAG.fullmatch(tag)
        if match and match.group(1) == prefix:
            number = 0
            for letter in match.group(2):
                number = number * 26 + ord(letter) - ord('a') + 1
            last = max(last, number)
    number = last + 1
    suffix = ''
    while number:
        number, digit = divmod(number - 1, 26)
        suffix = chr(ord('a') + digit) + suffix
    return prefix + suffix


def write_if_changed(path, content):
    if not path.exists() or path.read_text(encoding='utf-8') != content:
        path.write_text(content, encoding='utf-8')
        return True
    return False


def generate(build, source):
    def git(*args):
        return subprocess.check_output(['git', '-C', str(source), *args],
                                       encoding='utf-8').strip()

    header = build / 'git_version.h'
    now = datetime.now().astimezone()
    if 'SOURCE_DATE_EPOCH' in os.environ:
        now = datetime.fromtimestamp(int(os.environ['SOURCE_DATE_EPOCH']), timezone.utc)

    if (source / '.git').exists():
        tags = git('tag', '--points-at', 'HEAD').splitlines()
        prefix = f'{now:%y}w'
        releases = git('tag', '--merged', 'HEAD', '--list', prefix + '*', 'v' + prefix + '*')
        version = weekly_version(now.date(), tags, releases.splitlines())
        tagged = any(WEEKLY_TAG.fullmatch(tag) or re.fullmatch(r'v?\d+\.\d+\.\d+', tag)
                     for tag in tags)
        revision = 0
        if subprocess.call(['git', '-C', str(source), 'cat-file', '-e', LAST_SVN],
                           stderr=subprocess.DEVNULL) == 0:
            revision = 6962 + int(git('rev-list', '--count', LAST_SVN + '..HEAD'))

        # Windows needs numeric installer and resource versions, and upgrades
        # of existing user profiles still depend on the numeric revision.
        project = (source / 'meson.build').read_text(encoding='utf-8')
        numeric = re.search(r"^\s*version: '([0-9.]+)'", project, re.MULTILINE).group(1)
        content = f'''#define BUILD_GIT_VERSION_NUMBER {revision}
#define BUILD_GIT_VERSION_STRING "{version}"
#define TAGGED_RELEASE {int(tagged)}
#define INSTALLER_VERSION "{numeric}"
#define RESOURCE_BASE_VERSION {numeric.replace('.', ', ')}
'''
    else:
        # Source archives carry the version from meson dist.
        cached = source / 'git_version.h'
        content = (cached if cached.exists() else header).read_text(encoding='utf-8-sig')
        version = re.search(r'#define BUILD_GIT_VERSION_STRING "([^"]+)"', content).group(1)

    build.mkdir(parents=True, exist_ok=True)
    bundle_script = build / 'osx-bundle.sed'
    if write_if_changed(header, content) or not bundle_script.exists():
        write_if_changed(bundle_script, f'''s/@PLIST_VERSION@/{version}/g
s/@PLIST_BUILD_DATE@/{now:%Y-%m-%d %H:%M %z}/g
/ *@LOCALIZATIONS@/ {{
  r languages
  d
}}
''')


if __name__ == '__main__':
    build_dir, source_dir, *args = sys.argv[1:]
    if args == ['dist']:
        build_dir = os.environ['MESON_PROJECT_DIST_ROOT']
    generate(Path(build_dir), Path(source_dir))
