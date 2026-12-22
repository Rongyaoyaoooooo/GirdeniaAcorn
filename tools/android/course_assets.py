"""Build private RG DDS course assets from the local dump.
Usage: python tools/android/course_assets.py <dump> <output-dir>
Requires Pillow and texture2ddecoder. Keep generated textures out of git.
"""
import struct,sys,pathlib
def sarc(b):
 fmt='>' if b[6]==254 else '<'
 count=struct.unpack_from(fmt+'H',b,26)[0]
 base=struct.unpack_from(fmt+'I',b,12)[0]
 for i in range(count):
  _,n,start,end=struct.unpack_from(fmt+'4I',b,32+16*i)
  j=40+16*count+4*(n&0xffffff)
  yield b[j:b.index(0,j)].decode(),b[base+start:base+end]
p=pathlib.Path(sys.argv[1])/'romfs'
def yaz(b):
 end=int.from_bytes(b[4:8],'big')
 a=bytearray();i=16
 while len(a)<end:
  bits=b[i];i+=1
  for m in range(7,-1,-1):
   if len(a)>=end:break
   if bits>>m&1:a.append(b[i]);i+=1;continue
   word=b[i]*256+b[i+1];i+=2;off=(word&4095)+1;size=(word>>12)+2
   if size==2:size=b[i]+18;i+=1
   for _ in range(size):a.append(a[-off])
 return bytes(a)
def packs():
 for n,b in sarc((p/'Pack/Layout.pack').read_bytes()):
  yield n.split('/')[1].split('.')[0],b
import re
def textures(a):
 if b'BNTX' not in a:return
 z=a[a.index(b'BNTX'):]
 for m in re.finditer(b'BRTI',z):
  i=m.start()
  def get(k):return struct.unpack_from('<I',z,i+k)[0]
  j=get(96)+2
  if j>len(z):continue
  name=z[j:z.index(0,j)].decode()
  off=struct.unpack_from('<I',z,get(112))[0]
  yield name,get(36),get(40),get(28)>>8,get(52)&7,z[off:off+get(80)]
import texture2ddecoder as dec
from PIL import Image
out=pathlib.Path(sys.argv[2]);out.mkdir(exist_ok=True)
def decode(w,h,fmt,k,src):
 unit=4 if fmt==11 else 16 if fmt in (45,30,32) else 8
 W=(w+3)//4;H=(h+3)//4;bh=1<<k; pitch=(W*unit+63)//64
 if fmt==11:W,H,pitch=w,h,(w*unit+63)//64
 raw=bytearray()
 for y in range(H):
  for x in range(0,W*unit,unit):
   i=y//(8*bh)*512*bh*pitch+x//64*512*bh+y//8%bh*512+x%64//32*256+y%8//2*64+x%32//16*32+y%2*16+x%16
   raw.extend(src[i:i+unit])
 if fmt==11:return Image.frombytes('RGBA',(w,h),bytes(raw))
 if fmt==45:pixels=dec.decode_astc(bytes(raw),w,h,4,4)
 else:pixels={30:dec.decode_bc5,32:dec.decode_bc7,29:dec.decode_bc4}[fmt](bytes(raw),w,h)
 img=Image.frombytes('RGBA',(w,h),pixels,'raw','BGRA')
 if fmt in (29,30):
  a=img.getchannel(0)
  img=Image.merge('RGBA',(a,a,a,img.getchannel(1) if fmt==30 else a))
 return img
# Scrolling title ground uses the diffuse tiles of the title course.
for n,w,h,fmt,k,z in textures(yaz((p/'Unit/Pa1_1-39_1.szs').read_bytes())):
 if n=='Pa1_1-39_1':
  decode(w,h,fmt,k,z).crop((0,0,2048,128)).save(out/'titleGround.png')
  break

# The Deluxe title uses Luigi U's floral version of the same level.
for n,w,h,fmt,k,z in textures(yaz((p/'RDashRes/Unit/Pa1_1-39_1.szs').read_bytes())):
 if n=='Pa1_1-39_1':
  decode(w,h,fmt,k,z).crop((0,0,2048,128)).save(out/'titleMeadow.png')
  break

