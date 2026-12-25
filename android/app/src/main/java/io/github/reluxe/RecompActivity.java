package io.github.reluxe;

import org.libsdl.app.SDLActivity;

// SDL's activity, with the libraries the runtime (libmain.so, which holds SDL_main) needs loaded first
public class RecompActivity extends SDLActivity {
    // Vulkan retains its original ANativeWindow across HOME. Keep that producer
    // alive and only reparent its layer when Android replaces the SurfaceView.
    @Override protected org.libsdl.app.SDLSurface createSDLSurface(android.content.Context context) {
        if (!android.os.Build.MODEL.contains("RG DDS")) return super.createSDLSurface(context);
        return new org.libsdl.app.SDLSurface(context) {
            private android.view.SurfaceControl layer;
            private volatile android.view.Surface output;

            @Override public void surfaceCreated(android.view.SurfaceHolder holder) {
                android.view.SurfaceControl parent = getSurfaceControl();
                if (layer == null) {
                    android.graphics.Rect size = holder.getSurfaceFrame();
                    layer = new android.view.SurfaceControl.Builder().setName("ReLuxe Vulkan")
                        .setBufferSize(size.width(), size.height()).setParent(parent).build();
                    output = new android.view.Surface(layer);
                }
                try (android.view.SurfaceControl.Transaction tx = new android.view.SurfaceControl.Transaction()) {
                    tx.reparent(layer, parent).setLayer(layer, 1).setVisibility(layer, true).apply();
                }
                super.surfaceCreated(holder);
            }

            @Override protected android.view.Surface getNativeSurface() {
                return output != null ? output : super.getNativeSurface();
            }

            @Override public void surfaceDestroyed(android.view.SurfaceHolder holder) {
                super.surfaceDestroyed(holder);
                if (layer != null) try (android.view.SurfaceControl.Transaction tx = new android.view.SurfaceControl.Transaction()) {
                    tx.setVisibility(layer, false).reparent(layer, null).apply();
                }
            }

            @Override protected void onDetachedFromWindow() {
                super.onDetachedFromWindow();
                if (output != null) { output.release(); output = null; }
                if (layer != null) { layer.release(); layer = null; }
            }
        };
    }

    private CourseScreen lower;
    private volatile android.os.Vibrator motor;
    public void gamePulse(int level,int ms){
        android.os.Vibrator v=motor;
        if(v==null || level<1)return;
        v.vibrate(android.os.VibrationEffect.createOneShot(ms,v.hasAmplitudeControl()?Math.max(1,level/257):-1),
            new android.media.AudioAttributes.Builder().setUsage(android.media.AudioAttributes.USAGE_GAME).build());
    }
    @Override protected void onCreate(android.os.Bundle saved) {
        if(getIntent().getBooleanExtra("isolatedCourse",false)){
            // The old ADB seed can be read but its parent may belong to shell.
            // Create the writable save and its transaction directory as the app.
            java.io.File base=getExternalFilesDir(null);
            if(base==null)throw new IllegalStateException("No external app storage");
            boolean pocketTest=getIntent().getBooleanExtra("isolatedPocket",false);
            java.io.File dir=new java.io.File(base,pocketTest?"course-pocket100":"course-test19");
            java.io.File slot=new java.io.File(dir,"save_0");
            if(!slot.isDirectory() && !slot.mkdirs())throw new IllegalStateException("test directory");
            java.io.File target=new java.io.File(slot,"rp_savedata.dat");
            java.io.File seed=new java.io.File(base,(pocketTest?"course-test19":"course-test12")+"/save_0/rp_savedata.dat");
            if(!target.exists() && seed.isFile()){
                java.io.File tmp=new java.io.File(slot,"seed.tmp");
                try{
                    java.nio.file.Files.copy(seed.toPath(),tmp.toPath(),java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                    if(tmp.length()!=seed.length() || !tmp.renameTo(target))
                        throw new java.io.IOException("Seed copy incomplete");
                }catch(java.io.IOException e){throw new IllegalStateException("Isolated save",e);}
            }
            // A separate one-shot fixture for verifying idle and launch motion.
            if(pocketTest){
                java.io.File pocket=new java.io.File(base,"course-pocket100.acorn-0");
                if(!pocket.exists()){
                    try{java.nio.file.Files.write(pocket.toPath(),new byte[]{6},java.nio.file.StandardOpenOption.CREATE_NEW);}
                    catch(java.io.IOException ex){throw new IllegalStateException("Pocket fixture",ex);}
                }
            }
            try{android.system.Os.setenv("LARECOMP_SAVE_DIR",dir.getAbsolutePath(),true);}
            catch(android.system.ErrnoException e){throw new IllegalStateException(e);}
        }
        super.onCreate(saved);
        if(android.os.Build.MODEL.contains("RG DDS"))
            lower=new CourseScreen(this);
    }
    @Override protected void onResume() {
        if(android.os.Build.MODEL.contains("RG DDS"))
            motor=(android.os.Vibrator)getSystemService(VIBRATOR_SERVICE);
        super.onResume();
        if (lower == null && android.os.Build.MODEL.contains("RG DDS"))
            lower = new CourseScreen(this, true);
    }
    @Override protected void onPause() {
        if (lower != null) { lower.stop(); lower = null; }
        android.os.Vibrator v=motor;motor=null;
        if(v!=null)v.cancel();
        super.onPause();
    }
    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused) {
            android.view.WindowInsetsController bars = getWindow().getInsetsController();
            if (bars != null) {
                bars.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                bars.hide(android.view.WindowInsets.Type.systemBars());
            }
        }
    }
    @Override
    protected String[] getLibraries() {
        return new String[] {"c++_shared", "SDL3", "avutil", "swscale", "avcodec", "avformat", "main"};
    }
}
