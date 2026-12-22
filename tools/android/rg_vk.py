import sys,xml.etree.ElementTree as ET,pathlib
root=ET.parse('build/android/src/vulkan-headers/registry/vk.xml')
cmd={c.findtext('proto/name',c.get('name')):c for c in root.findall('./commands/command')}
def render(x):return ''.join(x.itertext())
names=sorted(set(pathlib.Path(sys.argv[1]).read_text().split()))
with open('build/android/rg_vk.inc','w') as f:
 for name in names:
  c=cmd[name]
  if c.get('alias'):c=cmd[c.get('alias')]
  params=[p for p in c.findall('param') if 'vulkan' in p.get('api','vulkan').split(',')]
  args=', '.join(render(p) for p in params) or 'void'
  call=', '.join(p.findtext('name') for p in params)
  ret=c.findtext('proto/type')
  print('static PFN_%s rg_%s;'% (name,name),file=f)
  print('%s __wrap_%s(%s){ %srg_%s(%s); }'%(ret,name,args,'return ' if ret!='void' else '',name,call),file=f)
 print('static bool rg_bind(void *lib){',file=f)
 for name in names:print('if (!(rg_%s=(PFN_%s)dlsym(lib,"%s"))) return false;'%(name,name,name),file=f)
 print('return true;}',file=f)
pathlib.Path('build/android/rg_vk.rsp').write_text('\n'.join('--wrap='+n for n in names)+'\n')
