// org.liquidglass.dev — Liquid Glass demo. NativeActivity + EGL + GLES 3.0.
// Tuned for Adreno 610 (Snapdragon 680, e.g. Redmi 10C).
// Logs:  adb logcat -s org.liquidglass.dev
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <errno.h>
#include <math.h>
#include <sched.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static const char* kPkg = "org.liquidglass.dev";
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  kPkg, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN,  kPkg, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, kPkg, __VA_ARGS__)
#define LOGD(...) do { if (kVerbose) __android_log_print(ANDROID_LOG_DEBUG, kPkg, __VA_ARGS__); } while (0)

// ---------------- tunables ----------------
static const bool   kVerbose     = true;  // debug-level logs (touch, passes)
static const float  kScale       = 0.8f;  // render scale (HW scaler upsamples): lower = faster
static const int    kBlurDiv     = 4;     // blur resolution divider
static const int    kBlurEvery   = 3;     // refresh blur every N frames (bg moves slowly)
static const double kEcoAfterSec = 3.0;   // no touch for this long -> 30 fps (swap interval 2)
static const double kStatsSec    = 2.0;   // stats log period
static const bool   kPinBigCores = true;  // pin render thread to the fastest cluster (if detectable)

// ---------------- GLSL ----------------
static const char* HDR_VS = "#version 300 es\n";
static const char* HDR_FS = "#version 300 es\nprecision mediump float;\n";

// Shared by bg pass and glass pass: the background is procedural (ALU only, no FBO, no sampling).
// Blob centers come from the CPU as uniforms, so there is no per-pixel sin/cos.
static const char* COMMON = R"(
uniform highp vec2 uQ[3];
uniform highp float uAsp;
float blob(highp vec2 v){ float s = clamp(1.0 - dot(v,v)*25.0, 0.0, 1.0); return s*s*(3.0-2.0*s); }
vec3 bg(highp vec2 uv){
  highp vec2 p = (uv - 0.5) * vec2(uAsp, 1.0);
  vec3 c = mix(vec3(0.04,0.07,0.22), vec3(0.95,0.35,0.45), uv.y);
  c += 0.8*( vec3(1.0,0.292,0.173)*blob(p-uQ[0])
           + vec3(0.292,0.173,0.98)*blob(p-uQ[1])
           + vec3(0.173,0.98,0.427)*blob(p-uQ[2]) );
  highp vec2 fp = fract(p*10.0);
  c += 0.18*(step(0.94,fp.x) + step(0.94,fp.y));
  return c;
}
)";

static const char* VS = R"(
uniform vec4 uRect;
out vec2 vUV;
void main(){
  vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
  vUV = p;
  gl_Position = vec4(mix(uRect.xy, uRect.zw, p), 0.0, 1.0);
})";

static const char* FS_BG = R"(
in highp vec2 vUV; out vec4 o;
void main(){ o = vec4(bg(vUV), 1.0); })";

static const char* FS_BLUR = R"(
in highp vec2 vUV; uniform sampler2D uTex; uniform highp vec2 uTexel; uniform highp float uOff; out vec4 o;
void main(){
  highp vec2 d = uTexel*uOff;
  o = 0.25*( texture(uTex,vUV+vec2( d.x, d.y)) + texture(uTex,vUV+vec2(-d.x, d.y))
           + texture(uTex,vUV+vec2( d.x,-d.y)) + texture(uTex,vUV+vec2(-d.x,-d.y)) );
})";

// Glass: SDF rounded rect, edge refraction, dispersion, frost, rim light.
// Runs only on the panel's bounding quad. Interior (no refraction) takes the 1-eval fast path.
static const char* FS_GLASS = R"(
uniform sampler2D uBlur;
uniform highp vec2 uInv, uC, uH;
uniform highp float uR, uBev;
out vec4 o;
highp float sd(highp vec2 p){ highp vec2 q = abs(p)-uH+uR; return length(max(q,0.0))+min(max(q.x,q.y),0.0)-uR; }
void main(){
  highp vec2 fc = gl_FragCoord.xy;
  highp float d = sd(fc-uC);
  float a = clamp(0.5-d, 0.0, 1.0);
  if(a <= 0.0){ o = vec4(0.0); return; }
  highp vec2 g = vec2(dFdx(d), dFdy(d));
  vec2 n = g*inversesqrt(max(dot(g,g), 1e-6));
  float e = 1.0 - clamp(-d/uBev, 0.0, 1.0);
  float e3 = e*e*e;
  highp float bend = e3*uBev*1.2;
  highp vec2 uv = (fc - n*bend)*uInv;
  vec3 s;
  if(e3 < 0.002){ s = bg(uv); }
  else {
    highp vec2 ds = n*bend*(-0.15)*uInv;
    s = vec3(bg(uv-ds).r, bg(uv).g, bg(uv+ds).b);
  }
  vec3 b = texture(uBlur, uv).rgb;
  vec3 col = mix(s, b, 0.45);
  col = mix(col, vec3(1.0), 0.07);
  const vec2 L = vec2(-0.507, 0.862);
  float rim = 1.0 - smoothstep(0.0, 2.0, -d);
  float nl = dot(n, L);
  col += rim*(0.3 + 0.7*nl*nl)*0.9;
  col += e3*e*0.10;
  o = vec4(col*a, a);
})";

