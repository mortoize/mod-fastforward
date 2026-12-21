"""Check the maintained repository contract without a server or credentials."""
from pathlib import Path
import json, re, sys, xml.etree.ElementTree as ET
root=Path(__file__).resolve().parents[1]
required=['README.md','CHANGELOG.md','MAINTENANCE.md','SUPPORT.md','SECURITY.md','CONTRIBUTING.md',
          'CREDITS.md','maintenance.json','docs/README.md','docs/branding/README.md']
for name in required:
    if not (root/name).is_file():raise SystemExit('Missing maintained document: '+name)
meta=json.loads((root/'maintenance.json').read_text(encoding='utf-8'))
if meta['upstream_pull_requests']!='forbidden':raise SystemExit('Upstream PR policy must forbid all PRs')
if not re.fullmatch(r'[A-Za-z0-9._-]+',meta['version']):raise SystemExit('Invalid package version')
text=(root/'README.md').read_text(encoding='utf-8')
if any(m in text for m in ('\u00c2\u00b7','\u0102\u201a','\u00e2\u20ac')):
    raise SystemExit('Malformed UTF-8 documentation')
for link in ['CHANGELOG.md','MAINTENANCE.md','CREDITS.md','docs/README.md','https://buymeacoffee.com/mortoize']:
    if link not in text:raise SystemExit('Missing README navigation: '+link)
if re.search(r'^## .*20[0-9]{2}[-.]',text,re.M):raise SystemExit('Release history belongs in CHANGELOG.md')
for match in re.finditer(r'(?:\]\(|(?:src|srcset)=")([^\s"<>)]+)',text):
    target=match[1].split('#')[0]
    if target and not target.startswith(('https://','http://','#','mailto:')):
        if not (root/target).exists():raise SystemExit('Broken README target: '+target)
for theme in ['light','dark']:
    svg=root/'docs/branding'/('logo-'+theme+'.svg')
    ET.parse(svg)
    png=root/'docs/branding'/('logo-'+theme+'.png')
    if png.read_bytes()[:8]!=b'\x89PNG\r\n\x1a\n':raise SystemExit('Missing PNG export: '+str(png))
print(meta['repository']+': maintained documentation, policy and artwork verified')
