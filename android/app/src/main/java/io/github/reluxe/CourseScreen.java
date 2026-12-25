package io.github.reluxe;

import android.app.Activity;
import android.app.Presentation;
import android.content.Context;
import android.graphics.*;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.view.*;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.util.Arrays;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

final class CourseScreen implements Runnable, DisplayManager.DisplayListener {
    private static native void titleStart();
    private static native void fileTap(int campaign,int target);
    private static native void mapButton(int bit);
    private static native void releaseItem();
    private static native void dual(boolean active);
    private static native void snapshot(int[] values);
    private final Activity host;
    private final DisplayManager displays;
    private final Handler ui=new Handler(Looper.getMainLooper());
    private final int[] state=new int[64];
    private Presentation window;
    private Panel view;
    private final ExecutorService loader=Executors.newSingleThreadExecutor();
    private int key;
    private boolean stopped;
    private int mode;
    private android.widget.FrameLayout stage;
    private Panel outgoing;
    private long selectorGap,helpSince;
    private final int[] beforeHelp=new int[64];
    private int helpPhase;
    // The selector releases input well before the upper iris closes, and
    // reacquires it after reopening. Change the visible page under the mask.
    private boolean syncHelp(){
        if(state[0]==4 && state[3]==1){
            System.arraycopy(state,0,beforeHelp,0,64);
            helpPhase=0;
            return false;
        }
        if(state[0]!=5 || state[1]!=8){
            if(state[0]!=0 && state[0]!=4)helpPhase=beforeHelp[0]=0;
            return false;
        }
        if(beforeHelp[0]!=4)return false;
        long now=android.os.SystemClock.uptimeMillis();
        int light=state[11];
        if(helpPhase==0){helpPhase=1;helpSince=now;}
        if(helpPhase==1 && (light<=32 || now-helpSince>1800)){
            helpPhase=2;helpSince=now;
        }else if(helpPhase==2 || helpPhase==4){
            // When the iris is entirely closed no geometry is submitted.
            // A missing sample looks fully lit. Wait for an opening radius.
            if((light>32 && light<255) || now-helpSince>3000)
                helpPhase++;
            else light=state[11]=0;
        }else if(helpPhase==3 && light<=32){
            helpPhase=4;helpSince=now;
        }
        if(helpPhase!=1 && helpPhase<4)return false;
        System.arraycopy(beforeHelp,0,state,0,64);
        state[11]=light;
        state[2]=8;
        return true;
    }
    private void retire(boolean gap,boolean retain){
        Panel old=view;
        old.removeCallbacks(this);
        old.detach();
        old.retired=true;
        old.animate().cancel();
        if(outgoing!=null){
            outgoing.animate().cancel();
            stage.removeView(outgoing);
        }
        outgoing=old;
        view=null;mode=0;key=0;
        // Keep the previous page behind the incoming one, or fade to black during loads.
        // The selector controllers go away between dialogs. Keep the field
        // visible across their handoff while the controls leave independently.
        boolean field=(old.v[0]==4 || old.v[0]==5) && old.v[11]==255;
        if(field && !retain){old.exitAt=android.os.SystemClock.uptimeMillis();old.invalidate();}
        // Returning from player count rebuilds the save selector (~1.2 s).
        int hold=old.v[0]==5 && old.v[1]==3?1100:1550;
        old.animate().alpha(0f).setStartDelay(retain?380:old.v[0]>=6?210:!gap?60:field?hold:24).setDuration(field && gap?280:130)
            .withEndAction(()->{
                if(outgoing==old){stage.removeView(old);outgoing=null;}
            }).start();
    }
    private boolean restoring;
    CourseScreen(Activity a) { this(a, false); }
    CourseScreen(Activity a, boolean restore) {
        restoring = restore;
        host=a;
        displays=a.getSystemService(DisplayManager.class);
        displays.registerDisplayListener(this,ui);
        open();
        ui.post(this);
    }
    // Only this app's own lower panel. Never capture the display behind it.
    private void publishLower() {
        if (android.os.Build.VERSION.SDK_INT < 34 || stage == null || view == null ||
                stage.getWidth()!=960 || stage.getHeight()!=720 || host.isFinishing()) return;
        Bitmap b=Bitmap.createBitmap(960,720,Bitmap.Config.ARGB_8888);
        try {
            stage.draw(new Canvas(b));
            java.io.ByteArrayOutputStream jpeg=new java.io.ByteArrayOutputStream();
            if (!b.compress(Bitmap.CompressFormat.JPEG, 88, jpeg) || jpeg.size()>360000) return;
            android.content.Intent frame=new android.content.Intent("local.girdenia.LOWER_FRAME")
                .setPackage("local.girdenia.home.preview")
                .addFlags(android.content.Intent.FLAG_RECEIVER_FOREGROUND)
                .putExtra("time",android.os.SystemClock.elapsedRealtime())
                .putExtra("jpeg",jpeg.toByteArray());
            host.sendBroadcast(frame,null,android.app.BroadcastOptions.makeBasic()
                .setShareIdentityEnabled(true).toBundle());
            // Hold a noninteractive last frame during the HOME window handoff.
            // Detach game controls immediately; only the frozen panel survives.
            Presentation last=window;
            android.widget.ImageView still=new android.widget.ImageView(last.getContext());
            still.setImageBitmap(b);
            last.getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE);
            last.setContentView(still);
            window=null;
            ui.postDelayed(last::dismiss,450);
        } catch (RuntimeException e) { Log.w("AcornHUD","Lower preview unavailable",e); }
    }
    void stop() {
        publishLower();
        stopped=true;
        ui.removeCallbacks(this);
        if(view!=null)view.removeCallbacks(this);
        displays.unregisterDisplayListener(this);
        loader.shutdownNow();
        hide();
    }
    private void hide() {
        dual(false);
        if(view!=null){view.removeCallbacks(this);view.animate().cancel();view.detach();}
        if(outgoing!=null)outgoing.animate().cancel();
        outgoing=null;stage=null;mode=0;selectorGap=0;
        if(window!=null)window.dismiss();
        window=null;view=null;key=0;
    }
    public void onDisplayAdded(int id){refresh();}
    public void onDisplayChanged(int id){refresh();}
    public void onDisplayRemoved(int id){
        if(window!=null && id==window.getDisplay().getDisplayId())hide();
    }
    void refresh(){if(view!=null)view.removeCallbacks(this);ui.removeCallbacks(this);if(!stopped)ui.post(this);}
    private void open() {
        for(Display d:displays.getDisplays()) {
            if(!d.isValid()||d.getDisplayId()==host.getDisplay().getDisplayId())continue;
            Point sz=new Point();
            d.getRealSize(sz);
            if(Math.max(sz.x,sz.y)!=960 || Math.min(sz.x,sz.y)!=720)continue;
            try {
                window=new Presentation(host,d);
                Window win=window.getWindow();
                win.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE |
                    WindowManager.LayoutParams.FLAG_FULLSCREEN | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                win.getDecorView().setSystemUiVisibility(5894);
                stage=new android.widget.FrameLayout(window.getContext());
                stage.setBackgroundColor(Color.BLACK);
                win.setWindowAnimations(0);
                win.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(Color.BLACK));
                window.setContentView(stage);
                window.show();
                dual(true);
                Log.i("AcornHUD","lower display "+d.getDisplayId()+" "+sz);
            } catch(WindowManager.InvalidDisplayException|WindowManager.BadTokenException ex){
                Log.w("AcornHUD","display unavailable",ex);hide();
            }
            return;
        }
    }
    public void run(){
        if(stopped)return;
        if(window==null)open();
        if(window==null){ui.postDelayed(this,500);return;}
        snapshot(state);
        boolean frozenHelp=syncHelp();
        boolean emptySelector=state[0]==4 && state[3]==0;
        // The file controller releases focus before help owns it (and vice
        // versa). Hold only the drawn panel, never forward taps during the gap.
        if((state[0]==0 || emptySelector) && view!=null &&
                ((mode==4 && (view.v[2]==8 || view.tapped==8)) || (mode==5 && view.v[1]==8))){
            long now=android.os.SystemClock.uptimeMillis();
            if(selectorGap==0)selectorGap=now;
            if(now-selectorGap<350){
                view.retired=true;
                view.postOnAnimation(this);
                return;
            }
        }else if(selectorGap!=0){
            selectorGap=0;
            if(view!=null)view.retired=false;
        }
        if(emptySelector){ui.postDelayed(this,16);return;}
        int next=state[0];
        // While the map is still on screen, follow the native aperture.
        // Some transitions have no circular panel, so retain the timed fallback.
        if(next==8 || (next==7 && mode==2 && state[3]<180 && view.cover<1f)){
            if(view!=null){
                view.retired=true;
                if(next==8){
                    view.v[11]=Math.min(view.v[11],state[11]);
                }else{
                    view.sampleCover();
                    if(view.closeAt!=0)view.cover=Math.max(view.cover,Math.min(1f,
                        (android.os.SystemClock.uptimeMillis()-view.closeAt)/420f));
                    // A single black present can precede the coloured iris.
                    float closed=(state[3]-150)/28f;
                    view.cover=Math.max(view.cover,Math.min(1,closed));
                    view.v[11]=255;
                }
                view.invalidate();
                view.postOnAnimation(this);
            }else ui.postDelayed(this,16);
            return;
        }
        if(next==1 && mode==7 && state[11]==0 && view.cover<1f){
            // A fully closed spawn mask can precede the visible end of the
            // intro. Hold the card until the first real aperture.
            if(view.waitSince==0)view.waitSince=android.os.SystemClock.uptimeMillis();
            if(android.os.SystemClock.uptimeMillis()-view.waitSince<800){
                view.postOnAnimation(this);return;
            }
        }
        if(next==0){
            if(view!=null)retire(true,false);
            ui.postDelayed(this,24);
            return;
        }
        if(next!=mode || ((next==4 || next==5) && view.v[1]!=state[1])
            || (next==4 && view.v[3]!=state[3])
            || (next==5 && state[1]==7 && view.v[4]!=state[4])){
            // These two pages share a backdrop. Crossfade their controls
            // together instead of removing the selector before help is ready.
            boolean helpPair=(next==5 && state[1]==8 && mode==4) ||
                (next==4 && mode==5 && view.v[1]==8);
            boolean fromIntro=next==1 && (mode==7 || (mode==2 && view.cover>0));
            if(view!=null)retire(false,helpPair || fromIntro);
            mode=next;
            view=new Panel(window.getContext(),host);
            view.continuousField=(next==4 || next==5) && outgoing!=null && (outgoing.v[0]==4 || outgoing.v[0]==5 || outgoing.v[0]==9)
                && outgoing.getAlpha()>=0.999f && outgoing.v[11]==255;
            if(helpPair && outgoing.v[11]==255 && state[11]==255){
                outgoing.exitAt=0;
                view.helpBlend=true;
            }
            view.fromIntro=fromIntro;
            if(next==7 && outgoing!=null)view.maskColor=outgoing.maskColor;
            // Resume directly into the already visible panel, avoiding a fade from black.
            view.setAlpha(restoring ? 1f : 0f);
            restoring = false;
            stage.addView(view,-1,-1);
        }
        if(next==6 || next==7 || next==9){
            if(next==7 && state[3]>145 && state[5]>0 && state[5]<256)state[11]=state[5]-1;
            view.transition(state);
            if(next==7 && state[3]>=view.introStart+8 && state[11]==255)view.sampleIntro();
            if(next==7 || state[11]<255)view.postOnAnimation(this);
            else ui.postDelayed(this,24);
            return;
        }
        if(state[0]==3 || state[0]==4 || state[0]==5){
            view.titleUpdate(state);view.reveal();
            view.retired=frozenHelp;
            view.helpMask=frozenHelp || (next==5 && state[1]==8);
            if(state[0]==3 || state[11]!=255 || (next==5 && state[1]==8))view.postOnAnimation(this);
            else ui.postDelayed(this,24);
            return;
        }
        if(state[0]==2){
            // A cancelled entry can return directly to the existing map.
            if(view.cover>0 || view.retired){
                view.retired=false;view.cover=0;view.closeAt=0;view.invalidate();
            }
            boolean accepted=view.v[0]==2 && state[19]!=view.v[19] && state[5]==10;
            view.update(state,false);view.reveal();
            if(accepted)watchMenuExit(view);
            if(view.v[0]==2 && !view.kind.isEmpty()){
                stopWorld=view.v[1];stopCourse=view.v[2];stopName=view.caption;
            }else stopWorld=0;
            if(state[11]!=255)view.postOnAnimation(this);else ui.postDelayed(this,16);
            return;
        }
        int id=state[1]*1000+state[2]+state[12]*100000;
        if(key!=id){
            key=id;
            captureAt=android.os.SystemClock.uptimeMillis()+950;
            tries=0;
            int w=state[1],c=state[2];
            boolean alt=state[12]!=0;
            File root=host.getExternalFilesDir(null);
            loader.execute(()->{
                CourseRoute r=CourseRoute.load(root,w,c,alt);
                ui.post(()->{if(view!=null && key==id){view.route=r; view.update(state,true);}});
            });
        }
        view.update(state,false);view.reveal();
        if(state[11]==255 && state[15]!=0 && stopWorld==state[1] && stopCourse==state[2] &&
           android.os.SystemClock.uptimeMillis()>=captureAt && tries<3)capture(id);
        if(state[11]!=255)view.postOnAnimation(this);else ui.postDelayed(this,32);
    }

    // The quick-save balloon closes the visible window before the scene
    // switcher runs. Sample only for the onset. The lower display owns the animation clock.
    private int watchId;
    private void watchMenuExit(Panel page){
        final int id=++watchId;
        SurfaceView src=surface(host.getWindow().getDecorView());
        if(src==null)return;
        final long until=android.os.SystemClock.uptimeMillis()+3400;
        ui.postDelayed(new Runnable(){
            final Bitmap sample=Bitmap.createBitmap(32,20,Bitmap.Config.ARGB_8888);
            final int[] pixels=new int[640];
            boolean live(){
                return !stopped && view==page && !page.retired && id==watchId && page.v[5]==10;
            }
            public void run(){
                if(!live() || !src.getHolder().getSurface().isValid())return;
                try{
                    PixelCopy.request(RecompActivity.getNativeSurface(),sample,result->{
                        if(!live())return;
                        if(result==PixelCopy.SUCCESS){
                            sample.getPixels(pixels,0,32,0,0,32,20);
                            int black=0;
                            for(int pixel:pixels)if((pixel&0x00f8f8f8)==0)black++;
                            if(black>=12){
                                page.menuCloseStart=android.os.SystemClock.uptimeMillis();
                                page.invalidate();
                                ui.postDelayed(()->{
                                    if(live()){page.menuCloseStart=0;page.invalidate();}
                                },1800);
                                return;
                            }
                        }
                        if(android.os.SystemClock.uptimeMillis()<until)
                            ui.postDelayed(this,15);
                    },ui);
                }catch(IllegalArgumentException ignored){/* The surface was detached. */}
            }
        },950);
    }
    private int stopWorld,stopCourse,tries;
    private String stopName;
    private long captureAt;
    private static File preview(Activity a,int w,int n,String title){
        return new File(a.getCacheDir(),"stage2-"+w+"-"+n+"-"+Integer.toHexString(title.hashCode())+".jpg");
    }
    private SurfaceView surface(View v){
        if(v instanceof SurfaceView)return (SurfaceView)v;
        if(v instanceof ViewGroup){
            ViewGroup group=(ViewGroup)v;
            for(int i=0;i<group.getChildCount();i++){
                SurfaceView s=surface(group.getChildAt(i));
                if(s!=null)return s;
            }
        }
        return null;
    }
    // Read one HUD-free strip after play starts. Never block rendering on JPEG encoding.
    private void capture(int id){
        File file=preview(host,stopWorld,stopCourse,stopName);
        if(file.isFile()){tries=3;return;}
        tries++;captureAt=android.os.SystemClock.uptimeMillis()+450;
        SurfaceView src=surface(host.getWindow().getDecorView());
        if(src==null||!src.getHolder().getSurface().isValid())return;
        Rect frame=src.getHolder().getSurfaceFrame();
        int w=frame.width(),h=frame.height();
        if(w<=0||h<=0)return;
        int height=Math.min(h,Math.round(w*288f/878)),top=Math.min(h-height,Math.round(h*.41f));
        Bitmap shot=Bitmap.createBitmap(878,288,Bitmap.Config.ARGB_8888);
        try{
            PixelCopy.request(RecompActivity.getNativeSurface(),new Rect(0,top,w,top+height),shot,result->{
                if(stopped||key!=id||result!=PixelCopy.SUCCESS||state[11]!=255)return;
                tries=3;
                loader.execute(()->{
                    File tmp=new File(file.getPath()+".tmp");
                    try(java.io.FileOutputStream stream=new java.io.FileOutputStream(tmp)){
                        if(!shot.compress(Bitmap.CompressFormat.JPEG,92,stream))return;
                    }catch(IOException e){Log.w("AcornHUD","preview",e);return;}
                    if(!tmp.renameTo(file))tmp.delete();
                });
            },ui);
        }catch(IllegalArgumentException e){Log.w("AcornHUD","surface changed",e);}
    }

    private static final class Panel extends View {
        private final Paint p=new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path=new Path();
        private final Typeface zh;
        private final int[] v=new int[64];
        private final Bitmap[] faces=new Bitmap[6];
        private final Bitmap money,clock,token,slot;
        private final Activity host;
        private final Bitmap[] items=new Bitmap[10];
        private long changed,panelChanged;
        private int lastPanel;
        private boolean retired,revealed,continuousField,helpBlend,fromIntro,helpMask;
        private long enterAt,exitAt;
        private float cover;
        private int maskColor=Color.BLACK;
        private Bitmap maskProbe;
        private static int delta(int a,int b){
            return Math.max(Math.abs(Color.red(a)-Color.red(b)),
                Math.max(Math.abs(Color.green(a)-Color.green(b)),Math.abs(Color.blue(a)-Color.blue(b))));
        }
        // Course files are opened at different points in the walk-in.
        // For coloured masks measure the remaining exposed area directly.
        void sampleCover(){
            if(copying)return;
            android.view.Surface src=RecompActivity.getNativeSurface();
            if(src==null || !src.isValid())return;
            if(maskProbe==null)maskProbe=Bitmap.createBitmap(60,36,Bitmap.Config.ARGB_8888);
            copying=true;
            try{
                PixelCopy.request(src,maskProbe,status->{
                    copying=false;
                    if(status!=PixelCopy.SUCCESS || v[0]!=2 || !retired)return;
                    int fill=maskProbe.getPixel(0,0);
                    if(delta(fill,maskProbe.getPixel(59,0))>10 ||
                        delta(fill,maskProbe.getPixel(0,35))>10 ||
                        delta(fill,maskProbe.getPixel(59,35))>10)return;
                    int visible=0;
                    for(int y=0;y<36;y+=2)for(int x=0;x<60;x+=2)
                        if(delta(fill,maskProbe.getPixel(x,y))>12)visible++;
                    if(visible>515 || (visible<6 && cover<.35f))return;
                    maskColor=fill;
                    float observed=visible<6?1f:1f-(float)Math.sqrt(visible/540f);
                    if(closeAt==0)closeAt=android.os.SystemClock.uptimeMillis()-(long)(observed*420);
                    cover=Math.max(cover,observed);
                    invalidate();
                },getHandler());
            }catch(IllegalArgumentException ignored){copying=false;}
        }
        private long waitSince;
        private int introStart, nextShot;
        private long introAt, closeAt;
        private final Bitmap[] shots=new Bitmap[3];
        private final Rect band=new Rect(12,130,212,280), floorStrip=new Rect(0,280,600,360);
        private final Rect bandDst=new Rect(0,280,320,560), floorDst=new Rect(0,560,960,720);
        private final Paint filter=new Paint(Paint.FILTER_BITMAP_FLAG);
        private Bitmap courseArt;
        private boolean copying;
        void sampleIntro(){
            if(copying || retired)return;
            android.view.Surface src=RecompActivity.getNativeSurface();
            if(src==null || !src.isValid())return;
            copying=true;
            if(shots[nextShot]==courseArt && courseArt!=null)nextShot=(nextShot+1)%shots.length;
            if(shots[nextShot]==null)shots[nextShot]=Bitmap.createBitmap(600,360,Bitmap.Config.ARGB_8888);
            Bitmap shot=shots[nextShot];
            nextShot=(nextShot+1)%shots.length;
            try{
                PixelCopy.request(src,shot,status->{
                    copying=false;
                    if(retired || status!=PixelCopy.SUCCESS || v[0]!=7)return;
                    // Only take the text-free sides of the current course
                    // card and the complete ground strip. Never repeat the
                    // name, player portrait or lives on the lower display.
                    int lit=0;
                    for(int x=10;x<600;x+=40)
                        if((shot.getPixel(x,291)&0x00f8f8f8)!=0)lit++;
                    // Reject a still-visible island of the field under the
                    // shrinking aperture, even when the corners already match.
                    for(int y=140;y<280;y+=20)
                        if(delta(shot.getPixel(24,y),shot.getPixel(193,y))>40)return;
                    if(lit<10 || delta(shot.getPixel(6,6),shot.getPixel(593,6))>16 ||
                        delta(shot.getPixel(12,132),shot.getPixel(587,132))>35)return;
                    courseArt=shot;
                    invalidate();
                },getHandler());
            }catch(IllegalArgumentException ignored){copying=false;}
        }
        // Composite directly on the display canvas; avoid allocating and
        // uploading a second full-size bitmap on every frame.
        private void drawIntro(Canvas c){
            float t=Math.min(1f,Math.max(0,getDrawingTime()-introAt)/550f);
            float shift=38*(1-t)*(1-t);
            for(int i=0;i<3;i++){
                c.save();c.translate(320*i,0);
                c.scale(1,1+shift/560);
                if(i==1){c.translate(320,0);c.scale(-1,1);}
                c.drawBitmap(courseArt,band,bandDst,filter);
                c.translate(0,560);c.scale(1,-1);
                c.drawBitmap(courseArt,band,bandDst,filter);
                c.restore();
            }
            c.save();c.translate(0,shift);
            c.drawBitmap(courseArt,floorStrip,floorDst,filter);
            c.restore();
            if(t<1)postInvalidateOnAnimation();
        }
        private long menuCloseStart;
        void transition(int[] s){
            boolean intro=s[0]==7;
            if(!revealed){
                revealed=true;
                setAlpha(1);
                Canvas b=new Canvas(backdrop);
                if(s[0]==9){
                    buildSelectGuide(s[1]==2);
                    Arrays.fill(fileRects,null);
                }else if(intro){
                    introStart=s[3];introAt=android.os.SystemClock.uptimeMillis();
                    b.drawColor(maskColor);
                }else{
                    grad(b,0,0,960,720,0,0xff02adff,0xff0051ca);
                    for(int y=0;y<=752;y+=64)for(int x=0;x<=960;x+=64)diamond(b,x,y);
                    if(s[1]>=1 && s[1]<=9){
                        b.save();b.translate(-48,348);b.scale(1.1f,1.1f);
                        landscape(b,s[1],false);b.restore();decor.clear();
                    }
                }
            }
            if(v[0]!=0 && s[11]==v[11] && (!intro || (v[3]>=introStart+25 && (v[4]>=18 || s[4]==v[4]))))return;
            System.arraycopy(s,0,v,0,v.length);
            invalidate();
        }
        void reveal(){
            if(revealed || v[0]==0)return;
            revealed=true;
            boolean menu=v[0]>=4;
            Log.i("AcornHUD","show "+v[0]+"/"+v[1]+" light="+v[11]);
            if(v[11]<255){setAlpha(1f);return;}
            if(menu){
                enterAt=android.os.SystemClock.uptimeMillis();
                if(helpBlend){
                    enterAt=0;
                    animate().alpha(1f).setDuration(205).start();
                    return;
                }
                if(continuousField){setAlpha(1f);return;}
            }
            if(fromIntro){
                setAlpha(1f);
                enterAt=android.os.SystemClock.uptimeMillis();
                return;
            }
            animate().alpha(1f).setDuration(v[0]==2?235:menu?185:155)
                .setInterpolator(new android.view.animation.DecelerateInterpolator(1.3f)).start();
        }
        private final java.util.HashMap<String,Bitmap> decor=new java.util.HashMap<>();
        private final RectF dst=new RectF();
        private final Bitmap[] flags=new Bitmap[6],nums=new Bitmap[12];
        private final Rect bounds=new Rect();
        private final Bitmap backdrop=Bitmap.createBitmap(960,720,Bitmap.Config.ARGB_8888);
        private final ColorFilter urgent=new LightingColorFilter(0xffff5757,0);
        private static final int WHITE=0xffffffff;
        private final String[] worlds={"","橡栗平原","甜点沙漠","薄荷诸岛","冰冻大地","苏打丛林","岩石山脉","棉花糖云海","桃花公主城堡","特别星星"};
        private String score="",coins="",lives="",time="",level="";
        CourseRoute route;
        private Bitmap asset(Activity a,String name){
            try(java.io.InputStream in=a.getAssets().open("course/"+name+".png")){
                return BitmapFactory.decodeStream(in);
            }catch(IOException e){return null;}
        }
        Panel(Context context,Activity a){
            super(context);
            p.setFilterBitmap(true);
            String[] names={"Mario","Luigi","YKino","BKino","Kinopiko","Totten"};
            for(int i=0;i<6;i++)faces[i]=asset(a,"CharaIconS"+names[i]+"_00");
            money=asset(a,"CoinIcon_00");clock=asset(a,"TimerIcon_34x34");
            token=asset(a,"StarCoinIcon_00");slot=asset(a,"StarCoinBase_64x64");
            host=a;
            String[] stock={"","Kinoko","FireFlower","MameKinoko","Propeller","Penguin","IceFlower","NutKinoko","","PeachCrown"};
            for(int i=1;i<stock.length;i++)if(!stock[i].isEmpty())items[i]=asset(a,stock[i]+"_00");
            for(int i=0;i<6;i++)flags[i]=asset(a,"GoalFlag"+names[i]+"_00");
            for(int i=0;i<nums.length;i++)nums[i]=asset(a,"number"+i);
            Typeface font;
            try {font=Typeface.createFromAsset(a.getAssets(),"hud-zh.ttf");}
            catch(RuntimeException e){font=Typeface.DEFAULT_BOLD;}
            zh=font;
            p.setTextAlign(Paint.Align.CENTER); p.setStrokeJoin(Paint.Join.ROUND);
            setBackgroundColor(Color.BLACK);

        }
        static String num(int n,int len) {
            String t=Integer.toString(n);
            return "000000000".substring(0,Math.max(0,len-t.length()))+t;
        }
        void update(int[] s,boolean force) {
            // The map's world comes from the localized name, not the course timer.
            if(s[0]==2 && v[0]==2)s[1]=v[1];
            if(s[0]==2 && s[12]==-1)s[4]=s[7]=-1;
            if(!force && Arrays.equals(v,s))return;
            if(s[0]==2){
                // Loading layouts contain sample glyphs and control codes. Only
                // publish a recognized world and a title from the game's MSBT.
                String raw=label(s,48,64);
                int world=0;
                for(int w=1;w<worlds.length;w++)
                    if(raw.equals(worlds[w]) || raw.startsWith(worlds[w]+"-")){world=w;break;}
                // A junction can keep a previous caption while its index is
                // unresolved. The iris is independent of the label lookup.
                if(v[0]==2 && v[11]!=s[11]){v[11]=s[11];invalidate();}
                if(world==0)return;
                stopAt(s,world);return;
            }
            if(s[1]!=v[1] || v[0]==0)background(new Canvas(backdrop),s[1]>=1 && s[1]<=9?s[1]:1);
            events(s);
            if(s[1]!=v[1] || s[2]!=v[2]) level="-"+s[2];
            if(v[0]==0||s[3]!=v[3])lives="×"+num(s[3],2);
            if(v[0]==0||s[4]!=v[4])coins=num(s[4],2);
            if(v[0]==0||s[5]!=v[5])score=num(s[5],9);
            if(v[0]==0||s[6]!=v[6])time=num(s[6],3);
            System.arraycopy(s,0,v,0,v.length);
            if(route!=null && v[11]>20)route.update(v[8],v[9],v[10]);
            invalidate();
        }
        void box(Canvas c,float l,float t,float r,float b,float rad,int color){
            p.setColor(color);c.drawRoundRect(l,t,r,b,rad,rad,p);
        }
        void dot(Canvas c,float x,float y,float radius,int color){
            p.setColor(color);c.drawCircle(x,y,radius,p);
        }
        void icon(Canvas c,Bitmap b,float x,float y,float size) {
            if(b==null)return;
            float w=size/2,h=w*b.getHeight()/b.getWidth();
            dst.set(x-w,y-h,x+w,y+h);p.setColor(WHITE);c.drawBitmap(b,null,dst,p);
        }
        void title(Canvas c,String s,float x,float y,float size){
            p.setTypeface(zh);p.setTextSize(size);
            p.getTextBounds(s,0,s.length(),bounds);
            float base=y-bounds.exactCenterY();
            p.setStyle(Paint.Style.STROKE);p.setStrokeWidth(9);
            p.setColor(0xff222329);c.drawText(s,x,base,p);
            p.setStyle(Paint.Style.FILL);p.setColor(WHITE);c.drawText(s,x,base,p);
        }
        void clip(Canvas c,int x,int y,int r,int b,int a){
            path.reset();path.addRoundRect(x,y,r,b,a,a,Path.Direction.CW);
            c.save();c.clipPath(path);
        }
        void grad(Canvas c,int x,int y,int r,int b,int a,int top,int bot){
            p.setShader(new LinearGradient(0,y,0,b,top,bot,Shader.TileMode.CLAMP));
            box(c,x,y,r,b,a,WHITE);p.setShader(null);
        }
        void diamond(Canvas c,int x,int y){
            path.reset();path.moveTo(x-32,y);path.lineTo(x,y-32);
            path.lineTo(x+32,y);path.lineTo(x,y+32);path.close();
            p.setColor(0x18002b97);c.drawPath(path,p);
        }
        static final int[] SKY={0,0xff22adff,0xffffae49,0xff0065c6,0xff5856bb,0xff005333,0xffee8e62,0xfffa98ba,0xff391c50,0xff101854};
        static final int[] LIGHT={0,0xffdbfcff,0xfffff4b0,0xff42f5ef,0xffa6eaff,0xffade44a,0xffffe79c,0xfffff9b0,0xffff4c13,0xff653bbe};
        static final int[] SIGN={0,0xff149916,0xffd47400,0xff008ab9,0xff4854bf,0xff008955,0xffac5223,0xffd43987,0xffb32a18,0xff7323bd};
        int shade(int col,float k){
            return Color.rgb(Math.min(255,Math.round(Color.red(col)*k)),Math.min(255,Math.round(Color.green(col)*k)),Math.min(255,Math.round(Color.blue(col)*k)));
        }
        void art(Canvas c,String file,float x,float y,float size){
            Bitmap bmp=decor.get(file);
            if(bmp==null){bmp=asset(host,file);decor.put(file,bmp);}
            icon(c,bmp,x,y,size);
        }
        void landscape(Canvas c,int world){
            landscape(c,world,true);
        }
        void landscape(Canvas c,int world,boolean framed){
            if(framed){
                grad(c,35,165,925,355,25,SKY[world],LIGHT[world]);
                clip(c,35,165,925,355,25);
            }else c.save();
            switch(world){
            case 1:
                Bitmap grass=asset(host,"W1Kusa_00");
                for(int i=0;i<5;i++)icon(c,grass,100+190*i,275,231);
                for(int i=0;i<6;i++){
                    int x=189+i/3*385+i%3*64,y=226+(i%3==1?-16:0);
                    box(c,x-4,y,x+4,282,3,0xff52b922);
                    art(c,"W1HappaL_00",x-13,y+40,28);
                    art(c,"W1HappaR_00",x+13,y+32,25);
                    art(c,"W1Hana_0"+(i+i/3)%3,x,y,58);
                }
                break;
            case 2:
                for(int x=193;x<800;x+=466){
                    art(c,"W2Miki_00",x+13,287,44);
                    for(int j=0;j<4;j++)art(c,"W2Happa_0"+j,x+((j&1)==0?-36:36),216+(j/2)*15,93);
                }
                break;
            case 3:
                for(int x=127;x<=850;x+=339){
                    art(c,"W3Sango_00A",x,276,174);
                    art(c,"W3Sango_01A",x+78,290,83);
                    art(c,"W3Awa_00",x-47,202,21);
                    art(c,"W3Awa_00",x-29,180,11);
                }
                break;
            case 4:
                for(int i=0;i<4;i++)art(c,"W4Yuki_0"+(i%2==0?2:0),144+222*i,270,299);
                for(int i=0;i<16;i++)art(c,"W4Hoshi_06",60+i*52,180+i*37%65,12+i%4*4);
                break;
            case 5:art(c,"leaf_07",480,283,910);break;
            case 6:
                for(int i=0;i<5;i++)art(c,"W6Ashiba_00",120+i*184,304+(i*41)%63,207);
                art(c,"W6Ashiba_01",298,230,135);
                art(c,"W6Ashiba_01",676,243,140);
                break;
            case 7:
                for(int i=0;i<3;i++){
                    int x=168+i*310,y=243-(i%2)*26;
                    art(c,"W7Kumo_00",x,y,363);
                    for(int dx=-13;dx<=13;dx+=26)box(c,x+dx-5,y-23,x+dx+5,y-3,5,0xff41314c);
                }
                break;
            case 8:
                for(int i=0;i<4;i++)art(c,"W8Shiro_00",143+i*225,296-i%2*28,230);
                break;
            case 9:
                art(c,"W9BGstar_11",480,260,900);
                for(int i=0;i<21;i++)art(c,"W4Hoshi_06",66+i*40,183+i*61%92,10+i%4*7);
                break;
            }
            c.restore();
        }
        private final long[] stars=new long[3];
        private long life,launch;
        private int seen;
        private final java.util.ArrayList<Flight> flying=new java.util.ArrayList<>();
        private final Paint fx=new Paint(Paint.ANTI_ALIAS_FLAG|Paint.FILTER_BITMAP_FLAG);
        private final RectF rect=new RectF();
        private final class Upper extends View {
            Upper(Context context){super(context);setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);}
            @Override protected void onDraw(Canvas c){
                if(v[0]==5){
                    if(v[11]!=255)return;
                    c.save();c.scale(getWidth()/960f,getHeight()/576f);
                    if(v[1]==6){
                        c.drawColor(0xbb073527);
                        grad(c,94,50,866,526,46,0xff094d0e,0xff072c17);
                        grad(c,100,56,860,520,40,0xff43bd03,0xff138600);
                        grad(c,109,65,851,511,33,0xff219f04,0xff118105);
                        title(c,"新超级路易吉 U",480,165,55);
                        fileLabel(c,"比马力欧篇稍难一些。",480,265,40,WHITE);
                        fileLabel(c,"跳得更高，也更容易打滑。",480,350,40,WHITE);
                    }else if(v[1]==1){
                        int n=v[2]+1;
                        title(c,n+" 人游戏",480,147,58);
                        for(int i=0;i<n;i++)icon(c,faces[i+(v[6]==2?1:0)],480+(2*i-n+1)*92,304,150);
                    }else if(v[1]==4){
                        boolean battle=v[2]==0;
                        title(c,battle?"金币对战":"金币编辑",480,139,58);
                        if(battle)icon(c,token,480,283,150);
                        else icon(c,money,480,283,145);
                        title(c,battle?"2～4 人":"1 人",480,417,42);
                    }
                    c.restore();return;
                }
                if(flying.isEmpty())return;
                c.save();c.scale(getWidth()/960f,getHeight()/576f);
                flights(c,true);
                c.restore();
            }
        }
        private Upper upper;
        void detach(){
            flying.clear();
            if(upper!=null && upper.getParent() instanceof ViewGroup)
                ((ViewGroup)upper.getParent()).removeView(upper);
            upper=null;
        }
        static final class Flight {
            Bitmap sprite;
            float x,y,toX,toY;
            long start;
        }
        void collect(Bitmap bmp,int targetX,int targetY,long now,int[] s){
            if(bmp==null)return;
            Flight f=new Flight();
            f.start=now;f.sprite=bmp;
            f.x=s[18]>0?s[18]:480;f.y=s[19]>0?s[19]:370;
            f.toX=targetX;f.toY=targetY;
            flying.add(f);
            if(upper==null){
                upper=new Upper(host);
                host.addContentView(upper,new ViewGroup.LayoutParams(-1,-1));
            }
            upper.invalidate();
        }
        void flights(Canvas c,boolean top){
            long now=android.os.SystemClock.uptimeMillis();
            for(int i=flying.size()-1;i>=0;i--){
                Flight f=flying.get(i);
                float t=(now-f.start)/510f;
                if(t>=1){if(!top)flying.remove(i);continue;}
                if(top && t>.52f)continue;
                for(int j=9;j>=0;j--){
                    float a=Math.max(0,t-j*.011f),q=a*a*(3-2*a);
                    float x=f.x+(f.toX-f.x)*q;
                    float y=a<.42f?f.y+(576-f.y)*a/.42f-110*(float)Math.sin(Math.PI*a/.42f):
                        576+f.toY*(1-(1-a)*(1-a)/(.58f*.58f));
                    if(!top)y-=576;
                    if(j==0){
                        float r=32+22*a;rect.set(x-r,y-r,x+r,y+r);
                        fx.setColor(WHITE);c.drawBitmap(f.sprite,null,rect,fx);
                    }else{
                        fx.setColor(((10-j)*22<<24)|0xffde42);
                        c.drawCircle(x,y,15-j,fx);
                    }
                }
            }
            if(top){if(!flying.isEmpty())upper.postInvalidateOnAnimation();}
            else if(!flying.isEmpty())postInvalidateOnAnimation();
        }
        void shine(Canvas c,float x,float y,float r,float t){
            if(t<0 || t>=1)return;
            fx.setColor(((int)(255*(1-t))<<24)|0xffe750);
            for(int i=0;i<8;i++){
                double a=i*Math.PI/4+.4*t;
                float dx=x+(float)Math.cos(a)*r*(.6f+t),dy=y+(float)Math.sin(a)*r*(.6f+t);
                float k=13*(1-t);
                c.drawOval(dx-k,dy-k*.25f,dx+k,dy+k*.25f,fx);
                c.drawOval(dx-k*.25f,dy-k,dx+k*.25f,dy+k,fx);
            }
            postInvalidateOnAnimation();
        }
        void events(int[] s){
            long now=android.os.SystemClock.uptimeMillis();
            if(v[0]==0 || s[11]<220 || v[11]<220 || s[1]!=v[1] || s[2]!=v[2]){
                seen=s[7];flying.clear();if(upper!=null)upper.invalidate();
                Arrays.fill(stars,0);life=changed=launch=0;return;
            }
            for(int i=0;i<3;i++)if((s[7]&~seen&(1<<i))!=0){
                stars[i]=now;collect(token,145+i*185,473,now,s);
            }
            seen|=s[7];
            if(s[3]>v[3] && s[3]-v[3]<=5){
                life=now;collect(faces[Math.max(0,Math.min(5,s[13]))],104,640,now,s);
            }
            if(s[16]!=v[16] && s[14]>0 && s[14]<items.length){
                changed=now;collect(items[s[14]],792,451,now,s);
            }
            if(s[17]!=0 && v[17]==0)launch=now;
        }
        void pocket(Canvas c){
            int item=v[14];
            long now=android.os.SystemClock.uptimeMillis();
            float t=(now-changed-510)/330f;
            if(item>0 && item<items.length && t>=0){
                if(v[17]!=0){
                    float k=Math.min(1,(now-launch)/290f);
                    icon(c,items[item],792-312*k,451-530*k*k,118-30*k);
                    shine(c,792,451,68,k);
                }else{
                    float bump=t<1?18*(float)Math.sin(t*Math.PI):0;
                    float hop=0,squash=0;
                    if(t>=1 && v[15]!=0 && !retired && v[11]==255){
                        float phase=((now-changed-840)%1050)/1050f;
                        float u=Math.min(1,phase*1.55f);
                        hop=4*u*(1-u);
                        squash=Math.max(0,1-Math.abs(phase-.66f)*15);
                        postInvalidateOnAnimation();
                    }
                    float y=451-bump*.4f-19*hop+4*squash;
                    c.save();
                    c.scale(1+.09f*squash-.025f*hop,1-.09f*squash+.025f*hop,792,y);
                    icon(c,items[item],792,y,118+bump);
                    c.restore();
                    shine(c,792,451,74,t);
                }
            }
            int col=item!=0 && v[15]!=0 && v[17]==0 && t>=0?0xffffce15:0xff86aadb;
            box(c,712,507,872,544,19,col);
            p.setTextSize(25);p.setTypeface(Typeface.DEFAULT_BOLD);p.setColor(0xff063169);
            c.drawText("SELECT",792,535,p);
        }
        @Override public boolean onTouchEvent(MotionEvent e){
            if(retired || !revealed || v[0]>5)return true;
            if(e.getActionMasked()!=MotionEvent.ACTION_DOWN){
                if(pressed>=0 && (e.getActionMasked()==MotionEvent.ACTION_UP || e.getActionMasked()==MotionEvent.ACTION_CANCEL)){
                    pressed=-1;invalidate();
                }
                return true;
            }
            boolean rotate=getWidth()<getHeight();
            float x=rotate?e.getY()/getHeight():e.getX()/getWidth();
            float y=rotate?1-e.getX()/getWidth():e.getY()/getHeight();
            if(v[0]==4||v[0]==5){
                if(v[3]==1 && v[11]==255 && tapped<0){
                    for(int i=0;i<fileRects.length;i++){
                        if(fileRects[i]==null||!fileRects[i].contains(x*960,y*720))continue;
                        if(v[0]==5 && v[1]==7 && i!=9 && (v[5]&(1<<(i-1)))==0)return true;
                        if(i>=10 && !hasFiles())return true;
                        tapped=i;invalidate();fileTap(v[0]==5?4+v[1]:v[1],i);
                        postDelayed(()->{tapped=-1;invalidate();},145);
                        break;
                    }
                }
                return true;
            }
            if(v[0]==3){
                if(v[11]==255)titleStart();
                return true;
            }
            if(v[0]==2){
                for(int i=0;i<3;i++)if(v[11]==255 && x*960>=32+i*304 && x*960<=320+i*304 && y*720>=580 && y*720<=704){
                    pressed=i;invalidate();mapButton(mapBits[i]);break;
                }
                return true;
            }
            if(x*960>=654 && x*960<=930 && y*720>=387 && y*720<=558 && v[14]!=0 && v[15]!=0 && v[17]==0 && android.os.SystemClock.uptimeMillis()-changed>=510)
                releaseItem();
            return true;
        }
        void number(Canvas c,String s,float x,float y,float step) {
            x-=step*(s.length()-1)*.5f;
            for(int i=0;i<s.length();i++,x+=step){
                char ch=s.charAt(i);
                icon(c,nums[ch=='×'?10:ch=='-'?11:ch-'0'],x,y,step*1.46f);
            }
        }
        void background(Canvas c,int world){
            int sign=SIGN[world];
            grad(c,0,0,960,720,0,0xff02adff,0xff0051ca);
            for(int y=0;y<=752;y+=64)
                for(int x=0;x<=960;x+=64)diamond(c,x,y);
            box(c,0,0,960,138,0,0x4400319e);
            box(c,0,135,960,138,0,0x8832cfff);
            box(c,0,132,960,135,0,0x55002871);
            // Pre-game nameplate
            box(c,30,24,598,119,48,0x48002568);
            box(c,30,18,598,112,47,shade(sign,0.65f));
            grad(c,33,21,595,109,44,shade(sign,1.62f),shade(sign,1.15f));
            box(c,41,29,587,103,37,shade(sign,0.7f));
            grad(c,43,32,585,103,36,shade(sign,0.9f),shade(sign,1.2f));
            for(int x=76;x<=552;x+=476){
                dot(c,x,68,21,shade(sign,1.45f));
                dot(c,x,66,21,shade(sign,0.62f));
                dot(c,x,67,19,shade(sign,1f));
                box(c,x-12,63,x+12,71,2,shade(sign,0.6f));
                box(c,x-4,55,x+4,79,2,shade(sign,0.6f));
            }
            if(v[0]==2)return;
            // Landscape inset
            box(c,30,168,930,370,30,0x66002373);
            box(c,30,160,930,360,30,0xff313441);
            landscape(c,world);
            decor.clear();
            box(c,66,281,894,333,26,0x88ffffff);
            box(c,66,278,894,330,26,0xff233353);
            box(c,69,283,891,328,23,0xff124481);
            for(int i=0;i<=26;i++)dot(c,90+30*i,305,5,0xffb7e5ff);
            box(c,864,193,876,310,6,0xff303441);
            box(c,867,193,873,307,3,0xffffffff);
            dot(c,870,195,12,0xff303441);dot(c,870,195,9,0xffffcf10);
            // Three medals in one recessed tray
            box(c,30,391,630,562,32,0x8843caff);
            grad(c,30,387,630,558,32,0xff0048b9,0xff0055d5);
            for(int i=0;i<3;i++){
                int x=330+185*(i-1);
                dot(c,x,476,72,0x5534bdff);
                dot(c,x,473,72,0xff003e9e);
            }
            box(c,654,394,930,565,31,0x66002773);
            box(c,654,387,930,558,31,0xff323444);
            grad(c,659,392,925,553,26,0xffffffff,0xffd8f6ff);
            box(c,674,403,910,526,22,0xff173773);
            grad(c,676,408,908,526,20,0xff07469d,0xff148eef);
            // White enamel panel
            box(c,30,592,930,705,28,0x66002a76);
            box(c,30,585,930,697,28,0xff343541);
            box(c,35,590,925,692,23,0xffbabfc8);
            grad(c,37,592,923,690,21,0xffffffff,0xffe9fbff);
            for(int x=54;x<=906;x+=852)
                for(int y=608;y<=674;y+=66)dot(c,x,y,5,0xffa5acb2);
            for(int x=286;x<=498;x+=212)box(c,x,608,x+3,674,2,0xffbad6e5);
        }
        private final int[] mapBits={6,10,7};
        private final String[] prompts={"环视","菜单","道具列表"}, keys={"L","+","R"};
        private int pressed=-1;
        private String caption="",place="",kind="";
        private org.json.JSONObject titles;
        private Bitmap card,last;
        private long switched;
        private String label(int[] v,int from,int end){
            StringBuilder b=new StringBuilder();
            for(int i=from;i<end && v[i]!=0;i++)b.append((char)v[i]);
            return b.toString();
        }
        private void atlas(int world){
            titles=new org.json.JSONObject();
            try(java.io.InputStream in=host.getAssets().open("course/atlas"+world+".json")){
                java.io.BufferedReader reader=new java.io.BufferedReader(new java.io.InputStreamReader(in,"UTF-8"));
                titles=new org.json.JSONObject(reader.readLine());
            }catch(IOException|org.json.JSONException ex){Log.w("AcornHUD","course names",ex);}
        }
        private void stopAt(int[] s,int world){
            boolean newWorld=v[0]!=2||v[1]!=world;
            if(newWorld)atlas(world);
            String name=label(s,20,48),code=titles.optString(name,"");
            int n=s[2];
            // Non-course stops can retain the previous TextBox until the next layout pass.
            boolean fork=s[12]==-1;
            if(fork){n=0;s[4]=s[7]=-1;}
            else if(s[6]==0)return;
            if(s[7]<0)code="";
            else if(code.isEmpty() || (n<=9&&!code.equals(Integer.toString(n))) ||
                    (n>9 && Character.isDigit(code.charAt(0))))return;
            boolean course=!code.isEmpty();
            String text=fork?"无关卡信息":course?name:n==38?"起点":n>=32&&n<=34?"奇诺比奥之家":worlds[world];
            boolean change=newWorld||v[12]!=s[12]||(!fork && v[2]!=n)||!text.equals(caption);
            if(v[0]==2 && v[5]!=s[5]){
                menuCloseStart=0;lastPanel=v[5];panelChanged=android.os.SystemClock.uptimeMillis();
            }
            boolean redraw=change||v[4]!=s[4]||v[7]!=s[7]||v[13]!=s[13];
            System.arraycopy(s,0,v,0,v.length);
            v[1]=world;
            if(newWorld)background(new Canvas(backdrop),world);
            if(redraw){
                place=worlds[world];
                if(course)place+="-"+(code.startsWith("TOWER")?"堡垒":code.startsWith("CASTLE")?"城堡":
                    code.startsWith("SECRET")?"隐藏关":code.equals("GHOST")?"幽灵屋":code.equals("AIRSHIP")?"飞行船":code);
                caption=text;kind=code;
                if(change){
                    last=card;switched=android.os.SystemClock.uptimeMillis();
                    card=Bitmap.createBitmap(960,420,Bitmap.Config.ARGB_8888);
                }
                Canvas board=new Canvas(card);
                board.translate(0,-148);
                drawCard(board,world);
            }
            invalidate();
        }
        private Bitmap titleStrip,titleButton,titleStem;
        private final Bitmap[] blossoms=new Bitmap[3];
        private float scroll;
        void titleUpdate(int[] s){
            if(s[0]==5){
                if(v[0]!=5||v[1]!=s[1]||v[4]!=s[4]||v[6]!=s[6]){
                    tapped=-1;
                    arrangeChoices(s[1],s[4],s[6]==2);
                    if(upper==null && (s[1]==1||s[1]==4||s[1]==6)){
                        upper=new Upper(host);
                        host.addContentView(upper,new ViewGroup.LayoutParams(-1,-1));
                    }
                }else if(v[11]==s[11]&&v[2]==s[2]&&v[3]==s[3]&&v[5]==s[5])return;
                System.arraycopy(s,0,v,0,v.length);
                if(upper!=null)upper.invalidate();
                invalidate();return;
            }
            if(s[0]==4){
                if(s[3]==0 && v[0]!=4)return;
                if(v[0]!=4||v[1]!=s[1])buildSelectGuide(s[1]==2);
                else if(v[11]==s[11]&&v[2]==s[2]&&v[3]==s[3]&&v[4]==s[4]&&v[5]==s[5]&&v[6]==s[6])return;
                System.arraycopy(s,0,v,0,v.length);invalidate();return;
            }
            if(titleStrip==null)buildTitle();
            if(s[10]>0)scroll=s[8]*960f/s[10];
            System.arraycopy(s,0,v,0,v.length);
            invalidate();
        }
        private final RectF[] fileRects=new RectF[12];
        // The native selector orders Boost before Challenge, unlike the visible row.
        private final int[] modeTargets={5,4,6};
        private final String[] modes={"课题模式","加倍模式","金币对战"};
        private final String[] modeIcons={"OdaiModeIcon_00","BoostModeIcon_00","CoinBattleIcon_00"};
        private final String[] fileNumbers={"FileNumberOne_00","FileNumberTwo_00","FileNumberThree_00"};
        private int tapped=-1;
        private void buildSelectGuide(boolean dl){
            Canvas c=new Canvas(backdrop);
            grad(c,0,0,960,720,0,dl?0xff00bad6:0xff006eff,dl?0xffd1ffad:0xffb5f9ff);
            for(int y=0;y<720;y+=64)for(int x=0;x<=960;x+=64)diamond(c,x,y);
            for(int row=0;row<3;row++)for(int i=0;i<6;i++)
                art(c,"W1Kusa_00",60+i*194-row*37,590+row*44,310);
            for(int i=0;i<6;i++){
                int x=56+i/3*662+i%3*92,y=601-(i%3==1?28:0);
                box(c,x-4,y,x+4,660,4,0xff5cc325);
                art(c,"W1HappaL_00",x-14,y+51,31);
                art(c,"W1Hana_0"+i%3,x,y,61);
            }
            for(int i=0;i<6;i++)art(c,"W1Kusa_00",40+i*194,686,360);
            Arrays.fill(fileRects,null);
            fileRects[0]=new RectF(38,27,456,113);
            fileRects[10]=new RectF(536,31,718,108);
            fileRects[11]=new RectF(742,31,924,108);
            for(int i=0;i<3;i++){
                int x=36+i*304,y=dl?213:174;
                fileRects[i+1]=new RectF(x,y,x+280,y+195);
                if(!dl)fileRects[modeTargets[i]]=new RectF(x,411,x+280,519);
            }
            fileRects[9]=new RectF(36,598,284,686);
            if(!dl){
                fileRects[8]=new RectF(676,598,924,686);
            }
        }
        private void fileLabel(Canvas c,String text,float x,float y,int size,int ink){
            p.setTypeface(zh);p.setTextSize(size);p.setColor(ink);
            p.getTextBounds(text,0,text.length(),bounds);
            c.drawText(text,x,y-bounds.exactCenterY(),p);
        }
        private void fileKey(Canvas c,String key,float x,float y){
            box(c,x-26,y-23,x+26,y+25,12,0xff192942);
            box(c,x-22,y-19,x+22,y+17,9,0xff3a5069);
            p.setTypeface(Typeface.DEFAULT_BOLD);p.setTextSize(30);p.setColor(WHITE);
            c.drawText(key,x,y+10,p);
        }
        private boolean hasFiles(){return v[4]!=0||v[5]!=0||v[6]!=0;}
        private void filePlate(Canvas c,int x,int y,int w,int h,int round,boolean focus,boolean dl){
            box(c,x,y+9,x+w,y+h+9,round,0x59092c62);
            if(focus){
                box(c,x-8,y-8,x+w+8,y+h+8,round+8,0xff202a40);
                box(c,x-5,y-5,x+w+5,y+h+5,round+5,0xffffcd13);
            }
            box(c,x,y,x+w,y+h,round,0xff25314a);
            box(c,x+4,y+4,x+w-4,y+h-4,round-4,0xff91acc5);
            grad(c,x+5,y+4,x+w-5,y+h-10,round-5,WHITE,focus?0xffffeca2:dl?0xffeaffdb:0xffe1f4ff);
        }
        private static final String[] CAST={"马力欧","路易吉","黄奇诺比奥","蓝奇诺比奥","奇诺比珂","偷天兔"};
        private void arrangeChoices(int step,int first,boolean dl){
            buildSelectGuide(dl);
            Arrays.fill(fileRects,null);
            if(step==1){
                int stride=first==0?224:296;
                for(int i=first;i<4;i++){
                    int x=480+(2*(i-first)-(3-first))*stride/2;
                    fileRects[i]=new RectF(x-stride/2+12,227,x+stride/2-12,458);
                }
            }else if(step==8){
                fileRects[0]=new RectF(64,307,454,452);
                fileRects[1]=new RectF(506,307,896,452);
            }else if(step==7){
                for(int i=1;i<=3;i++){
                    int x=36+304*(i-1);
                    fileRects[i]=new RectF(x,221,x+280,444);
                }
            }else if(step==6){
                fileRects[0]=new RectF(274,393,686,505);
                return;
            }else if(step==5){
                fileRects[9]=new RectF(36,598,261,686);
                return;
            }else if(step==2){
                for(int i=dl?1:0;i<6;i++){
                    int x=dl&&i<3?188+304*(i-1):36+304*(i%3),y=142+211*(i/3);
                    fileRects[i]=new RectF(x,y,x+280,y+184);
                }
            }else{
                for(int i=0;i<2;i++){
                    int x=60+i*440;
                    fileRects[i]=new RectF(x,step==3?412:217,x+400,step==3?523:465);
                }
            }
            if(step!=3)fileRects[9]=new RectF(36,598,261,686);
        }
        private void choices(Canvas c){
            int step=v[1],ink=v[6]==2?0xff075939:0xff143d70;
            title(c,step==8?"冒险提示":step==1?"选择人数":step==2?"选择角色":step==3?"准备好了吗？":step==5?"连接手柄":step==6?"路易吉篇":step==7?(v[4]==1?"选择要删除的存档":"选择要复制的存档"):"选择模式",480,step==2?72:110,56);
            if(step==8){
                if(v[5]>0)title(c,v[5]+" / 17",480,225,46);
                else title(c,"共 17 页",480,219,37);
            }else if(step==6){
                icon(c,faces[1],480,259,155);
            }else if(step==5){
                filePlate(c,68,205,824,264,36,false,false);
                for(int k=0;k<v[4];k++){
                    int x=480+(2*k+1-v[4])*84;
                    dot(c,x,289,56,0xff193457);
                    dot(c,x,289,51,k<v[5]?0xff1cb038:0xff94aec7);
                    title(c,""+(k+1),x,289,53);
                }
                fileLabel(c,"请在其余手柄上按任意键加入",480,407,42,ink);
            }else if(step==3){
                icon(c,faces[v[5]],480,239,145);
                title(c,CAST[v[5]],480,350,43);
            }
            for(int i=0;i<fileRects.length;i++){
                RectF r=fileRects[i];if(r==null)continue;
                boolean focus=(tapped>=0?tapped:v[2])==i;
                int x=(int)r.left,y=(int)r.top+(tapped==i?5:focus?-5:0);
                int w=(int)r.width(),h=(int)r.height(),mid=y+h/2-3,cx=x+w/2;
                filePlate(c,x,y,w,h,30,focus,v[6]==2);
                if(i==9){
                    fileKey(c,"B",x+53,mid);fileLabel(c,"返回",x+143,mid,39,ink);
                }else if(step==8){
                    fileLabel(c,i==0?"上一页":"下一页",cx,mid,49,ink);
                }else if(step==7){
                    boolean used=(v[5]&(1<<(i-1)))!=0;
                    dot(c,cx,mid-32,57,used?(v[4]==1?0xffde2921:0xff2380ce):0xff8ea0b3);
                    art(c,fileNumbers[i-1],cx,mid-32,84);
                    fileLabel(c,used?"存档 "+i:"空白",cx,mid+63,40,used?ink:0xff8292a4);
                }else if(step==6){
                    fileKey(c,"A",cx-73,mid);fileLabel(c,"继续",cx+34,mid,45,ink);
                }else if(step==1){
                    for(int k=0;k<=i;k++)
                        icon(c,faces[k+(v[6]==2?1:0)],cx+(2*k-i)*(i==3?20:25),mid-36,i==0?103:i==3?59:74);
                    fileLabel(c,(i+1)+" 人",cx,mid+58,52,ink);
                }else if(step==2){
                    icon(c,faces[i],cx,mid-25,101);
                    fileLabel(c,CAST[i],cx,mid+55,35,ink);
                }else if(step==3){
                    fileKey(c,i==0?"B":"A",cx-74,mid);
                    fileLabel(c,i==0?"取消":"确定",cx+32,mid,45,ink);
                }else{
                    if(i==0)icon(c,token,cx,mid-31,96);
                    else icon(c,money,cx,mid-31,90);
                    fileLabel(c,i==0?"金币对战":"金币编辑",cx,mid+68,45,ink);
                }
            }
        }
        private void files(Canvas c){
            boolean dl=v[1]==2;
            int ink=dl?0xff075939:0xff143d70;
            if(v[3]>1){
                title(c,v[3]==2?"删除存档":"复制存档",480,185,63);
                box(c,92,267,868,436,42,0xff123762);
                grad(c,98,273,862,430,36,WHITE,0xffdaf4ff);
                fileLabel(c,"请按上屏提示操作",480,319,41,ink);
                fileKey(c,"A",300,387);fileLabel(c,"确定",390,387,35,ink);
                fileKey(c,"B",570,387);fileLabel(c,"取消",660,387,35,ink);
                return;
            }
            for(int position=0;position<fileRects.length;position++){
                int i=position>=4 && position<=6?modeTargets[position-4]:position;
                RectF r=fileRects[i];if(r==null||(i>=10&&!hasFiles()))continue;
                boolean slot=i>=1&&i<=3;
                boolean focus=v[3]!=0 && (tapped>=0?tapped:v[2])==i;
                int x=(int)r.left,y=(int)r.top+(tapped==i?5:focus?-5:0);
                int w=(int)r.width(),h=(int)r.height(),round=slot?30:i==0?43:24;
                filePlate(c,x,y,w,h,round,focus,dl);
                int mid=y+h/2-3;
                if(i==0){
                    grad(c,x+6,y+5,x+w-6,y+h-7,round-6,dl?0xffff6341:0xff7adb16,dl?0xffbc0912:0xff159218);
                    icon(c,faces[dl?0:1],x+57,mid,79);
                    title(c,dl?"切换到马力欧篇":"切换到路易吉篇",x+247,mid,38);
                }else if(slot){
                    int col=dl?0xff14a123:0xffe51d24;
                    int status=v[3+i];
                    dot(c,x+83,y+84,52,0x20033765);
                    dot(c,x+83,y+79,52,col);
                    art(c,fileNumbers[i-1],x+83,y+79,80);
                    if(status==1)art(c,dl?"BalloonDL_00":"Balloon_00",x+199,y+83,132);
                    else if(status==2)icon(c,flags[dl?1:0],x+200,y+90,99);
                    else {
                        dot(c,x+202,y+90,37,dl?0xffdaf6cf:0xffd4edff);
                        box(c,x+177,y+84,x+227,y+96,5,col);
                        box(c,x+196,y+65,x+208,y+115,5,col);
                    }
                    fileLabel(c,status==0?"新建":status==1?"中断档":"继续",x+83,y+156,34,ink);
                }else if(i<=6){
                    art(c,modeIcons[position-4],x+56,mid,100);
                    fileLabel(c,modes[position-4],x+181,mid,37,ink);
                }else if(i<=8){
                    fileLabel(c,"冒险提示",x+w/2,mid,38,ink);
                }else{
                    fileKey(c,i==9?"B":i==10?"L":"R",x+46,mid);
                    fileLabel(c,i==9?"返回标题":i==10?"删除":"复制",x+(i==9?152:119),mid,35,ink);
                }
            }
            if(!hasFiles())title(c,"故事模式",730,68,47);
            if(dl)title(c,"选择存档",480,490,47);
        }
        private void buildTitle(){
            // Two periodic layers, drawn once. Only the camera offset changes at vsync.
            Canvas b=new Canvas(backdrop);
            grad(b,0,0,960,720,0,0xff8a4919,0xff371529);
            java.util.Random rng=new java.util.Random(39);
            for(int row=0;row<10;row++)for(int col=0;col<12;col++){
                int x=col*80+(row%2)*40,y=row*80;
                int r=8+rng.nextInt(20);
                for(int k=-1;k<=1;k++){
                    b.save();b.translate(x+k*960,y);b.rotate(45);
                    box(b,-r,-r,r,r,6,0x16ffcb68);
                    box(b,-r,-r,r,r-5,6,0x380f0813);
                    b.restore();
                }
            }
            titleStrip=Bitmap.createBitmap(960,720,Bitmap.Config.ARGB_8888);
            Canvas c=new Canvas(titleStrip);
            p.setColor(WHITE);
            Bitmap tiles=asset(host,"titleGround");
            Bitmap meadow=asset(host,"titleMeadow");
            if(meadow!=null){
                // Continue the interior tiles, then turn the turf outward at the ceiling.
                Rect src=new Rect();
                for(int i=0;i<24;i++){
                    int x=i*40;
                    for(int row=0;row<2;row++){
                        int tile=(row==0?20:6)+i%12;
                        int u=(tile%32)*64+2,t=(tile/32)*64+2;
                        src.set(u,t,u+60,t+60);
                        dst.set(x,0,x+40,40);
                        c.save();
                        // Petals straddle rows. Mirror both halves about the same seam.
                        c.translate(0,(row+1)*40);c.scale(1,-1);
                        c.drawBitmap(meadow,src,dst,p);
                        c.restore();
                    }
                }
            }
            grad(c,0,80,960,135,0,0x990f0400,0x00100200);
            titleStem=asset(host,"obj_hana_kuki");
            for(int i=0;i<3;i++)blossoms[i]=asset(host,"obj_hana0"+(i+1));
            for(int i=0;i<7;i++){
                int x=120+i*120,y=137+10*(i-3)*(i-3);
                icon(c,money,x,y,66);
            }
            for(int i=0;i<24;i++){
                int x=20+i*40,y=611;
                p.setColor(WHITE);
                if(tiles!=null){
                    for(int k=0;k<2;k++){
                        int u=64*((k==0?5:19)+i%12)+2;
                        Rect src=new Rect(u,2,u+60,62);
                        dst.set(x-20,y+k*55,x+20,y+k*55+55);c.drawBitmap(tiles,src,dst,p);
                    }
                }
            }
            grad(c,0,638,960,720,0,0x0034150b,0x8834150b);
            decor.clear();
            titleButton=Bitmap.createBitmap(728,170,Bitmap.Config.ARGB_8888);
            c=new Canvas(titleButton);
            box(c,4,19,724,166,73,0x790d0614);
            box(c,4,6,724,154,74,0xff14223b);
            grad(c,10,12,718,148,68,0xffffffff,0xff8ac8fc);
            grad(c,17,19,711,139,60,0xff169bff,0xff0044b6);
            grad(c,32,23,696,79,30,0x66ffffff,0x00ffffff);
            title(c,"触摸或按",167,80,49);title(c,"+",418,79,50);
            title(c,"开始",604,80,50);
            for(int i=0;i<2;i++){
                int x=348+i*140;
                box(c,x-40,46,x+40,119,15,0xff142343);
                box(c,x-36,50,x+36,114,11,0xff9fbbce);
                box(c,x-36,49,x+36,106,11,WHITE);
                p.setTextSize(45);p.setTypeface(Typeface.DEFAULT_BOLD);p.setColor(0xff13243a);
                c.drawText(i==0?"L":"R",x,94,p);
            }
        }
        private void titleFlowers(Canvas c,int offset){
            // Fitted to the title actor at 60 Hz: three swings in 200 frames.
            // The head dips twice per swing and rolls after the stalk changes direction.
            double phase=v[9]*(6*Math.PI/200);
            for(int group=0;group<4;group++)for(int j=0;j<2;j++){
                // Render both edges of the repeating strip. A swaying flower can
                // cross either edge before its root reaches the seam.
                int x=Math.floorMod(group*240+100+40*j-offset,960);
                double t=phase-group*.55-j*.23;
                float bend=(float)(12.8*Math.cos(t));
                float height=(float)(37-5.1*Math.cos(2*t));
                float roll=(float)(-24*Math.cos(t-1.19));
                drawFlower(c,x,group,j,bend,height,roll);
                if(x<52)drawFlower(c,x+960,group,j,bend,height,roll);
                if(x>908)drawFlower(c,x-960,group,j,bend,height,roll);
            }
        }
        private void drawFlower(Canvas c,int x,int group,int j,float bend,float height,float roll){
                c.save();c.translate(x,612);
                c.save();
                c.skew(-bend/height,0);
                c.scale(1,height/40);
                icon(c,titleStem,0,-20,40);
                c.restore();
                c.translate(bend,-height);c.rotate(36+roll);
                icon(c,blossoms[(group+j+2)%3],0,0,41);
                c.restore();
        }
        private void startButton(Canvas c){
            // One hop per 100 presented frames. Squash around the bottom rim
            // before launch and on landing, with a short second bounce.
            int frame=v[9]%100;
            float lift=0,squash=0;
            if(frame<7)squash=.052f*(float)Math.sin(frame*Math.PI/7);
            else if(frame<31){
                float t=(frame-7)/24f;
                lift=4*26*t*(1-t);
                squash=-.028f*(float)Math.sin(t*Math.PI);
            }else if(frame<38)squash=.072f*(float)Math.sin((frame-31)*Math.PI/7);
            else if(frame<50){
                float t=(frame-38)/12f;
                lift=4*7*t*(1-t);
            }else if(frame<57)squash=.024f*(float)Math.sin((frame-50)*Math.PI/7);
            p.setColor(WHITE);
            c.save();c.translate(480,446-lift);
            c.scale(1+squash*.34f,1-squash);
            c.drawBitmap(titleButton,-364,-154,p);
            c.restore();
        }
        private void drawTitle(Canvas c){
            p.setColor(WHITE);
            int far=Math.floorMod(Math.round(scroll*.34f),960),near=Math.floorMod(Math.round(scroll),960);
            c.drawBitmap(backdrop,-far,0,p);c.drawBitmap(backdrop,960-far,0,p);
            c.drawBitmap(titleStrip,-near,0,p);c.drawBitmap(titleStrip,960-near,0,p);
            titleFlowers(c,near);
            startButton(c);
        }
        // Draw in local coordinates so the bevel and raised glyph scale together.
        private void questionBlock(Canvas c){
            box(c,41,164,919,452,0,0x62062957);
            c.save();c.translate(480,268);
            box(c,-79,-70,81,89,15,0x5506223c);
            box(c,-80,-79,80,81,13,0xff562b07);
            grad(c,-78,-77,78,78,11,0xffffe884,0xff9b4500);
            grad(c,-76,-75,76,74,10,0xfffff797,0xffd77700);
            box(c,-74,-70,74,70,9,0xffe78b00);
            p.setShader(new LinearGradient(-18,-72,10,69,
                new int[]{0xffffef51,0xffffd60b,0xffffbe00,0xffed8a00},
                new float[]{0,.25f,.68f,1},Shader.TileMode.CLAMP));
            box(c,-72,-71,72,67,8,WHITE);p.setShader(null);
            grad(c,-65,-76,44,-71,3,WHITE,0x00fffab3);
            for(int x=-60;x<=60;x+=120)for(int y=-59;y<=57;y+=116){
                dot(c,x,y+1,4,0xffffec75);
                dot(c,x,y,3.5f,0xff8c4902);
                dot(c,x,y-1,2.5f,0xff5e3104);
            }

            // Broad shoulders, short stem and a separate squared dot.
            path.reset();
            path.moveTo(-39,-18);path.lineTo(-39,-32);
            path.quadTo(-39,-53,-17,-53);path.lineTo(17,-53);
            path.quadTo(39,-53,39,-32);path.lineTo(39,-17);
            path.quadTo(39,-5,27,1);path.lineTo(14,8);
            path.quadTo(12,9,12,13);path.lineTo(12,19);
            path.lineTo(-13,19);path.lineTo(-13,5);
            path.quadTo(-13,-3,-5,-8);path.lineTo(11,-17);
            path.quadTo(14,-19,14,-23);path.lineTo(14,-28);
            path.quadTo(14,-33,9,-33);path.lineTo(-9,-33);
            path.quadTo(-14,-33,-14,-28);path.lineTo(-14,-18);path.close();
            path.addRoundRect(-13,28,12,51,3,3,Path.Direction.CW);
            p.setColor(0x774c2400);c.save();c.translate(2,7);c.drawPath(path,p);c.restore();
            p.setStyle(Paint.Style.STROKE);p.setStrokeWidth(4);
            p.setColor(0xff8d4700);c.save();c.translate(0,3);c.drawPath(path,p);c.restore();
            p.setStyle(Paint.Style.FILL);
            for(int i=4;i>=0;i--){
                c.save();c.translate(0,i);
                p.setColor(i==0?WHITE:0xffd0b476);c.drawPath(path,p);c.restore();
            }
            c.restore();
        }
        private void drawCard(Canvas c,int w){
            box(c,30,161,930,564,34,0x66002373);
            box(c,30,153,930,555,34,0xff172b4d);
            grad(c,35,158,925,550,29,WHITE,0xffc5e8ff);
            clip(c,41,164,919,544,24);
            File file=preview(host,w,v[2],caption);
            boolean regular=!kind.isEmpty()&&v[7]>=0;
            // A cached visit can come from another save or an unsuccessful attempt.
            boolean cleared=v[4]>=0&&(v[4]&0xc0)!=0;
            Bitmap scene=regular&&cleared&&file.isFile()?BitmapFactory.decodeFile(file.getPath()):null;
            if(!regular){
                c.save();c.translate(480,354);c.scale(1.34f,1.34f);c.translate(-480,-308);
            }
            if(scene!=null){
                dst.set(41,164,919,452);p.setColor(WHITE);c.drawBitmap(scene,null,dst,p);
            }else{
                c.save();c.clipRect(41,164,919,452);
                if(w==1){
                    grad(c,41,164,919,452,0,SKY[1],LIGHT[1]);
                    grad(c,41,347,919,452,0,0xff367b52,0xff125442);
                    for(int row=0;row<2;row++){
                        for(int i=0;i<6;i++)art(c,"W1Kusa_00",43+190*i-row*78,322+row*39,272);
                    }
                    for(int i=0;i<6;i++){
                        int x=117+i/3*545+i%3*90,y=274-(i%3==1?47:0);
                        box(c,x-5,y,x+5,366,5,0xff52b922);
                        art(c,"W1HappaL_00",x-18,y+62,37);
                        art(c,"W1HappaR_00",x+19,y+50,36);
                        art(c,"W1Hana_0"+(i+i/3)%3,x,y,79);
                    }
                    for(int i=0;i<6;i++)art(c,"W1Kusa_00",70+190*i,399,278);
                }else{
                    c.translate(480,308);c.scale(1.6f,1.6f);c.translate(-480,-260);
                    landscape(c,w);
                }
                c.restore();
                if(regular&&!cleared)questionBlock(c);
                else if(kind.startsWith("CASTLE")||kind.startsWith("TOWER"))
                    art(c,"WSTCastle_06",480,306,285);
                else if(kind.equals("GHOST"))art(c,"WOTeresa_02",480,265,148);
                else if(kind.equals("AIRSHIP"))art(c,"Hikousen_04",480,266,210);
                if(caption.equals("奇诺比奥之家"))icon(c,items[1],480,270,135);
            }
            if(!regular){
                c.restore();
                grad(c,41,396,919,544,0,0x00052348,0xdd07254f);
                title(c,caption,480,482,56);
                c.restore();decor.clear();return;
            }
            grad(c,41,318,919,452,0,0x00052348,0xc507254f);
            title(c,caption,480,399,Math.min(56,806/Math.max(1,caption.length())));
            grad(c,41,452,919,544,0,WHITE,0xffe1f5ff);
            box(c,41,452,919,456,0,0xffa4c5d7);
            int who=v[13]>=0&&v[13]<6?v[13]:0;
            if(cleared)icon(c,flags[who],112,498,64);
            else art(c,"WorldClearIcon_00",112,498,60);
            p.setTypeface(zh);p.setTextSize(42);p.setColor(cleared?0xff088025:0xff36577d);
            c.drawText(v[4]<0?"关卡情报":cleared?"已通关":"未通关",244,514,p);
            for(int i=0;i<3;i++){
                boolean got=(v[7]&(1<<i))!=0;
                icon(c,got?token:slot,602+i*119,499,got?81:76);
            }
            c.restore();decor.clear();
        }
        private void mapDraw(Canvas c){
            title(c,place,314,66,Math.min(48,409/Math.max(1,place.length())));
            int who=v[13]>=0&&v[13]<6?v[13]:0;
            icon(c,faces[who],699,64,88);
            if(v[3]>=0)number(c,"×"+num(v[3],2),835,65,48);
            float t=Math.min(1,(android.os.SystemClock.uptimeMillis()-switched)/220f);
            p.setColor(WHITE);
            if(last!=null && t<1){
                c.drawBitmap(last,0,148,p);
                p.setAlpha(Math.round(255*t));postInvalidateOnAnimation();
            }else last=null;
            c.drawBitmap(card,0,148,p);p.setAlpha(255);
            for(int i=0;i<3;i++){
                boolean open=v[5]==mapBits[i];
                float blend=Math.min(1,(android.os.SystemClock.uptimeMillis()-panelChanged)/165f);
                float lit=lastPanel==mapBits[i]?1-blend:open?blend:0;
                if(blend<1)postInvalidateOnAnimation();
                c.save();
                c.translate(0,-5*lit);
                int x=32+304*i,y=pressed==i?592:584;
                box(c,x,591,x+288,701,31,0xff143570);
                box(c,x,y,x+288,y+108,31,0xff172b4d);
                box(c,x+5,y+5,x+283,y+103,26,0xff8abbe6);
                grad(c,x+6,y+5,x+282,y+94,25,WHITE,pressed==i?0xffffcd34:Color.rgb(224+Math.round(31*lit),245-Math.round(19*lit),255-Math.round(132*lit)));
                box(c,x+18,y+22,x+88,y+78,18,0xff16243a);
                box(c,x+21,y+24,x+85,y+69,15,0xff38475c);
                p.setTypeface(Typeface.DEFAULT_BOLD);p.setColor(WHITE);p.setTextSize(39);
                c.drawText(open && i!=1?"B":keys[i],x+53,y+62,p);
                p.setTypeface(zh);p.setColor(0xff103c75);p.setTextSize(i==2||open?38:44);
                c.drawText(open?(i==0?"退出环视":i==1?"关闭菜单":"收起道具"):prompts[i],x+182,y+65,p);
                c.restore();
            }
        }
        void foreground(Canvas c){
            int who=v[13]>=0 && v[13]<6?v[13]:0;
            String world=v[1]>0 && v[1]<worlds.length?worlds[v[1]]:"挑战关卡";
            title(c,world,275,66,Math.min(49,284/world.length()));
            number(c,level,275+Math.min(49*world.length(),284)/2+45,63,level.length()>2?32:38);
            icon(c,clock,694,66,71);
            if(v[6]<100)p.setColorFilter(urgent);
            number(c,time,835,65,53);
            p.setColorFilter(null);
            icon(c,flags[who],830,235,79);
            if(route!=null && route.total>0){
                float x=90+780*route.position;
                for(int i=0;i<route.marks.size();i++){
                    float at=90+780*route.marks.get(i)/route.total;
                    dot(c,at,305,10,WHITE);dot(c,at,305,7,0xffffbd00);
                }
                icon(c,faces[who],x,285,106);
            }
            for(int i=0;i<3;i++){
                float hit=(android.os.SystemClock.uptimeMillis()-stars[i]-510)/380f;
                boolean owned=(v[7]&(1<<i))!=0 && hit>=0;
                shine(c,145+i*185,473,92,hit);
                icon(c,owned?token:slot,330+185*(i-1),473,owned?137:127);
            }
            pocket(c);
            icon(c,faces[who],104,640,86);
            number(c,lives,204,639,38);
            icon(c,money,344,640,73);
            number(c,coins,434,640,40);
            number(c,score,701,640,39);
        }
        @Override
        protected void onDraw(Canvas c){
            if(v[0]==0)return;
            if(v[11]==0){c.drawColor(Color.BLACK);return;}
            c.save();
            if(getWidth()<getHeight()){c.translate(getWidth(),0);c.rotate(90);c.scale(getHeight()/960f,getWidth()/720f);}
            else c.scale(getWidth()/960f,getHeight()/720f);
            if(fromIntro && enterAt!=0){
                // Keep the actual patterned intro underneath this opening.
                float t=Math.min(1f,Math.max(0,getDrawingTime()-enterAt)/360f);
                if(t>=1 || v[11]<255)enterAt=0;
                else{
                    path.reset();path.addCircle(480,360,602*t*(2-t),Path.Direction.CW);
                    c.clipPath(path);postInvalidateOnAnimation();
                }
            }
            dst.set(0,0,960,720);p.setColor(WHITE);
            if(v[0]==3)drawTitle(c);
            else {
            c.drawBitmap(backdrop,null,dst,p);
            if(v[0]==7){
                if(courseArt!=null)drawIntro(c);
                float t=Math.min(1,Math.max(0,getDrawingTime()-introAt)/400f);
                if(t<1)postInvalidateOnAnimation();
                c.drawColor((Math.round(255*(1-t))<<24)|(maskColor&0xffffff));
            }else if(v[0]==4 || v[0]==5){
                long now=android.os.SystemClock.uptimeMillis();
                float in=enterAt==0?1f:Math.min(1f,(now-enterAt)/185f);
                float out=exitAt==0?0f:Math.min(1f,(now-exitAt)/145f);
                float offset=22*(1-in)*(1-in)-18*out*out;
                if(out<1){
                    int layer=c.save();
                    c.translate(0,offset);
                    float opacity=(1-out)*(continuousField?1-(1-in)*(1-in):1);
                    if(opacity<1)c.saveLayerAlpha(0,0,960,720,Math.round(255*opacity));
                    if(v[0]==5)choices(c);else files(c);
                    c.restoreToCount(layer);
                    if(in<1 || exitAt!=0)postInvalidateOnAnimation();
                }
            }
            else if(v[0]==2)mapDraw(c);
            else if(v[0]==1){
            foreground(c);
            shine(c,104,640,68,(android.os.SystemClock.uptimeMillis()-life-510)/490f);
            flights(c,false);
            }
            }
            if(cover>0){
                c.save();path.reset();path.addCircle(480,360,602*(1-cover),Path.Direction.CW);
                c.clipOutPath(path);c.drawColor(maskColor);c.restore();
            }
            float aperture=602;
            if(v[0]==2 && v[5]==10 && menuCloseStart!=0){
                // Use the display frame time, independent of game polling and
                // PixelCopy cadence. Finish on black until the selector takes over.
                float remaining=1-Math.min(1,Math.max(0,getDrawingTime()-menuCloseStart)/690f);
                // Match the upper screen's longer tail as the opening narrows.
                aperture=602*remaining*remaining*(1-0.55f*remaining*(1-remaining));
                if(remaining>0)postInvalidateOnAnimation();
            }
            if(v[11]<255 || aperture<602){
                if(helpMask || v[0]==7 || v[0]==1 || v[0]==2 || v[0]==9 || (v[0]==6 && v[1]!=0)){
                    // Same opening as the course iris, centred on the route.
                    path.reset();
                    path.addCircle(480,360,Math.min(602*v[11]/255f,aperture),Path.Direction.CW);
                    c.clipOutPath(path);
                    c.drawColor(Color.BLACK);
                }else c.drawColor((255-v[11])<<24);
            }
            c.restore();
        }
    }
}