// ---------------- state ----------------
struct Target { GLuint fbo=0, tex=0; int w=0, h=0; };
struct Prog {
  GLuint id=0;
  GLint rect=-1, asp=-1, q=-1, texel=-1, off=-1, inv=-1, c=-1, h=-1, r=-1, bev=-1;
};

static struct {
  EGLDisplay dpy=EGL_NO_DISPLAY; EGLSurface surf=EGL_NO_SURFACE; EGLContext ctx=EGL_NO_CONTEXT;
  int W=0, H=0, swapInt=1;
  Target A, B;
  Prog pBg, pBlur, pGlass;
  bool ready=false, active=true, touch=false;
  float cx=0,cy=0,tx=0,ty=0, hw=0,hh=0, bhw=0,bhh=0;
  double last=0, lastTouch=0;
  unsigned long frameNo=0;
  // stats
  double sT0=0, sCpu=0, sCpuMax=0, sSwap=0, sSwapMax=0; int sN=0;
} g;

static double nowSec(){ timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return ts.tv_sec + ts.tv_nsec*1e-9; }

static void checkGL(const char* where){
  GLenum e; int n=0;
  while((e=glGetError())!=GL_NO_ERROR && n++<4) LOGE("GL error 0x%x at %s", e, where);
}

static GLuint mkShader(GLenum type, const char* hdr, const char* common, const char* body){
  GLuint s = glCreateShader(type);
  const char* src[3] = { hdr, common, body };
  glShaderSource(s,3,src,nullptr); glCompileShader(s);
  GLint ok=0; glGetShaderiv(s,GL_COMPILE_STATUS,&ok);
  if(!ok){ char b[2048]; glGetShaderInfoLog(s,sizeof b,nullptr,b);
           LOGE("%s shader compile failed:\n%s", type==GL_VERTEX_SHADER?"vertex":"fragment", b); }
  return s;
}
static Prog mkProg(const char* name, const char* common, const char* fs){
  Prog p; p.id = glCreateProgram();
  glAttachShader(p.id, mkShader(GL_VERTEX_SHADER,   HDR_VS, "", VS));
  glAttachShader(p.id, mkShader(GL_FRAGMENT_SHADER, HDR_FS, common, fs));
  glLinkProgram(p.id);
  GLint ok=0; glGetProgramiv(p.id,GL_LINK_STATUS,&ok);
  if(!ok){ char b[2048]; glGetProgramInfoLog(p.id,sizeof b,nullptr,b); LOGE("program '%s' link failed:\n%s", name, b); }
  else LOGI("program '%s' ok", name);
  p.rect=glGetUniformLocation(p.id,"uRect"); p.asp=glGetUniformLocation(p.id,"uAsp"); p.q=glGetUniformLocation(p.id,"uQ");
  p.texel=glGetUniformLocation(p.id,"uTexel"); p.off=glGetUniformLocation(p.id,"uOff"); p.inv=glGetUniformLocation(p.id,"uInv");
  p.c=glGetUniformLocation(p.id,"uC"); p.h=glGetUniformLocation(p.id,"uH");
  p.r=glGetUniformLocation(p.id,"uR"); p.bev=glGetUniformLocation(p.id,"uBev");
  return p;
}
static Target mkTarget(const char* name, int w, int h){
  Target t; t.w=w; t.h=h;
  glGenTextures(1,&t.tex); glBindTexture(GL_TEXTURE_2D,t.tex);
  glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,w,h);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
  glGenFramebuffers(1,&t.fbo); glBindFramebuffer(GL_FRAMEBUFFER,t.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t.tex,0);
  GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if(st!=GL_FRAMEBUFFER_COMPLETE) LOGE("FBO '%s' %dx%d incomplete: 0x%x", name,w,h,st);
  else LOGI("FBO '%s' %dx%d ok", name,w,h);
  return t;
}