# The live flower actor is made of four textured quads (three heads and a stalk).
# Bake the normal lighting once for Canvas. Keep the original opacity masks.
def flower_assets():
 archive=(p/'Pack/jyotyuActorPack.pack').read_bytes()
 model=next(b for name,b in sarc(archive) if name=='Model/obj_hana.Nin_NX_NVN.szs')
 layers={n:decode(w,h,fmt,k,z) for n,w,h,fmt,k,z in textures(yaz(model)) if n.startswith('obj_hana')}
 for part in ('01','02','03','_kuki'):
  stem=part=='_kuki'
  base=layers['obj_hana'+part]
  normal=layers['obj_hana'+('_kuki_nml' if stem else '_nml')]
  pixels=base.load()
  for y in range(base.height):
   for x in range(base.width):
    r,g,b,a=pixels[x,y]
    if not a:continue
    nx,ny,nz=[c/127.5-1 for c in normal.getpixel((x,y))[:3]]
    diffuse=max(0,-.49*nx+.62*ny+.61*nz)
    shine=max(0,min(1,-.27*nx+.35*ny+.897*nz))**14
    if stem:
     rgb=(r+g*.42,g*1.42,b+g*.09)
     gain=.78+.55*diffuse
    else:
     rgb=(r,g,b)
     gain=.67+.54*diffuse
    tint=shine*(.24 if stem else .85)
    pixels[x,y]=tuple(min(255,round(v*gain*(1-tint)+255*tint)) for v in rgb)+(a,)
  base.resize((96,96),Image.Resampling.LANCZOS).save(out/('obj_hana'+part+'.png'))
flower_assets()

for name,b in packs():
 if not name.startswith(('PreGameStoryW','PreGameStoryTS','PreGameStoryO','PreGameStoryH1')) and name not in ['SaveDataSelect','SaveDataSelectDL','PaDataSelectBtn','PaItemStockBtnDL','PaZanki_00','GameScene','PreGameStoryW1','SelectBG','PaDataSelectDLBtn','CourseSelectScene']:continue
 a=yaz(b)
 for n,w,h,fmt,k,z in textures(a):
  if not n.startswith(('OdaiModeIcon_00','BoostModeIcon_00','CoinBattleIcon_00','FileNumber','Balloon_00','BalloonDL_00','GameChangeMario_00','WorldClearIcon_00','WSTCastle_06','WOTeresa_02','Hikousen_04','StarCoinBase','StarCoinIcon','W1Kusa','W1Hana_','W1Kuki_00','W1Happa','CharaIconS','CoinIcon_00','TimerIcon_','GoalFlag','W2Miki_00','W2Happa_','W3Sango_00A','W3Sango_01A','W3Awa_00','W4Yuki_','W4Hoshi_06','leaf_07','W6Ashiba_','W7Kumo_','W8Shiro_00','W9BGstar_11','Kinoko_00','MameKinoko_00','IceFlower_00','FireFlower_00','NutKinoko_00','Penguin_00','Propeller_00','PeachCrown_00')):continue
  img=decode(w,h,fmt,k,z)
  img.save(out/(n.split('^')[0]+'.png'))

# RedPro number sheet in the Chinese Deluxe dump. Each cell has a one pixel gutter.
for n,b in sarc(yaz((p/'Font/BmpFont_CN.szs').read_bytes())):
 if 'MarioNumber' not in n:continue
 _,w,h,fmt,k,z=next(textures(b))
 if (w,h,fmt)!=(512,1024,11):raise ValueError("Unexpected MarioNumber sheet")
 data=bytearray(w*h*4);bh=1<<k
 for y in range(h):
  for x in range(0,w*4,16):
   i=y//(8*bh)*512*bh*(w//16)+x//64*512*bh+y//8%bh*512+x%64//32*256+y%8//2*64+x%32//16*32+y%2*16
   j=y*w*4+x;data[j:j+16]=z[i:i+16]
 img=Image.frombytes('RGBA',(w,h),bytes(data),'raw','RGBA',0,-1)
 for index,cell in enumerate([*range(16,26),31,13]):
  x=cell%5*93;y=cell//5*105
  glyph=img.crop((x,y,x+92,y+104))
  glyph.save(out/('number%d.png'%index))
 break
else:raise ValueError("Missing MarioNumber font")

import json
def course_names():
 for n,b in sarc(yaz((p/'Message/CommonMsg_CNzh.szs').read_bytes())):
  if n not in ('course_name.msbt','course_name_R-Dash.msbt'):continue
  base=b.index(b'TXT2')+16
  for m in re.finditer(b'CourseName_',b):
   a=m.start();length=b[a-1];k=b[a:a+length].decode()
   i=struct.unpack_from('<I',b,a+length)[0]
   t=base+struct.unpack_from('<I',b,base+4+i*4)[0]
   yield k[11:],b[t:t+128].decode('utf-16le','ignore').split('\0')[0]
# Both campaigns use localized names. Secret courses 1-5 belong to worlds 1-5.
titles={w:{} for w in range(1,10)}
for key,title in course_names():
 w,_,code=key.partition('-')
 if w=='SECRET' and code.startswith('SECRET'):
  w=code[6:]
 if w.isdigit() and int(w) in titles and title:
  titles[int(w)][title]=code
for w,names in titles.items():
 expected=[0,8,9,9,9,12,10,10,6,9][w]
 if len(set(names.values()))!=expected:raise ValueError(f'Incomplete course titles for world {w}')
 (out/('atlas%d.json'%w)).write_text(json.dumps(names))