static void pinBigCores(){
  int n=(int)sysconf(_SC_NPROCESSORS_CONF);
  if(n<2||n>32){ LOGW("pin: unexpected core count %d", n); return; }
  long f[32]; long mx=0;
  for(int i=0;i<n;i++){
    char p[96]; snprintf(p,sizeof p,"/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq",i);
    f[i]=0; FILE* fp=fopen(p,"r");
    if(fp){ if(fscanf(fp,"%ld",&f[i])!=1) f[i]=0; fclose(fp); }
    if(f[i]>mx) mx=f[i];
  }
  if(mx==0){ LOGW("pin: cpufreq not readable, skipped"); return; }
  cpu_set_t set; CPU_ZERO(&set); int c=0;
  for(int i=0;i<n;i++) if(f[i]==mx){ CPU_SET(i,&set); c++; }
  if(c==n){ LOGI("pin: all %d cores equal, skipped", n); return; }
  if(sched_setaffinity(0,sizeof set,&set)==0) LOGI("pin: render thread on %d/%d fastest cores (%ld kHz)", c,n,mx);
  else LOGW("pin: sched_setaffinity failed, errno=%d", errno);
}

static bool initGL(ANativeWindow* win){
  LOGI("initGL");
  g.dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if(!eglInitialize(g.dpy,nullptr,nullptr)){ LOGE("eglInitialize failed 0x%x", eglGetError()); return false; }
  const EGLint ca[] = { EGL_RENDERABLE_TYPE,0x40 /*ES3*/, EGL_SURFACE_TYPE,EGL_WINDOW_BIT,
                        EGL_RED_SIZE,8, EGL_GREEN_SIZE,8, EGL_BLUE_SIZE,8, EGL_NONE }; // no depth/stencil/MSAA
  EGLConfig cfg; EGLint n=0, fmt=0;
  if(!eglChooseConfig(g.dpy,ca,&cfg,1,&n) || n<1){ LOGE("no EGL config 0x%x", eglGetError()); return false; }
  eglGetConfigAttrib(g.dpy,cfg,EGL_NATIVE_VISUAL_ID,&fmt);
  int dw=ANativeWindow_getWidth(win), dh=ANativeWindow_getHeight(win);
  ANativeWindow_setBuffersGeometry(win,(int)(dw*kScale),(int)(dh*kScale),fmt);
  g.surf = eglCreateWindowSurface(g.dpy,cfg,win,nullptr);
  const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION,3, EGL_NONE };
  g.ctx = eglCreateContext(g.dpy,cfg,EGL_NO_CONTEXT,xa);
  if(g.surf==EGL_NO_SURFACE || g.ctx==EGL_NO_CONTEXT){ LOGE("surface/context failed 0x%x", eglGetError()); return false; }
  if(!eglMakeCurrent(g.dpy,g.surf,g.surf,g.ctx)){ LOGE("eglMakeCurrent failed 0x%x", eglGetError()); return false; }
  eglSwapInterval(g.dpy,1); g.swapInt=1;
  eglQuerySurface(g.dpy,g.surf,EGL_WIDTH,&g.W); eglQuerySurface(g.dpy,g.surf,EGL_HEIGHT,&g.H);

  LOGI("GL_VENDOR=%s", (const char*)glGetString(GL_VENDOR));
  LOGI("GL_RENDERER=%s", (const char*)glGetString(GL_RENDERER));
  LOGI("GL_VERSION=%s", (const char*)glGetString(GL_VERSION));
  LOGI("display %dx%d -> surface %dx%d (scale %.2f), blur 1/%d every %d frames", dw,dh,g.W,g.H,kScale,kBlurDiv,kBlurEvery);

  g.pBg=mkProg("bg",COMMON,FS_BG);
  g.pBlur=mkProg("blur","",FS_BLUR);
  g.pGlass=mkProg("glass",COMMON,FS_GLASS);
  glUseProgram(g.pBlur.id);  glUniform1i(glGetUniformLocation(g.pBlur.id,"uTex"),0);
  glUseProgram(g.pGlass.id); glUniform1i(glGetUniformLocation(g.pGlass.id,"uBlur"),0);
  g.A = mkTarget("blurA", g.W/kBlurDiv, g.H/kBlurDiv);
  g.B = mkTarget("blurB", g.W/kBlurDiv, g.H/kBlurDiv);
  glDisable(GL_DEPTH_TEST); glDisable(GL_DITHER);
  checkGL("initGL");

  g.cx=g.tx=g.W*0.5f; g.cy=g.ty=g.H*0.5f;
  g.bhw=g.hw=g.W*0.40f; g.bhh=g.hh=g.W*0.10f;
  g.frameNo=0; g.last=g.lastTouch=g.sT0=nowSec();
  g.sN=0; g.sCpu=g.sCpuMax=g.sSwap=g.sSwapMax=0;
  return true;
}

static void termGL(){
  LOGI("termGL");
  g.ready=false;
  if(g.dpy!=EGL_NO_DISPLAY){
    eglMakeCurrent(g.dpy,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    if(g.ctx!=EGL_NO_CONTEXT) eglDestroyContext(g.dpy,g.ctx);
    if(g.surf!=EGL_NO_SURFACE) eglDestroySurface(g.dpy,g.surf);
    eglTerminate(g.dpy);
  }
  g.dpy=EGL_NO_DISPLAY; g.ctx=EGL_NO_CONTEXT; g.surf=EGL_NO_SURFACE;
}

static inline void quad(GLint loc,float x0,float y0,float x1,float y1){
  glUniform4f(loc,x0,y0,x1,y1); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
}
static void bindTarget(const Target& t){
  glBindFramebuffer(GL_FRAMEBUFFER,t.fbo); glViewport(0,0,t.w,t.h);
  glClear(GL_COLOR_BUFFER_BIT); // tiler hint: no need to load old contents
}
static void blurPass(const Target& dst, const Target& src, float off){
  bindTarget(dst);
  glBindTexture(GL_TEXTURE_2D,src.tex);
  glUniform2f(g.pBlur.texel,1.f/src.w,1.f/src.h); glUniform1f(g.pBlur.off,off);
  quad(g.pBlur.rect,-1,-1,1,1);
}

static void logStats(double now){
  if(now-g.sT0 < kStatsSec || g.sN==0) return;
  double span=now-g.sT0;
  LOGI("fps=%.1f cpu avg/max=%.2f/%.2f ms swap avg/max=%.2f/%.2f ms mode=%s panel=%.0fx%.0f px",
       g.sN/span, g.sCpu/g.sN*1e3, g.sCpuMax*1e3, g.sSwap/g.sN*1e3, g.sSwapMax*1e3,
       g.swapInt==2?"eco30":"full60", g.hw*2, g.hh*2);
  checkGL("stats");
  g.sT0=now; g.sN=0; g.sCpu=g.sCpuMax=g.sSwap=g.sSwapMax=0;
}

static void frame(){
  double t0=nowSec();
  float dt=fminf((float)(t0-g.last),0.05f); g.last=t0;

  // eco mode: idle -> 30 fps
  int want = (!g.touch && t0-g.lastTouch>kEcoAfterSec) ? 2 : 1;
  if(want!=g.swapInt){ eglSwapInterval(g.dpy,want); g.swapInt=want; LOGI("swap interval -> %d (%s)", want, want==2?"eco 30 fps":"60 fps"); }

  // physics: springy follow + press "swell"
  float k=1.f-expf(-dt*16.f), s=g.touch?1.12f:1.f;
  g.cx+=(g.tx-g.cx)*k; g.cy+=(g.ty-g.cy)*k;
  g.hw+=(g.bhw*s-g.hw)*k; g.hh+=(g.bhh*s-g.hh)*k;

  // blob positions on CPU (6 trig calls/frame instead of per-pixel)
  const double T=t0;
  const float q[6]={ (float)(sin(T*0.6)*0.2),         (float)(cos(T*0.5)*0.4),
                     (float)(sin(T*0.6+2.1)*0.2),     (float)(cos(T*0.5+1.7)*0.4),
                     (float)(sin(T*0.6+4.2)*0.2),     (float)(cos(T*0.5+3.4)*0.4) };
  const float asp=(float)g.W/g.H;

  glDisable(GL_BLEND);
  glUseProgram(g.pBg.id);
  glUniform2fv(g.pBg.q,3,q); glUniform1f(g.pBg.asp,asp);

  // 1) blur chain at 1/4 res, refreshed every kBlurEvery frames: bg -> A -> B -> A
  if(g.frameNo%kBlurEvery==0){
    bindTarget(g.A); quad(g.pBg.rect,-1,-1,1,1);
    glUseProgram(g.pBlur.id);
    blurPass(g.B,g.A,1.5f);
    blurPass(g.A,g.B,2.5f);
    glUseProgram(g.pBg.id);
    LOGD("blur refreshed (frame %lu)", g.frameNo);
  }

  // 2) screen: bg drawn directly (no full-res FBO, no blit), glass blended on top
  glBindFramebuffer(GL_FRAMEBUFFER,0); glViewport(0,0,g.W,g.H); glClear(GL_COLOR_BUFFER_BIT);
  quad(g.pBg.rect,-1,-1,1,1);

  glUseProgram(g.pGlass.id);
  glBindTexture(GL_TEXTURE_2D,g.A.tex);
  glEnable(GL_BLEND); glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
  glUniform2fv(g.pGlass.q,3,q); glUniform1f(g.pGlass.asp,asp);
  glUniform2f(g.pGlass.inv,1.f/g.W,1.f/g.H);
  glUniform2f(g.pGlass.c,g.cx,g.cy);
  glUniform2f(g.pGlass.h,g.hw,g.hh);
  glUniform1f(g.pGlass.r,g.hh);
  glUniform1f(g.pGlass.bev,g.hh*0.9f);
  const float pad=3.f;
  quad(g.pGlass.rect,
       (g.cx-g.hw-pad)/g.W*2-1,(g.cy-g.hh-pad)/g.H*2-1,
       (g.cx+g.hw+pad)/g.W*2-1,(g.cy+g.hh+pad)/g.H*2-1);

  double t1=nowSec();
  if(!eglSwapBuffers(g.dpy,g.surf)) LOGE("eglSwapBuffers failed 0x%x", eglGetError());
  double t2=nowSec();

  g.frameNo++;
  double cpu=t1-t0, sw=t2-t1;
  g.sN++; g.sCpu+=cpu; g.sSwap+=sw;
  if(cpu>g.sCpuMax) g.sCpuMax=cpu;
  if(sw>g.sSwapMax) g.sSwapMax=sw;
  logStats(t2);
}

static int32_t onInput(android_app*, AInputEvent* e){
  if(AInputEvent_getType(e)!=AINPUT_EVENT_TYPE_MOTION) return 0;
  int act=AMotionEvent_getAction(e)&AMOTION_EVENT_ACTION_MASK;
  float x=AMotionEvent_getX(e,0)*kScale, y=g.H-AMotionEvent_getY(e,0)*kScale;
  // keep panel fully on screen
  if(x<g.bhw) x=g.bhw; if(x>g.W-g.bhw) x=g.W-g.bhw;
  if(y<g.bhh) y=g.bhh; if(y>g.H-g.bhh) y=g.H-g.bhh;
  g.tx=x; g.ty=y;
  bool down=(act!=AMOTION_EVENT_ACTION_UP && act!=AMOTION_EVENT_ACTION_CANCEL);
  if(down!=g.touch) LOGD("touch %s at %.0f,%.0f", down?"down":"up", x, y);
  g.touch=down; g.lastTouch=nowSec();
  return 1;
}

static void onCmd(android_app* a, int32_t cmd){
  switch(cmd){
    case APP_CMD_INIT_WINDOW: LOGI("APP_CMD_INIT_WINDOW"); if(a->window) g.ready=initGL(a->window); break;
    case APP_CMD_TERM_WINDOW: LOGI("APP_CMD_TERM_WINDOW"); termGL(); break;
    case APP_CMD_RESUME:      LOGI("APP_CMD_RESUME"); g.active=true; g.last=g.lastTouch=nowSec(); break;
    case APP_CMD_PAUSE:       LOGI("APP_CMD_PAUSE (rendering stopped)"); g.active=false; break;
    case APP_CMD_LOW_MEMORY:  LOGW("APP_CMD_LOW_MEMORY"); break;
    case APP_CMD_DESTROY:     LOGI("APP_CMD_DESTROY"); break;
    default: LOGD("APP_CMD %d", cmd); break;
  }
}

void android_main(android_app* app){
  LOGI("start, package %s", kPkg);
  if(kPinBigCores) pinBigCores();
  app->onAppCmd=onCmd; app->onInputEvent=onInput;
  while(!app->destroyRequested){
    int ev; android_poll_source* src;
    bool run=g.ready && g.active;
    while(ALooper_pollOnce(run?0:-1,nullptr,&ev,(void**)&src)>=0){
      if(src) src->process(app,src);
      if(app->destroyRequested){ termGL(); return; }
      run=g.ready && g.active;
    }
    if(g.ready && g.active) frame();
  }
  termGL();
}
