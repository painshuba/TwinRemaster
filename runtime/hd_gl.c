/* The remastered picture with the graphics chip (OpenGL ES 3): everything here runs on the drawing thread of hd.c.
 *
 * A frame: the shadow map; the solid polygons with their normals and depths; contact shading from those; the see-through polygons;
 * outlines and fog; then, for each screen at its own resolution, the DS's 2D layers with the 3D picture among them. */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include "hd_int.h"
#include "hd_gles.h"

static EGLDisplay dpy;
static EGLConfig cfg;
static EGLContext ctx;
static EGLSurface idle, win[2];

/* ---- shaders ---- */
#define VERSION "#version 300 es\n"
#define HEAD VERSION PREC
#define PREC "precision highp float;precision highp int;precision highp usampler2D;precision highp sampler2D;precision highp sampler2DShadow;\n"
static const char vs_full[] = HEAD "out vec2 q;void main(){vec2 p=vec2(float(gl_VertexID&1)*4.-1.,float(gl_VertexID>>1)*4.-1.);q=p*.5+.5;gl_Position=vec4(p,0.,1.);}";

/* f: for the sun a world wrapped round a cylinder is laid out flat, or its shadows would swing as things roll towards the viewer */
static const char vs_scene[] = PREC
"layout(location=0)in vec3 p;layout(location=1)in vec3 n;layout(location=2)in vec2 uv;layout(location=3)in vec4 c;layout(location=4)in vec3 f0;\n"
"uniform mat4 P;uniform vec4 vp;uniform mat4 L;uniform float bias;uniform vec3 pull;uniform vec3 roll;uniform float ground,own;uniform vec3 sunv;\n"
"out vec3 vn;out vec3 fn;out vec2 t;out vec4 col;out float w;out float wd;out vec3 sp;out vec3 pos;\n"
"void main(){vec4 k=P*vec4(p,1.);\n"
/* a layer lying on another: as if that much nearer, by the distance the DS allows; the ground: a little further off than what lies on it */
"if(pull.x!=0.)k.z=(pull.z/max(k.w-pull.x,k.w*.5)-pull.y)*k.w;gl_Position=vec4(k.xy*vp.xy+vp.zw*k.w,k.z,k.w);vn=n;t=uv;col=c;w=k.w;wd=k.w-pull.x;pos=p;vec3 f=f0,fm=n;if(roll.z>0.){vec2 u=normalize(p.yz-roll.xy);fm=vec3(n.x,dot(n.yz,u),dot(n.yz,vec2(-u.y,u.x)));}if(ground>0.){fm=vec3(0.,1.,0.);if(abs(f.y)<.3)f.y=0.;}fn=fm;sp=(L*vec4(f+fm*bias+sunv*own,1.)).xyz*.5+.5;}";
static const char fs_scene[] = PREC
"in vec3 vn;in vec3 fn;in vec2 t;in vec4 col;in float w;in float wd;in vec3 sp;in vec3 pos;\n"
"layout(location=0)out vec4 o;layout(location=1)out vec4 a1;\n"
"uniform sampler2D tex;uniform sampler2DShadow sh;uniform vec3 toon[32];uniform float noise;\n"
"uniform int mode,hastex,high,cutout,part,lit;uniform float alpha,ref,id,shade,smap;uniform vec3 sun;uniform vec4 lim;uniform float ground;\n"
/* nine reads that weigh 5 x 5 places of the map like a tent: no steps, wherever its grid lies */
"float soft(vec3 p){vec2 u=p.xy/smap,b=floor(u+.5),f=u+.5-b;vec2 a0=4.-3.*f,a1=vec2(7.),a2=1.+3.*f;b-=.5;\n"
" vec3 ux=vec3((3.-2.*f.x)/a0.x-2.,(3.+f.x)/7.,f.x/a2.x+2.),uy=vec3((3.-2.*f.y)/a0.y-2.,(3.+f.y)/7.,f.y/a2.y+2.),wx=vec3(a0.x,a1.x,a2.x),wy=vec3(a0.y,a1.y,a2.y);float s=0.;\n"
" for(int y=0;y<3;y++)for(int x=0;x<3;x++)s+=wx[x]*wy[y]*texture(sh,vec3((b+vec2(ux[x],uy[y])+.5-.5)*smap,p.z));return s/144.;}\n"
"void main(){\n"
"\n#ifdef SAMPLES\n"
" gl_SampleMask[0]=15;\n"
"#endif\n"
" vec4 x=vec4(1.);vec3 v=col.rgb;float a=alpha;\n"
" if(mode==2)v=toon[int(col.r*31.+.5)];\n"
" vec3 r=v;\n"
" if(hastex==1){x=texture(tex,clamp(t,lim.xy,lim.zw));\n"
"  if(cutout==1){\n"
"#ifdef SAMPLES\n"
/* the edge of a cut-out picture runs through the pixel: it covers that share of its samples */
"   float g=clamp((x.a-.5)/max(fwidth(x.a),.02)+.5,0.,1.);int m=int(g*4.+.5);if(m==0)discard;gl_SampleMask[0]=m==4?15:m==3?7:m==2?5:1;x.a=1.;\n"
"#else\n"
"   x.a=x.a<.5?0.:1.;\n"
"#endif\n"
"  }\n"
"  if(mode==1)r=mix(v,x.rgb,x.a);else{r=v*x.rgb;a*=x.a;if(mode==2&&high==1)r=min(r+v,1.);}}\n"
" if(a<=ref)discard;\n"
" if(part==1&&a<.985)discard;if(part==2&&a>=.985)discard;\n"
" vec3 N=normalize(vn);\n"
" if(lit==1&&shade>0.){float d=dot(normalize(fn),sun),s=1.;\n"
"  if(all(greaterThan(sp,vec3(0.)))&&all(lessThan(sp,vec3(1.)))){s=soft(sp);vec2 e=min(sp.xy,1.-sp.xy);s=mix(1.,s,smoothstep(0.,.05,min(e.x,e.y)));}\n"
"  s=min(s,smoothstep(-.1,.3,d));r*=1.+shade*(.22*s-(1.-s));}\n"
" if(part==3)a*=smoothstep(0.,1.,col.a)/smoothstep(0.,1.,.502)*.5;o=vec4(r*a,a);a1=vec4(N.xy,lit==1?w:-w,id+(N.z<0.?512.:0.)+ground*1024.);\n"
"#ifdef DEPTHW\n"
" gl_FragDepth=(wd+noise*(fract(sin(dot(floor(gl_FragCoord.xy),vec2(12.9898,78.233)))*43758.5453)-.5))/4096.;\n"
"#endif\n"
"}";
static const char vs_sun[] = HEAD "layout(location=4)in vec3 f;layout(location=2)in vec2 uv;uniform mat4 L;out vec2 t;void main(){t=uv;gl_Position=L*vec4(f,1.);}";
static const char fs_sun[] = HEAD "in vec2 t;uniform sampler2D tex;uniform int hastex;void main(){if(hastex==1&&texture(tex,t).a<.5)discard;}";

/* contact shading: how much of the space above a point is filled, from the depths around it */
static const char fs_ao[] = HEAD
"in vec2 q;out vec4 o;uniform sampler2D g,d0;uniform vec4 un;uniform vec2 asp;uniform float wide;\n"
/* rows of ground do not quite meet, and the step is not to be seen: ground is shaded only by what stands higher than such a step.
 * the distance from the depth buffer, as the other copy is too coarse for a flat floor */
"float far(vec2 u){float z=texture(d0,u).r;return z>=un.w?-1.:(un.z==0.?z*4096.:un.z/(z*2.-1.+asp.y))*wide;}\n"
"vec3 at(vec2 u,float w){return vec3((u*2.-1.)*un.xy*w,-w);}\n"
"void main(){vec4 c=texture(g,q);float w=far(q);if(c.z<=0.||c.z>5e4||w<=0.){o=vec4(1.);return;}\n"
" vec3 N=vec3(c.xy,sqrt(max(0.,1.-dot(c.xy,c.xy))));bool gr=c.w>=1024.;if((int(c.w)&512)!=0)N.z=-N.z;\n"
" vec3 p=at(q,w);float R=.045,wr=R*2.*un.y*w,s=0.;\n"
" ivec2 m=ivec2(gl_FragCoord.xy)&3;float ph=float((m.x*5+m.y*2+m.x*m.y*4)&15)/16.*6.2832;\n"
" for(int i=0;i<12;i++){float k=(float(i)+.5)/12.,an=ph+float(i)*2.39996;vec2 u=q+vec2(cos(an),sin(an))*vec2(asp.x,1.)*R*sqrt(k)*(.3+.7*k);\n"
"  float z=far(u);if(z<=0.)continue;vec3 d=at(u,z)-p;float l=length(d);\n"
"  s+=max(0.,(dot(d,N)-(gr?.2:0.))/max(l,1e-6)-.12)*max(0.,1.-l/wr);}\n"
" o=vec4(clamp(1.-s*.26,0.,1.));}";
static const char fs_blur[] = HEAD
"in vec2 q;out vec4 o;uniform sampler2D ao,g;uniform vec2 px;\n"
"void main(){float w=abs(texture(g,q).z),s=0.,n=0.;for(int y=-2;y<2;y++)for(int x=-2;x<2;x++){vec2 u=q+(vec2(x,y)+.5)*px;float k=abs(texture(g,u).z);\n"
" float m=max(0.,1.-abs(k-w)/(w*.04))+1e-3;s+=texture(ao,u).r*m;n+=m;}o=vec4(s/n);}";
/* the shading onto the picture, times two so that it can brighten: a light edge where something stands before a farther thing, towards the sun */
static const char fs_shade[] = HEAD
"in vec2 q;out vec4 o;uniform sampler2D ao,g;uniform vec2 to;uniform float rim;\n"
"void main(){vec4 c=texture(g,q);if(c.z<=0.||c.z>5e4){o=vec4(.5);return;}\n"
" float f=texture(ao,q).r,z=abs(texture(g,q+to).z),z2=abs(texture(g,q+to*.5).z);\n"
" f*=1.+rim*(step(c.z*1.05,z)*.5+step(c.z*1.05,z2)*.5);o=vec4(vec3(f*.5),.5);}";
/* outlines and fog, as the DS has them */
static const char fs_post[] = HEAD
"in vec2 q;out vec4 o;uniform sampler2D c,g,d;uniform vec2 dc;float ds(float z){return dc.x==0.?z:dc.x/((z*2.-1.+dc.y)*4096.);}\n"
"uniform int edge,fog,fogalpha;uniform vec3 ecol[8];uniform vec4 fcol;uniform float dens[32];uniform float foff,fstep,rid;uniform vec2 px;\n"
"void main(){o=texture(c,q);vec4 a=texture(g,q);int k=int(a.w)&511,id=k&63;float z=ds(texture(d,q).r);\n"
" if(edge==1&&(k&64)!=0){bool m=false;for(int i=0;i<4;i++){vec2 u=q+px*vec2(float(i==0)-float(i==1),float(i==2)-float(i==3));\n"
"   float nz=ds(texture(d,u).r);int n=int(texture(g,u).w)&63;m=m||(n!=id&&z<nz);}if(m)o=vec4(ecol[id>>3],1.);}\n"
" if(fog==1&&(k&128)!=0){float b=z*32768.,e;if(b<foff+fstep)e=dens[0];else if(fstep<=0.||b>=foff+fstep*32.)e=dens[31];\n"
"   else{float n=(b-foff)/fstep-1.;int i=int(n);e=mix(dens[i],dens[min(i+1,31)],fract(n));}\n"
"   float na=mix(o.a,fcol.a,e);vec3 r=o.a>0.?o.rgb/o.a:o.rgb;if(fogalpha==0)r=mix(r,fcol.rgb,e);o=vec4(r*na,na);}}";
static const char fs_rear[] = HEAD "in vec2 q;out vec4 o;uniform sampler2D c;uniform vec4 m;void main(){o=texture(c,fract(vec2((q.x-.5)*m.z+128.+m.x,192.-q.y*192.+m.y)/256.));o.rgb*=o.a;}";

/* a texture enlarged with a cubic filter, and painted: hd_tex.c's bicubic and kuwahara */
static const char fs_up[] = HEAD
"out vec4 o;uniform sampler2D t;uniform vec4 z;uniform vec2 rep;\n"
"vec4 wt(float f,float b){float c=(1.-b)*.5;vec4 d=vec4(1.+f,f,1.-f,2.-f),r;for(int i=0;i<4;i++){float x=d[i];\n"
" r[i]=(x<1.?(12.-9.*b-6.*c)*x*x*x+(-18.+12.*b+6.*c)*x*x+6.-2.*b:(-b-6.*c)*x*x*x+(6.*b+30.*c)*x*x+(-12.*b-48.*c)*x+8.*b+24.*c)/6.;}return r;}\n"
"int at(int v,int n,float r){return r>.5?(v+n)%n:clamp(v,0,n-1);}\n"
"void main(){vec2 p=gl_FragCoord.xy/z.z-.5,b=floor(p),f=p-b;vec4 wx=wt(f.x,z.w),wy=wt(f.y,z.w),ax=wt(f.x,1.),ay=wt(f.y,1.);vec4 s=vec4(0.);\n"
" for(int y=0;y<4;y++)for(int x=0;x<4;x++){vec4 c=texelFetch(t,ivec2(at(int(b.x)+x-1,int(z.x),rep.x),at(int(b.y)+y-1,int(z.y),rep.y)),0);s+=vec4(c.rgb*wx[x]*wy[y],c.a*ax[x]*ay[y]);}\n"
" o=clamp(s,0.,1.);}";
static const char fs_kuw[] = HEAD
"out vec4 o;uniform sampler2D t;uniform vec4 z;\n"
"int at(int v,int n,float r){return r>.5?(v+n)%n:clamp(v,0,n-1);}\n"
"void main(){ivec2 p=ivec2(gl_FragCoord.xy);float best=1e9;vec3 r=vec3(0.);\n"
" for(int q=0;q<4;q++){ivec2 a=p+ivec2((q&1)==1?0:-3,q>1?0:-3);vec3 s=vec3(0.),d=vec3(0.);\n"
"  for(int y=0;y<4;y++)for(int x=0;x<4;x++){vec3 c=texelFetch(t,ivec2(at(a.x+x,int(z.x),z.z),at(a.y+y,int(z.y),z.w)),0).rgb;s+=c;d+=c*c;}\n"
"  s/=16.;d=d/16.-s*s;float v=d.r+d.g+d.b;if(v<best-1e-6){best=v;r=s;}}\n"
" o=vec4(r,texelFetch(t,p,0).a);}";

static const char vs_pick[] = "#version 320 es\nvoid main(){gl_Position=vec4(float(gl_VertexID&1)*4.-1.,float(gl_VertexID>>1)*4.-1.,0.,1.);}";
static const char fs_pick[] = "#version 320 es\nprecision highp float;precision highp sampler2DMS;uniform sampler2DMS t;out vec4 o;void main(){o=texelFetch(t,ivec2(gl_FragCoord.xy),0);}";

/* rounding off pixel steps: Scale2x on the notes (see hd.c), which here are places in the picture as whole numbers */
static const char fs_grow[] = HEAD
"out uint o;uniform usampler2D rec,line,idx;uniform int first;\n"
"uint key(uint i){ivec2 p=ivec2(int(i&255u),int(i>>8));uvec2 r=texelFetch(rec,p,0).xy;uint fl=r.y>>24,ps=(r.y>>16)&255u;\n"
" if((texelFetch(line,ivec2(0,p.y),0).y&1u)!=0u&&ps==0u&&(fl&2u)!=0u)return 0xFFFFFFFFu;\n"
" return(r.x&0xFFFFu)|((r.y&255u)<<16)|(ps==0u?1u<<20:0u)|((fl&12u)<<21);}\n"
"uint at(ivec2 p){if(first==1){p=clamp(p,ivec2(0),ivec2(255,191));return uint(p.y*256+p.x);}return texelFetch(idx,clamp(p,ivec2(0),ivec2(511,383)),0).r;}\n"
"void main(){ivec2 f=ivec2(gl_FragCoord.xy),p=f>>1,s=(f&1)*2-1;uint e=at(p),H=at(p+ivec2(s.x,0)),V=at(p+ivec2(0,s.y)),H2=at(p-ivec2(s.x,0)),V2=at(p-ivec2(0,s.y));\n"
" uint kh=key(H),kv=key(V);o=(kh==kv&&kv!=key(V2)&&kh!=key(H2))?H:e;}";

static const char fs_screen[] = HEAD
"out vec4 o;uniform usampler2D rec,line,idx;uniform sampler2D c3,fb;uniform vec4 v;uniform vec2 ext;uniform int smooth2,orig,has3;\n"
"vec3 c5(uint c){vec3 k=vec3(float(c&31u),float((c>>5)&31u),float((c>>10)&31u));return floor(k*8.+k/4.)/255.;}\n"
"vec3 show(uvec2 r,uvec4 H,vec4 t){\n"
" uint id1=r.y&255u,id2=(r.y>>8)&255u,ps=(r.y>>16)&255u,fl=r.y>>24;vec3 c1=c5(r.x),c2=c5(r.x>>16);bool d3=false;float a=t.a;\n"
" vec3 c0=c1;\n"
" if((H.y&1u)!=0u&&has3==1&&ps<2u&&a>.01){vec3 k=t.rgb/a;if(ps==0u){c2=c1;id2=id1;c1=k;id1=0u;d3=true;}else{c2=k;id2=0u;}}\n"
" uint B=H.x&0xFFFFu;float ea=float((H.y>>8)&31u)/16.,eb=float((H.y>>16)&31u)/16.,ey=float((H.y>>24)&31u)/16.;uint ef=(H.y>>1)&3u;\n"
" vec3 c=c1;bool f1=((B>>id1)&1u)!=0u,f2=((B>>(8u+id2))&1u)!=0u;\n"
" if((fl&1u)!=0u){\n"
"  if(id1==4u&&!d3&&(fl&12u)!=0u&&f2){float k=(float(fl>>4)+1.)/16.;c=(fl&8u)!=0u?mix(c2,c1,k):c1*ea+c2*eb;}\n"
"  else if(ef==1u&&f1&&f2)c=d3?mix(c2,c1,a):c1*ea+c2*eb;\n"
"  else if(ef==2u&&f1)c=mix(c1,vec3(1.),ey);else if(ef==3u&&f1)c=c1*(1.-ey);}\n"
/* the smooth rim of a 3D shape lets what is behind it through, which the DS, without such rims, does only when told to */
" if(d3&&a<1.&&!(ef==1u&&f1&&f2&&(fl&1u)!=0u))c=mix(c0,c,smoothstep(0.,1.,a));\n"
" uint mb=H.z&255u;float mf=float((H.z>>8)&31u)/16.;if(mb==1u)c=mix(c,vec3(1.),mf);else if(mb==2u)c*=1.-mf;return min(c,1.);}\n"
"void main(){vec2 d=vec2((gl_FragCoord.x-v.x)/v.z,(v.y-gl_FragCoord.y)/v.z)+vec2(128.,96.);\n"
" if(abs(d.x-128.)>ext.x||abs(d.y-96.)>96.){o=vec4(0.,0.,0.,1.);return;}\n"
" float q=orig==0&&smooth2==1?4.:1.;vec2 g=d*q-.5,b=floor(g),f=clamp((g-b-.5)*max(v.z/q,1.)+.5,0.,1.);vec3 s=vec3(0.);\n"
" int ly=clamp(int(d.y),0,191);uvec4 H=texelFetch(line,ivec2(0,ly),0);vec4 t=vec4(0.);\n"
" if(orig==0&&has3==1&&(H.y&1u)!=0u){float ho=float((H.x>>16)&511u);if(ho>=256.)ho-=512.;vec2 u=vec2((d.x+ho-128.)/(2.*ext.y)+.5,1.-d.y/192.);if(u.x>=0.&&u.x<=1.)t=texture(c3,u);}\n"
" uvec2 l=uvec2(0u);vec3 lc=vec3(0.);\n"
" for(int i=0;i<4;i++){ivec2 k=ivec2(b)+ivec2(i&1,i>>1);float m=((i&1)==1?f.x:1.-f.x)*((i>>1)==1?f.y:1.-f.y);if(m<=0.)continue;\n"
"  k=clamp(k,ivec2(0),ivec2(256,192)*int(q)-1);vec3 c;\n"
"  if(orig==1)c=texelFetch(fb,k,0).bgr;else{if(q>1.){uint j=texelFetch(idx,k,0).r;k=ivec2(int(j&255u),int(j>>8));}uvec2 R=texelFetch(rec,k,0).xy;\n"
/* beside the DS's own picture: a plain bar goes on, but part of a drawing would be drawn out into stripes */
"   if(abs(d.x-128.)>128.&&has3==1&&(R.y>>16&255u)-1u<2u){uvec2 J=texelFetch(rec,ivec2(k.x<128?k.x+5:k.x-5,k.y),0).xy;if((R.y>>24&13u)!=0u||J.x!=R.x||J.y!=R.y)R.y&=0xFF00FFFFu;}\n"
"   c=show(R,H,t);}\n"
"  s+=c*m;}\n"
" o=vec4(s,1.);}";

typedef struct { GLuint p; GLint u[40]; } Prog;
static int depth_w, es32;             /* es32: OpenGL ES 3.2, which can smooth edges the way this needs */
float gl_noise;                         /* tests: depths off by up to this much, in distance, to find surfaces that share a place */
enum { U_P, U_VP, U_L, U_BIAS, U_TOON, U_MODE, U_HASTEX, U_HIGH, U_CUTOUT, U_PART, U_WBUF, U_LIT, U_ALPHA, U_REF, U_ID, U_SHADE, U_SMAP, U_SUN, U_PULL, U_LIM, U_NOISE, U_ROLL, U_GROUND, U_OWN, U_SUNV };
static const char *const scene_names[] = {"P", "vp", "L", "bias", "toon", "mode", "hastex", "high", "cutout", "part", "wbuf", "lit", "alpha", "ref", "id", "shade", "smap", "sun", "pull", "lim", "noise", "roll", "ground", "own", "sunv", 0};
static Prog scenes[2], sunp;            /* scenes[1] writes the DS's own kind of depth, which is slower */
static GLuint p_up, p_kuw, f_tex, t_mid, p_ao, p_blur, p_shade, p_post, p_rear, p_grow, p_screen;

static GLuint shader(GLenum kind, const char *src) {
    GLuint s = glCreateShader(kind);
    GLint ok = 0;
    const char *part[2] = {src[0] == '#' ? "" : es32 ? depth_w ? "#version 320 es\n#define SAMPLES\n#define DEPTHW\n" : "#version 320 es\n#define SAMPLES\n" : depth_w ? VERSION "#define DEPTHW\n" : VERSION, src};
    glShaderSource(s, 2, part, 0); glCompileShader(s); glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char l[800] = ""; glGetShaderInfoLog(s, sizeof l, 0, l); fprintf(stderr, "hd: a shader does not compile: %s\n%.200s\n", l, src + sizeof HEAD - 1); return 0; }
    return s;
}
static GLuint program(const char *vs, const char *fs) {
    GLuint a = shader(GL_VERTEX_SHADER, vs), b = shader(GL_FRAGMENT_SHADER, fs), p;
    GLint ok = 0;
    if (!a || !b) return 0;
    p = glCreateProgram();
    glAttachShader(p, a); glAttachShader(p, b); glLinkProgram(p); glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char l[800] = ""; glGetProgramInfoLog(p, sizeof l, 0, l); fprintf(stderr, "hd: a shader program does not link: %s\n", l); return 0; }
    return p;
}
static GLint uni(GLuint p, const char *n) { return glGetUniformLocation(p, n); }
static void sampler(GLuint p, const char *n, int unit) { glUseProgram(p); glUniform1i(uni(p, n), unit); }

/* ---- pictures to draw into ---- */
static void (*tex_samples)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean);
static GLuint p_pick, r_col, r_ds, t_mattr, f_ms, f_msb, f_pick;     /* the same picture with four samples a pixel */
static int M3;                          /* it has them */
static int W3, H3, WA, HA;              /* the 3D picture's size; contact shading's */
static float ext3;                      /* half its width in DS pixels */
static GLuint t_col, t_attr, t_ds, t_out, t_ao, t_ao2, t_sun, t_white, t_rear, fbo_a, fbo_b, f_out, f_ao, f_ao2, f_sun;
static GLuint t_rec[2], t_line[2], t_fb[2], t_i1[2], t_i2[2], f_i1[2], f_i2[2], vbo, vao, vao0;
#define SUN 2048

static GLuint tex2d(GLenum in, int w, int h, GLenum fmt, GLenum type, const void *px, GLenum filter) {
    GLuint t;
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)in, w, h, 0, fmt, type, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)filter); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}
static GLuint target(GLuint fbo, GLuint c0, GLuint c1, GLuint ds, GLenum dsat, int *bad) {
    if (!fbo) glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    static const GLenum both[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1}, none[1] = {GL_NONE};
    if (c0) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c0, 0);
    if (c1) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, c1, 0);
    if (ds) glFramebufferTexture2D(GL_FRAMEBUFFER, dsat, GL_TEXTURE_2D, ds, 0);
    glDrawBuffers(c1 ? 2 : 1, c0 ? both : none);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) *bad = 1;
    return fbo;
}
static int size3d(int w, int h, int samples) {
    int bad = 0;
    if (w == W3 && h == H3 && M3 == samples) return 0;
    GLuint old[6] = {t_col, t_attr, t_ds, t_out, t_ao, t_ao2};
    if (t_col) glDeleteTextures(6, old);
    W3 = w; H3 = h; WA = w / 4 > 480 ? w / 4 : w / 2; HA = WA == w / 2 ? h / 2 : h / 4;
    t_col = tex2d(GL_RGBA8, w, h, GL_RGBA, GL_UNSIGNED_BYTE, 0, GL_LINEAR);
    t_attr = tex2d(GL_RGBA16F, w, h, GL_RGBA, GL_HALF_FLOAT, 0, GL_NEAREST);
    t_ds = tex2d(GL_DEPTH24_STENCIL8, w, h, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 0, GL_NEAREST);
    t_out = tex2d(GL_RGBA8, w, h, GL_RGBA, GL_UNSIGNED_BYTE, 0, GL_LINEAR);
    t_ao = tex2d(GL_R8, WA, HA, GL_RED, GL_UNSIGNED_BYTE, 0, GL_LINEAR);
    t_ao2 = tex2d(GL_R8, WA, HA, GL_RED, GL_UNSIGNED_BYTE, 0, GL_LINEAR);
    fbo_a = target(fbo_a, t_col, t_attr, t_ds, GL_DEPTH_STENCIL_ATTACHMENT, &bad);
    fbo_b = target(fbo_b, t_col, 0, t_ds, GL_DEPTH_STENCIL_ATTACHMENT, &bad);
    f_out = target(f_out, t_out, 0, 0, 0, &bad);
    if (r_col) { glDeleteRenderbuffers(1, &r_col); glDeleteRenderbuffers(1, &r_ds); glDeleteTextures(1, &t_mattr); r_col = 0; }
    M3 = samples;
    if (samples) {
        glGenRenderbuffers(1, &r_col); glBindRenderbuffer(GL_RENDERBUFFER, r_col); glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, w, h);
        glGenRenderbuffers(1, &r_ds); glBindRenderbuffer(GL_RENDERBUFFER, r_ds); glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_DEPTH24_STENCIL8, w, h);
        glGenTextures(1, &t_mattr); glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t_mattr); tex_samples(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA16F, w, h, 1);
        for (int i = 0; i < 2; i++) {
            GLuint *f = i ? &f_msb : &f_ms;
            static const GLenum both[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
            if (!*f) glGenFramebuffers(1, f);
            glBindFramebuffer(GL_FRAMEBUFFER, *f);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, r_col); glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, r_ds);
            if (!i) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D_MULTISAMPLE, t_mattr, 0);
            glDrawBuffers(i ? 1 : 2, both);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) bad = 1;
        }
        f_pick = target(f_pick, t_attr, 0, 0, 0, &bad);
    }
    f_ao = target(f_ao, t_ao, 0, 0, 0, &bad); f_ao2 = target(f_ao2, t_ao2, 0, 0, 0, &bad);
    return bad;
}

int gl_open(void) {
    EGLint n = 0;
#ifdef __ANDROID__
    dpy = eglGetDisplay(0);
#else
    EGLDisplay (*plat)(EGLenum, void *, const EGLint *) = (EGLDisplay (*)(EGLenum, void *, const EGLint *))eglGetProcAddress("eglGetPlatformDisplayEXT");
    dpy = plat ? plat(EGL_PLATFORM_SURFACELESS_MESA, 0, 0) : eglGetDisplay(0);
#endif
    if (!dpy || !eglInitialize(dpy, 0, 0) || !eglBindAPI(EGL_OPENGL_ES_API)) goto no;
    const EGLint want[] = {EGL_SURFACE_TYPE,
#ifdef __ANDROID__
        EGL_WINDOW_BIT |
#endif
        EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    const EGLint three[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, tiny[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    if (!eglChooseConfig(dpy, want, &cfg, 1, &n) || n < 1) goto no;
    ctx = eglCreateContext(dpy, cfg, 0, three);
    idle = eglCreatePbufferSurface(dpy, cfg, tiny);
    if (!ctx || !eglMakeCurrent(dpy, idle, idle, ctx)) goto no;
    fprintf(stderr, "hd: drawing with %s, %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    {
        GLint a = 0, b = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &a); glGetIntegerv(GL_MINOR_VERSION, &b);
        es32 = a > 3 || (a == 3 && b >= 2);
        void *f = es32 ? eglGetProcAddress("glTexStorage2DMultisample") : 0;
        memcpy(&tex_samples, &f, sizeof f);
        es32 = f && (p_pick = program(vs_pick, fs_pick));
        if (es32) sampler(p_pick, "t", 0);
    }
    for (depth_w = 0; depth_w < 2; depth_w++) {
        if (!(scenes[depth_w].p = program(vs_scene, fs_scene))) { if (!es32) goto no; es32 = 0; depth_w = -1; continue; }      /* without the smooth edges, then */
        for (int i = 0; scene_names[i]; i++) scenes[depth_w].u[i] = uni(scenes[depth_w].p, scene_names[i]);
        sampler(scenes[depth_w].p, "tex", 0); sampler(scenes[depth_w].p, "sh", 1);
    }
    depth_w = 0;
    if (!(p_up = program(vs_full, fs_up)) || !(p_kuw = program(vs_full, fs_kuw)) || !(sunp.p = program(vs_sun, fs_sun)) || !(p_ao = program(vs_full, fs_ao)) || !(p_blur = program(vs_full, fs_blur)) || !(p_shade = program(vs_full, fs_shade)) ||
        !(p_post = program(vs_full, fs_post)) || !(p_rear = program(vs_full, fs_rear)) || !(p_grow = program(vs_full, fs_grow)) || !(p_screen = program(vs_full, fs_screen))) goto no;
    sampler(p_up, "t", 0); sampler(p_kuw, "t", 0);
    sunp.u[U_L] = uni(sunp.p, "L"); sunp.u[U_HASTEX] = uni(sunp.p, "hastex");
    sampler(sunp.p, "tex", 0); sampler(p_ao, "g", 0); sampler(p_ao, "d0", 2); sampler(p_blur, "ao", 1); sampler(p_blur, "g", 0); sampler(p_shade, "ao", 1); sampler(p_shade, "g", 0);
    sampler(p_post, "c", 0); sampler(p_post, "g", 1); sampler(p_post, "d", 2); sampler(p_rear, "c", 0); sampler(p_grow, "rec", 0); sampler(p_grow, "line", 1); sampler(p_grow, "idx", 2);
    sampler(p_screen, "rec", 0); sampler(p_screen, "line", 1); sampler(p_screen, "idx", 2); sampler(p_screen, "c3", 3); sampler(p_screen, "fb", 4);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    int bad = 0;
    const u32 white = ~0u;
    t_white = tex2d(GL_RGBA8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &white, GL_NEAREST);
    t_sun = tex2d(GL_DEPTH_COMPONENT24, SUN, SUN, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, 0, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    f_sun = target(0, 0, 0, t_sun, GL_DEPTH_ATTACHMENT, &bad);
    for (int e = 0; e < 2; e++) {
        t_rec[e] = tex2d(GL_RG32UI, 256, 192, GL_RG_INTEGER, GL_UNSIGNED_INT, 0, GL_NEAREST);
        t_line[e] = tex2d(GL_RGBA32UI, 1, 192, GL_RGBA_INTEGER, GL_UNSIGNED_INT, 0, GL_NEAREST);
        t_fb[e] = tex2d(GL_RGBA8, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, 0, GL_NEAREST);
        t_i1[e] = tex2d(GL_R16UI, 512, 384, GL_RED_INTEGER, GL_UNSIGNED_SHORT, 0, GL_NEAREST);
        t_i2[e] = tex2d(GL_R16UI, 1024, 768, GL_RED_INTEGER, GL_UNSIGNED_SHORT, 0, GL_NEAREST);
        f_i1[e] = target(0, t_i1[e], 0, 0, 0, &bad); f_i2[e] = target(0, t_i2[e], 0, 0, 0, &bad);
    }
    glGenVertexArrays(1, &vao0); glGenVertexArrays(1, &vao); glBindVertexArray(vao);
    glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    for (GLuint i = 0; i < 5; i++) glEnableVertexAttribArray(i);
    glVertexAttribPointer(4, 3, GL_FLOAT, 0, sizeof(MeshVtx), (void *)offsetof(MeshVtx, f));
    glVertexAttribPointer(0, 3, GL_FLOAT, 0, sizeof(MeshVtx), (void *)offsetof(MeshVtx, p)); glVertexAttribPointer(1, 3, GL_FLOAT, 0, sizeof(MeshVtx), (void *)offsetof(MeshVtx, n));
    glVertexAttribPointer(2, 2, GL_FLOAT, 0, sizeof(MeshVtx), (void *)offsetof(MeshVtx, uv)); glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, 1, sizeof(MeshVtx), (void *)offsetof(MeshVtx, c));
    t_mid = tex2d(GL_RGBA8, 1024, 1024, GL_RGBA, GL_UNSIGNED_BYTE, 0, GL_NEAREST);
    f_tex = target(0, t_mid, 0, 0, 0, &bad);
    if (es32 && (size3d(512, 384, 1) || glGetError())) { es32 = 0; M3 = 0; W3 = 0; fprintf(stderr, "hd: no smooth edges on this graphics chip\n"); }
    if (size3d(512, 384, 0)) bad = 1;
    if (bad || glGetError()) { fprintf(stderr, "hd: this graphics chip lacks a picture format\n"); goto no; }
    return 0;
no:
    fprintf(stderr, "hd: no OpenGL ES 3 (%x): the processor draws\n", (unsigned)eglGetError());
    if (dpy) { eglMakeCurrent(dpy, 0, 0, 0); eglTerminate(dpy); }
    dpy = 0;
    return 1;
}
void gl_close(void) {
    for (int i = 0; i < 2; i++) gl_window(i, 0);
    eglMakeCurrent(dpy, 0, 0, 0); eglDestroyContext(dpy, ctx); eglTerminate(dpy);
    dpy = 0; W3 = H3 = 0; t_col = 0;
}
void gl_window(int i, void *w) {
    if (win[i]) { eglMakeCurrent(dpy, idle, idle, ctx); eglDestroySurface(dpy, win[i]); win[i] = 0; }
    if (!w) return;
    win[i] = eglCreateWindowSurface(dpy, cfg, w, 0);
    if (!win[i]) { fprintf(stderr, "hd: no surface for screen %d (%x)\n", i, (unsigned)eglGetError()); return; }
    eglMakeCurrent(dpy, win[i], win[i], ctx); eglSwapInterval(dpy, 0); eglMakeCurrent(dpy, idle, idle, ctx);
}

/* ---- the game's textures ---- */
static void full(GLuint fbo, int w, int h, GLuint prog) { glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, w, h); glUseProgram(prog); glBindVertexArray(vao0); }
static void bind(int unit, GLuint t) { glActiveTexture(GL_TEXTURE0 + (GLenum)unit); glBindTexture(GL_TEXTURE_2D, t); }
static pthread_mutex_t dead_mu = PTHREAD_MUTEX_INITIALIZER;
static u32 dead[1024], ndead;
void gl_forget(u32 name) { pthread_mutex_lock(&dead_mu); if (ndead < 1024) dead[ndead++] = name; pthread_mutex_unlock(&dead_mu); }

/* The filters of hd_tex.c on the chip: a texture is enlarged and painted in the frame that first shows it. */
static void make_texture(HdTex *t, int filter) {
    if (t->gl && t->gl_built == filter + 1) return;
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    int k = t->lv[0] ? t->kshift : hd_tex_grow(t, filter), paint = filter == HD_TEX_PAINTED && k && !t->lv[0], bad = 0;
    GLsizei w = (GLsizei)(t->w << k), h = (GLsizei)(t->h << k);
    glActiveTexture(GL_TEXTURE0);
    if (!t->gl) glGenTextures(1, &t->gl);
    glBindTexture(GL_TEXTURE_2D, t->gl);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter == HD_TEX_ORIGINAL ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, 8);
    if (!k || t->lv[0]) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, t->lv[0] ? t->lv[0] : t->raw);
    else {
        u32 *src = malloc((size_t)t->w * t->h * 4);
        if (!src) return;
        memcpy(src, t->raw, (size_t)t->w * t->h * 4);
        hd_tex_bleed(src, t->w, t->h);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        GLuint small = tex2d(GL_RGBA8, (int)t->w, (int)t->h, GL_RGBA, GL_UNSIGNED_BYTE, src, GL_NEAREST);
        free(src);
        target(f_tex, paint ? t_mid : t->gl, 0, 0, 0, &bad);
        full(f_tex, w, h, p_up); bind(0, small);
        glUniform4f(uni(p_up, "z"), (float)t->w, (float)t->h, (float)(1 << k), paint ? .7f : .2f); glUniform2f(uni(p_up, "rep"), (float)(t->wrap & 1), (float)(t->wrap >> 1 & 1));
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (paint) {
            target(f_tex, t->gl, 0, 0, 0, &bad);
            full(f_tex, w, h, p_kuw); bind(0, t_mid);
            glUniform4f(uni(p_kuw, "z"), (float)w, (float)h, (float)(t->wrap & 1), (float)(t->wrap >> 1 & 1));
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glDeleteTextures(1, &small);
        bind(0, t->gl);
    }
    glGenerateMipmap(GL_TEXTURE_2D);
    t->gl_built = filter + 1; t->gl_wrap = -1;
}
static void use_texture(HdTex *t, int wrap) {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, t ? t->gl : t_white);
    if (!t || t->gl_wrap == wrap) return;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, !(wrap & 1) ? GL_CLAMP_TO_EDGE : wrap & 4 ? GL_MIRRORED_REPEAT : GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, !(wrap & 2) ? GL_CLAMP_TO_EDGE : wrap & 8 ? GL_MIRRORED_REPEAT : GL_REPEAT);
    t->gl_wrap = wrap;
}

/* ---- the 3D picture ---- */
static u32 rd32r(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u32 rd16r(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }
static float five(u32 v) { return (float)(v & 31) / 31.0f; }

/* The sun's view of what the camera sees: a matrix from view space to its map. 0 when there is nothing to cast. */
static float ten(const float *P) { return P[11] != 0 ? -P[10] / P[11] : P[10]; }       /* depth is P[14] / w less this, whatever the scale of w */
static int which_view;                  /* as scene_view has it */
static int sun_view(const Mesh *m, const float *sun, const float *tile, float *L, float *texel) {
    float s[3], r[3], u[3], l = sqrtf(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);
    for (int i = 0; i < 3; i++) s[i] = sun[i] / (l > 0 ? l : 1);
    const float *up = m->up;
    r[0] = up[1] * s[2] - up[2] * s[1]; r[1] = up[2] * s[0] - up[0] * s[2]; r[2] = up[0] * s[1] - up[1] * s[0];
    l = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    if (l < 1e-3f) { r[0] = 1; r[1] = r[2] = 0; l = 1; }
    for (int i = 0; i < 3; i++) r[i] /= l;
    u[0] = s[1] * r[2] - s[2] * r[1]; u[1] = s[2] * r[0] - s[0] * r[2]; u[2] = s[0] * r[1] - s[1] * r[0];
    /* What of it is in the picture, triangle by triangle, cut to the picture's edges as some are far larger than it; and how far away nearly all that
     * is, by the room it takes there, so that one far thing does not make the shadows of all others coarse. */
    static struct { float w, area, lo[2], hi[2]; } seen[65536];
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, far = 0, all = 0, bin[256] = {0};
    const float wide = ext3 / 128 * 1.08f, high = 1.08f;
    u32 n = 0;
    for (u32 k = 0; k < m->nrun; k++) {
        const MeshRun *q = &m->run[k];
        if (q->late || q->flat || q->seam == 1 || q->floor == 3) continue;
        const float *P = m->proj[q->proj];
        for (u32 i = q->first; i + 2 < q->first + q->count; i += 3) {
            float v[2][10][6];          /* x, y, w on the picture; place across, along and towards the sun's view */
            int c = 3, now = 0;
            for (int e = 0; e < 3; e++) {
                const float *p = m->v[i + (u32)e].p, *f = m->v[i + (u32)e].f;
                float *o = v[0][e];
                o[0] = p[0] * P[0] + p[1] * P[4] + p[2] * P[8] + P[12]; o[1] = p[0] * P[1] + p[1] * P[5] + p[2] * P[9] + P[13]; o[2] = p[0] * P[3] + p[1] * P[7] + p[2] * P[11] + P[15];
                o[3] = f[0] * r[0] + f[1] * r[1] + f[2] * r[2]; o[4] = f[0] * u[0] + f[1] * u[1] + f[2] * u[2]; o[5] = f[0] * s[0] + f[1] * s[1] + f[2] * s[2];
                if (o[5] < lo[2]) lo[2] = o[5];
                if (o[5] > hi[2]) hi[2] = o[5];
            }
            if (q->hidden || n == 65536) continue;
            for (int plane = 0; plane < 5 && c >= 3; plane++) {
                float d[10]; int in = 0, k2 = 0;
                for (int e = 0; e < c; e++) { const float *o = v[now][e]; d[e] = plane == 0 ? o[2] - 1e-3f : plane == 1 ? o[2] * wide - o[0] : plane == 2 ? o[2] * wide + o[0] : plane == 3 ? o[2] * high - o[1] : o[2] * high + o[1]; in += d[e] >= 0; }
                if (in == c) continue;
                for (int e = 0; in && e < c; e++) {
                    int g = (e + 1) % c;
                    if (d[e] >= 0) memcpy(v[!now][k2++], v[now][e], sizeof v[0][0]);
                    if ((d[e] >= 0) != (d[g] >= 0)) { float z = d[e] / (d[e] - d[g]); for (int a = 0; a < 6; a++) v[!now][k2][a] = v[now][e][a] + z * (v[now][g][a] - v[now][e][a]); k2++; }
                }
                now = !now; c = k2;
            }
            if (c < 3) continue;
            float area = 0, w = 0;
            seen[n].lo[0] = seen[n].lo[1] = 1e30f; seen[n].hi[0] = seen[n].hi[1] = -1e30f;
            for (int e = 0; e < c; e++) {
                const float *a = v[now][e], *b = v[now][(e + 1) % c];
                area += a[0] / a[2] * b[1] / b[2] - b[0] / b[2] * a[1] / a[2];
                if (a[2] > w) w = a[2];
                for (int x = 0; x < 2; x++) { if (a[3 + x] < seen[n].lo[x]) seen[n].lo[x] = a[3 + x]; if (a[3 + x] > seen[n].hi[x]) seen[n].hi[x] = a[3 + x]; }
            }
            seen[n].w = w; seen[n].area = fabsf(area); all += seen[n].area;
            if (w > far) far = w;
            n++;
        }
    }
    if (!n || all <= 0) return 0;
    for (u32 i = 0; i < n; i++) bin[(int)(seen[i].w / far * 255.99f)] += seen[i].area;
    float cut = 0, sum = 0;
    for (int i = 0; i < 256; i++) if ((sum += bin[i]) >= all * .96f) { cut = far * (float)(i + 1) / 256; break; }
    for (u32 i = 0; i < n; i++) if (seen[i].w <= cut || !cut) for (int x = 0; x < 2; x++) { if (seen[i].lo[x] < lo[x]) lo[x] = seen[i].lo[x]; if (seen[i].hi[x] > hi[x]) hi[x] = seen[i].hi[x]; }
    float sx = hi[0] - lo[0], sy = hi[1] - lo[1], sz = hi[2] - lo[2];
    if (sx <= 0 || sy <= 0 || sz <= 0) return 0;
    /* In steps, so that someone who walks does not move the map a little under everything else's shadow: the size by quarters of a doubling, with
     * room to shrink before it does, and the place by whole texels. */
    static float all_was[2][2], last[2];
    float *was = all_was[which_view];
    static double gone[2];              /* how far the camera has moved, from where the tiles were in the last picture: the grid stays with the town */
    float home[2] = {0, 0};
    if (m->roll[2] > 0) {
        for (int k = 0; k < 2; k++) { float d = m->at[k] - last[k], T = tile[k]; d -= T * roundf(d / T); gone[k] += d; last[k] = m->at[k]; }
        home[0] = (float)(gone[0] * r[0] + gone[1] * r[2]); home[1] = (float)(gone[0] * u[0] + gone[1] * u[2]);
    } else for (int k = 0; k < 3; k++) { home[0] += m->home[k] * r[k]; home[1] += m->home[k] * u[k]; }
    for (int i = 0; i < 2; i++) {
        float *v = i ? &sy : &sx, step = exp2f(ceilf(log2f(*v * 1.02f) * 4) / 4);
        if (step < was[i] && *v > was[i] * .5f) step = was[i];
        was[i] = *v = step;
        float t = step / SUN, o = home[i] - floorf(home[i] / t) * t, c = floorf(((hi[i] + lo[i]) / 2 - o) / t) * t + o;
        lo[i] = c - step / 2; hi[i] = c + step / 2;
    }
    *texel = (sx > sy ? sx : sy) / SUN;
    const float kx = 2 / sx, ky = 2 / sy, kz = -2 / sz;
    const float M[16] = {r[0] * kx, u[0] * ky, s[0] * kz, 0, r[1] * kx, u[1] * ky, s[1] * kz, 0, r[2] * kx, u[2] * ky, s[2] * kz, 0, -(hi[0] + lo[0]) / sx, -(hi[1] + lo[1]) / sy, (hi[2] + lo[2]) / sz, 1};
    memcpy(L, M, sizeof M);
    return 1;
}

static const GLint zero[1] = {0};
static int flat_only(const Mesh *m) { for (u32 i = 0; i < m->nrun; i++) if (!m->run[i].flat && !m->run[i].hidden) return 0; return 1; }

static void blit(GLuint from, GLuint to, int w, int h, GLbitfield what) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, from); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, what, GL_NEAREST);
}
static GLuint draw3d(HdSnap *n, const HdSettings *set, int w, int h) {     /* the picture's texture */
    static Mesh m;
    u32 disp = n->disp3dcnt;
    HdSettings now = *set, *S = &now;
    which_view = n->turns && n->line[0][96].screen == 1;
    scene_view(which_view);
    if (S->indoors && !(rd32r(n->regs + 0x50) & 0x7FFF)) S->shadows = 0;
    if (size3d(w, h, es32 && set->scale < 4)) return 0;
    const GLuint f_a = M3 ? f_ms : fbo_a, f_b = M3 ? f_msb : fbo_b;
    hd_tex_custom(n->geo.tex, n->geo.npoly, S->textures);
    for (u32 i = 0; i < n->geo.npoly; i++) if (n->geo.tex[i]) make_texture(n->geo.tex[i], S->textures);
    pthread_mutex_lock(&dead_mu); if (ndead) glDeleteTextures((GLsizei)ndead, dead); ndead = 0; pthread_mutex_unlock(&dead_mu);
    mesh_build(&n->geo, disp, S, &m);
    glBindVertexArray(vao); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (ptrdiff_t)(m.nv * sizeof *m.v), m.v, GL_STREAM_DRAW);

    float L[16] = {0}, texel = 0, l = sqrtf(S->sun[0] * S->sun[0] + S->sun[1] * S->sun[1] + S->sun[2] * S->sun[2]);
    float sun[3] = {S->sun[0] / l, S->sun[1] / l, S->sun[2] / l};
    if (m.roll[2] > 0) {                /* turned as the ground is in the middle of the picture */
        float c = -S->roll[0] / S->roll[2], s = sqrtf(c < 1 ? 1 - c * c : 0), y = sun[1];
        sun[1] = y * c + sun[2] * s; sun[2] = sun[2] * c - y * s;
    } else if (m.fade > 0) memcpy(sun, m.sun, sizeof sun);
    int cast = S->shadows && m.fade > 0 && sun_view(&m, sun, S->tile, L, &texel);
    glDisable(GL_BLEND); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST); glEnable(GL_DEPTH_TEST); glDepthMask(1); glDepthFunc(GL_LESS);
    if (cast) {
        glBindFramebuffer(GL_FRAMEBUFFER, f_sun); glViewport(0, 0, SUN, SUN); glClearDepthf(1); glClear(GL_DEPTH_BUFFER_BIT);
        glUseProgram(sunp.p); glUniformMatrix4fv(sunp.u[U_L], 1, 0, L);
        glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(2, 4);
        for (u32 i = 0; i < m.nrun; i++) {
            const MeshRun *q = &m.run[i];
            if (q->late || q->flat || (q->attr >> 4 & 3) == 3) continue;
            if (q->seam == 1 || q->floor == 1 || q->floor == 3) continue;      /* the ground's rows do not quite meet: each would draw a line on the next */
            use_texture(q->tex, q->wrap); glUniform1i(sunp.u[U_HASTEX], q->tex != 0 && q->tex->cutout);
            glDrawArrays(GL_TRIANGLES, (GLint)q->first, (GLsizei)q->count);
        }
        glDisable(GL_POLYGON_OFFSET_FILL);
    }

    /* behind everything */
    u32 cc = rd32r(n->regs + 0x50), cd = rd16r(n->regs + 0x54) & 0x7FFF;
    float ca = five(cc >> 16);
    const float c0[4] = {five(cc) * ca, five(cc >> 5) * ca, five(cc >> 10) * ca, ca}, a0[4] = {0, 0, 60000, (float)((cc >> 24 & 63) | (cc >> 15 & 1) << 7)};
    float zclear = (float)((cd * 0x200 + (cd == 0x7FFF ? 0x1FF : 0)) / 16777215.0);
    /* The DS can sort by distance (W) or by Z. The chip's own depth sorts one view's distances the same way, exactly for surfaces that share a
     * plane, and lets it skip what is hidden; only several views in one picture need the distance written pixel by pixel. */
    int wbuf = n->geo.swap >> 1 & 1, own_depth = 0;
    const float *P0 = m.proj[m.main_proj];
    if (wbuf) {
        own_depth = P0[11] >= 0 || P0[14] == 0;
        for (u32 i = 0; i < m.nrun; i++) if (!m.run[i].hidden && m.run[i].proj != m.main_proj) own_depth = 1;
        if (!own_depth) { float wc = zclear * 4096, z = (P0[14] / (wc > 1e-3f ? wc : 1e-3f) - ten(P0)) * .5f + .5f; zclear = z < 0 ? 0 : z > 1 ? 1 : z; }
    }
    if (gl_noise > 0 && wbuf) { own_depth = 1; zclear = (float)((cd * 0x200 + (cd == 0x7FFF ? 0x1FF : 0)) / 16777215.0); }
    Prog scene = scenes[own_depth];
    glBindFramebuffer(GL_FRAMEBUFFER, f_a); glViewport(0, 0, w, h); glStencilMask(255);
    glClearBufferfv(GL_COLOR, 0, c0); glClearBufferfv(GL_COLOR, 1, a0); glClearBufferfi(GL_DEPTH_STENCIL, 0, zclear, 0);
    if (disp & 0x4000) {
        static u32 px[65536];
        for (int i = 0; i < 65536; i++) { u32 c = n->rear[i], r = c & 31, g = c >> 5 & 31, b = c >> 10 & 31; px[i] = (r << 3 | r >> 2) | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2) << 16 | (c >> 15 ? 0xFF000000u : 0); }
        if (!t_rear) { t_rear = tex2d(GL_RGBA8, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, 0, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT); }
        full(f_b, w, h, p_rear);
        bind(0, t_rear); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glUniform4f(uni(p_rear, "m"), (float)n->regs[0x56], (float)n->regs[0x57], ext3 * 2, 0);
        glDisable(GL_DEPTH_TEST); glDrawArrays(GL_TRIANGLES, 0, 3); glEnable(GL_DEPTH_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, f_a);
    }

    glBindVertexArray(vao); glUseProgram(scene.p);
    glUniformMatrix4fv(scene.u[U_L], 1, 0, L); glUniform1f(scene.u[U_BIAS], texel * 1.5f); glUniform1f(scene.u[U_SMAP], 1.0f / SUN);
    glUniform3fv(scene.u[U_SUN], 1, sun); glUniform3fv(scene.u[U_SUNV], 1, sun); glUniform3fv(scene.u[U_ROLL], 1, m.roll);
    float light = m.light * 1.6f;                       /* the game darkens its colours at night: then the sun, or moon, casts less */
    glUniform1f(scene.u[U_SHADE], cast ? S->strength * m.fade * (light > 1 ? 1 : light) : 0);
    float toon[96];
    for (int i = 0; i < 32; i++) { u32 c = rd16r(n->regs + 0x80 + 2 * i); toon[i * 3] = five(c); toon[i * 3 + 1] = five(c >> 5); toon[i * 3 + 2] = five(c >> 10); }
    glUniform3fv(scene.u[U_TOON], 32, toon);
    glUniform1i(scene.u[U_HIGH], disp >> 1 & 1);
    glUniform1f(scene.u[U_REF], disp & 4 ? five(n->regs[0x40]) + .001f : .012f);
    glUniform1f(scene.u[U_NOISE], gl_noise);
    bind(1, t_sun);
    glLineWidth((float)h / 192.0f);
    int late = 0, edges = disp >> 5 & 1;
    for (u32 i = 0; i <= m.nrun; i++) {
        const MeshRun *q = &m.run[i];
        if (i == m.nrun || (q->late && !late)) {        /* the solid ones are in: shade them */
            if (M3 && !(late && i == m.nrun)) {         /* one sample's normal and distance do for that, and for fog and outlines */
                glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_STENCIL_TEST); glColorMask(1, 1, 1, 1);
                full(f_pick, w, h, p_pick); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t_mattr); glDrawArrays(GL_TRIANGLES, 0, 3);
                blit(f_ms, fbo_a, w, h, GL_DEPTH_BUFFER_BIT);
                glEnable(GL_DEPTH_TEST);
            }
            if (late && i == m.nrun) break;
            if (S->shading && !flat_only(&m)) {
                const float *P = m.proj[m.main_proj];
                float ux = ext3 / 128 / (P[0] != 0 ? P[0] : 1), uy = 1 / (P[5] != 0 ? P[5] : 1), s = P[11] < 0 ? -P[11] : 1;
                glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_STENCIL_TEST); glColorMask(1, 1, 1, 1);
                full(f_ao, WA, HA, p_ao); bind(0, t_attr); bind(2, t_ds); glUniform4f(uni(p_ao, "un"), ux * s, uy * s, own_depth || P[11] >= 0 ? 0 : P[14], zclear); glUniform2f(uni(p_ao, "asp"), (float)h / (float)w, ten(P)); glUniform1f(uni(p_ao, "wide"), P[11] < 0 ? -1 / P[11] : 1); glDrawArrays(GL_TRIANGLES, 0, 3);
                full(f_ao2, WA, HA, p_blur); bind(1, t_ao); glUniform2f(uni(p_blur, "px"), 1.0f / (float)WA, 1.0f / (float)HA); glDrawArrays(GL_TRIANGLES, 0, 3);
                full(f_b, w, h, p_shade); bind(1, t_ao2);
                float d = sqrtf(S->sun[0] * S->sun[0] + S->sun[1] * S->sun[1]) + 1e-6f, k = 1.1f / 192;
                glUniform2f(uni(p_shade, "to"), S->sun[0] / d * k * (float)h / (float)w, S->sun[1] / d * k); glUniform1f(uni(p_shade, "rim"), .22f * (light > 1 ? 1 : light));
                glEnable(GL_BLEND); glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR); glColorMask(1, 1, 1, 0); glDrawArrays(GL_TRIANGLES, 0, 3); glColorMask(1, 1, 1, 1); glDisable(GL_BLEND);
                glEnable(GL_DEPTH_TEST);
            }
            if (i == m.nrun) break;
            late = 1;
            glBindFramebuffer(GL_FRAMEBUFFER, f_b); glViewport(0, 0, w, h); glUseProgram(scene.p); glBindVertexArray(vao); bind(1, t_sun);
        }
        if (q->hidden) continue;
        if (cast && m.fade > .98f && (q->attr >> 4 & 3) == 3 && q->dark) continue;            /* the game's own, where the sun casts better ones */
        u32 alpha = q->attr >> 16 & 31, mode = q->attr >> 4 & 3, id = q->attr >> 24 & 63;
        int line = q->flat >> 1 & 1;
        glUniformMatrix4fv(scene.u[U_P], 1, 0, m.proj[q->proj]);
        /* the viewport on the wider picture */
        float x1 = (float)(q->viewport & 255), y1 = (float)(q->viewport >> 8 & 255), vw = (float)(q->viewport >> 16 & 255) - x1 + 1, vh = (float)(q->viewport >> 24) - y1 + 1;
        glUniform4f(scene.u[U_VP], vw / 2 / ext3, vh / 192, (x1 + vw / 2 - 128) / ext3, (y1 * 2 + vh) / 192 - 1);
        int part_view = vw < 255 || vh < 191;
        if (part_view) { glEnable(GL_SCISSOR_TEST); glScissor((int)((x1 - 128 + ext3) / ext3 / 2 * (float)w), (int)(y1 / 192 * (float)h), (int)(vw / ext3 / 2 * (float)w), (int)(vh / 192 * (float)h)); }
        glUniform1i(scene.u[U_MODE], (int)mode); glUniform1f(scene.u[U_ALPHA], line && !alpha ? 1 : cast && mode == 3 && q->dark ? five(alpha) * (1 - m.fade) : five(alpha));
        glUniform1i(scene.u[U_HASTEX], q->tex != 0); glUniform1i(scene.u[U_CUTOUT], q->tex && q->tex->cutout);
        glUniform1i(scene.u[U_LIT], !q->flat && q->floor != 3);
        glUniform1f(scene.u[U_ID], (float)(id | (edges && (alpha == 31 || line) ? 64 : 0) | (q->attr >> 15 & 1) << 7));
        glUniform1f(scene.u[U_GROUND], q->floor == 1);
        /* The map is too coarse for a head's shadow on itself, which would change with every breath: looked up from in front of the whole body. */
        glUniform1f(scene.u[U_OWN], q->floor == 2 ? m.body : 0);
        use_texture(q->tex, q->wrap);
        /* half a texel of the game's is kept from what must not be mixed in */
        float lim[4] = {-1e6f, -1e6f, 1e6f, 1e6f};
        for (int k = 0; k < 4 && q->tex; k++) if (q->lim[k] != NO_LIMIT) lim[k >> 1 | (k & 1) << 1] = ((float)q->lim[k] * 8 + (k & 1 ? -.5f : .5f)) / (float)(k > 1 ? q->tex->h : q->tex->w);
        glUniform4f(scene.u[U_LIM], lim[0], lim[1], lim[2], lim[3]);
        GLenum prim = line ? GL_LINES : GL_TRIANGLES;
        /* "equal" depth: a layer on a surface, shown where it is no further off than the DS lets pass; the surface keeps its depth */
        int on = (q->attr >> 14 & 1) || q->seam == 1;
        const float *PP = m.proj[q->proj];
        if (on && PP[11] < 0) { glDepthFunc(GL_LEQUAL); glDepthMask(0); glUniform3f(scene.u[U_PULL], .125f, ten(PP), PP[14]); }
        else { on = 0; glUniform3f(scene.u[U_PULL], q->floor == 1 && PP[11] < 0 ? -.05f : 0, ten(PP), PP[14]); }
#define DRAW() glDrawArrays(prim, (GLint)q->first, (GLsizei)q->count)
        if (mode == 3) {                /* the DS's own shadows: a mask in the stencil's top bit, then the shadow outside it, once */
            glEnable(GL_STENCIL_TEST); glDepthMask(0);
            glUniform1i(scene.u[U_PART], 0);
            glStencilMask(0x80);
            if (!id) { glColorMask(0, 0, 0, 0); glStencilFunc(GL_ALWAYS, 0x80, 0x80); glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE); DRAW(); glColorMask(1, 1, 1, 1); }
            else {
                glStencilFunc(GL_NOTEQUAL, 0x80, 0x80); glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
                glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); DRAW(); glDisable(GL_BLEND);
                glDisable(GL_SCISSOR_TEST); glClearBufferiv(GL_STENCIL, 0, zero);
                if (part_view) glEnable(GL_SCISSOR_TEST);
            }
            glDisable(GL_STENCIL_TEST); glDepthMask(1);
        } else if (!late) {
            glUniform1i(scene.u[U_PART], q->seam == 1 ? 3 : 0);
            glEnable(GL_STENCIL_TEST); glStencilMask(0x7F);
            if (q->seam == 1) {         /* only where that ground shows, not what lies on it */
                glBindFramebuffer(GL_FRAMEBUFFER, f_b);
                glStencilFunc(GL_EQUAL, 1, 0x7F); glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP); glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                DRAW();
                glDisable(GL_BLEND); glBindFramebuffer(GL_FRAMEBUFFER, f_a);
            } else { glStencilFunc(GL_ALWAYS, q->seam == 2, 0x7F); glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE); DRAW(); }
            glDisable(GL_STENCIL_TEST);
        } else {
            if (alpha == 31) { glUniform1i(scene.u[U_PART], 1); DRAW(); }           /* texels that hide what is behind them */
            glUniform1i(scene.u[U_PART], 2);
            glEnable(GL_BLEND); glEnable(GL_STENCIL_TEST); glStencilMask(0x7F); glStencilFunc(GL_NOTEQUAL, (GLint)(0x40 | id), 0x7F); glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
            if (disp & 8) glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); else glBlendFunc(GL_ONE, GL_ZERO);
            glDepthMask((GLboolean)(q->attr >> 11 & 1 && !on));
            DRAW();
            glDepthMask((GLboolean)!on); glDisable(GL_BLEND); glDisable(GL_STENCIL_TEST);
        }
        if (on) { glDepthFunc(GL_LESS); glDepthMask(1); }
        if (part_view) glDisable(GL_SCISSOR_TEST);
    }
    glDisable(GL_DEPTH_TEST);
    if (M3) blit(f_ms, fbo_b, w, h, GL_COLOR_BUFFER_BIT);
    if (!(disp & 0xA0)) return t_col;
    full(f_out, w, h, p_post);
    bind(0, t_col); bind(1, t_attr); bind(2, t_ds);
    float ecol[24], dens[32];
    for (int i = 0; i < 8; i++) { u32 c = rd16r(n->regs + 0x30 + 2 * i); ecol[i * 3] = five(c); ecol[i * 3 + 1] = five(c >> 5); ecol[i * 3 + 2] = five(c >> 10); }
    for (int i = 0; i < 32; i++) { int v = n->regs[0x60 + i] & 127; dens[i] = v == 127 ? 1 : (float)v / 128; }
    u32 fc = rd32r(n->regs + 0x58);
    glUniform1i(uni(p_post, "edge"), edges); glUniform1i(uni(p_post, "fog"), disp >> 7 & 1); glUniform1i(uni(p_post, "fogalpha"), disp >> 6 & 1);
    glUniform3fv(uni(p_post, "ecol"), 8, ecol); glUniform1fv(uni(p_post, "dens"), 32, dens); glUniform4f(uni(p_post, "fcol"), five(fc), five(fc >> 5), five(fc >> 10), five(fc >> 16));
    glUniform1f(uni(p_post, "foff"), (float)(rd16r(n->regs + 0x5C) & 0x7FFF)); glUniform1f(uni(p_post, "fstep"), (float)(0x400 >> (disp >> 8 & 15)));
    glUniform2f(uni(p_post, "dc"), wbuf && !own_depth ? P0[14] : 0, ten(P0));
    glUniform2f(uni(p_post, "px"), .5f / (ext3 * 2), .5f / 192);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    return t_out;
}

/* ---- the two screens ---- */
static void notes(const HdSnap *n, int e, const HdSettings *S) {
    u32 l[192][4];
    for (int y = 0; y < 192; y++) {
        const HdLine *H = &n->line[e][y];
        l[y][0] = H->bldcnt | (u32)H->hofs << 16; l[y][1] = (u32)(H->is3d && n->has3d) | (u32)(H->effect & 3) << 1 | (u32)H->eva << 8 | (u32)H->evb << 16 | (u32)H->ey << 24; l[y][2] = H->mb | (u32)H->mf << 8; l[y][3] = 0;
    }
    bind(1, t_line[e]); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 192, GL_RGBA_INTEGER, GL_UNSIGNED_INT, l);
    bind(0, t_rec[e]); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RG_INTEGER, GL_UNSIGNED_INT, n->rec[e]);
    if (!S->smooth2d) return;
    full(f_i1[e], 512, 384, p_grow); glUniform1i(uni(p_grow, "first"), 1); bind(2, t_i2[e]); glDrawArrays(GL_TRIANGLES, 0, 3);
    full(f_i2[e], 1024, 768, p_grow); bind(2, t_i1[e]); glUniform1i(uni(p_grow, "first"), 0); glDrawArrays(GL_TRIANGLES, 0, 3);
}
/* which engine a screen shows, and whether 3D is on it */
static int engine_of(const HdSnap *n, int screen, int *is3d) {
    int e = n->line[0][96].screen == screen ? 0 : 1, c = 0;
    for (int y = 0; y < 192; y++) c += n->line[e][y].is3d;
    *is3d = c > 96 && n->has3d;
    return e;
}
/* Whether a screen's picture can go on at its sides: not where flat pictures reach the edge, as they end there (a level drawn in 2D, a frame round the 3D).
 * It takes a while to change its mind, so that a passing window does not make the picture jump. */
static int widens(const HdSnap *n, int e, int screen) {
    static struct { u32 at, since; int wide, known; } was[2];
    if (was[screen].known && n->frame == was[screen].at) return was[screen].wide;
    int flat = 0;
    for (int y = 0; y < 192; y++) for (int k = 0; k < 2; k++) {
        const HdRec *r = &n->rec[e][y][k ? 254 : 1];
        flat += r->pos3d || !(r->fl & HD_SOLID3D);
    }
    /* ... or one drawn as polygons, without a view, over the 3D */
    static u8 row[2][192];
    memset(row, 0, sizeof row);
    for (u32 i = 0; n->has3d && i < n->geo.npoly; i++) {
        const GeoPoly *p = &n->geo.poly[i];
        const s32 *P = n->geo.proj[p->proj];
        const HdTex *t = n->geo.tex[i];
        if (p->hidden || abs(P[3]) + abs(P[7]) + abs(P[11]) > 2 || !(p->attr >> 16 & 31)) continue;
        for (int k = 0; k < 2; k++) {
            const GeoVtx *far = 0, *next = 0;           /* its two corners nearest that edge */
            float a = -9, b = -9, x[4], y[4];
            for (int v = 0; v < p->n; v++) {
                const GeoVtx *q = &n->geo.vtx[p->first + v];
                float w = q->w ? (float)q->w : 4096;
                x[v] = (float)q->x / w * (k ? 1.f : -1.f); y[v] = 96 - (float)q->y / w * 96;
                if (x[v] > a) { b = a; next = far; a = x[v]; far = q; } else if (x[v] > b) { b = x[v]; next = q; }
            }
            if (a < .985f || b < .985f || !next) continue;
            float y0 = y[far - &n->geo.vtx[p->first]], y1 = y[next - &n->geo.vtx[p->first]];
            for (int s = 0; s < 192; s++) {
                float f = ((float)s + .5f - y0) / (y1 - y0 + (y1 == y0));
                if (f < 0 || f > 1) continue;
                if (t && t->holes) {            /* is there anything of the picture? a few texels in from the edge */
                    float cs = 0, ct = 0;
                    for (int v = 0; v < p->n; v++) { cs += (float)n->geo.vtx[p->first + v].s / p->n; ct += (float)n->geo.vtx[p->first + v].t / p->n; }
                    float u = (float)far->s + f * (float)(next->s - far->s), v = (float)far->t + f * (float)(next->t - far->t), l = sqrtf((cs - u) * (cs - u) + (ct - v) * (ct - v)) + 1;
                    u = (u + (cs - u) / l * 24) / 16; v = (v + (ct - v) / l * 24) / 16;
                    int iu = (int)u, iv = (int)v;
                    if (iu < 0 || iv < 0 || (u32)iu >= t->w || (u32)iv >= t->h || !(t->raw[(u32)iv * t->w + (u32)iu] >> 24)) continue;
                }
                row[k][s] = 1;
            }
        }
    }
    int drawn = 0;
    for (int s = 0; s < 192; s++) drawn += row[0][s] + row[1][s];
    if (drawn > flat) flat = drawn;
    int now = flat < (was[screen].wide ? 192 : 134), fresh = !was[screen].known || n->frame - was[screen].at > 20;
    if (fresh) { was[screen].wide = flat < 192; was[screen].since = n->frame; }
    else if (now == was[screen].wide) was[screen].since = n->frame;
    else if (n->frame - was[screen].since > 50) { was[screen].wide = now; was[screen].since = n->frame; }
    was[screen].known = 1; was[screen].at = n->frame;
    return was[screen].wide;
}
static float width_of(const HdSnap *n, const HdSettings *S, int e, int screen, int is3d, int w, int h) {    /* half the picture's width in DS pixels */
    float x = 96.0f * (float)w / (float)h;
    return S->wide && is3d && !S->original && x > 128 && widens(n, e, screen) ? (x > 220 ? 220 : x) : 128;
}
static void put(const HdSnap *n, const HdSettings *S, int screen, GLuint fbo, int w, int h, GLuint t3) {
    int is3d, e = engine_of(n, screen, &is3d);
    float ex = width_of(n, S, e, screen, is3d, w, h), k = (float)w / (ex * 2) < (float)h / 192 ? (float)w / (ex * 2) : (float)h / 192;
    full(fbo, w, h, p_screen);
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    bind(0, t_rec[e]); bind(1, t_line[e]); bind(2, t_i2[e]); bind(3, t3 ? t3 : t_white); bind(4, t_fb[screen]);
    glUniform4f(uni(p_screen, "v"), (float)w / 2, (float)h / 2, k, 0); glUniform2f(uni(p_screen, "ext"), ex, ext3);
    glUniform1i(uni(p_screen, "smooth2"), S->smooth2d); glUniform1i(uni(p_screen, "orig"), S->original); glUniform1i(uni(p_screen, "has3"), t3 != 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* what is to be drawn before the screens, for a screen of w x h that shows the 3D */
static GLuint prepare(HdSnap *n, const HdSettings *S, const int size[2][2]) {
    GLuint t3 = 0;
    if (S->original) {
        for (int k = 0; k < 2; k++) { bind(4, t_fb[k]); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, n->fb[k]); }
        return 0;
    }
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST);
    for (int e = 0; e < 2; e++) notes(n, e, S);
    for (int k = 0; k < 2; k++) {
        int is3d;
        int e3 = engine_of(n, k, &is3d);
        int any = 0;
        for (int y = 0; y < 192; y++) any |= n->line[0][y].is3d && n->line[0][y].screen == k;
        if (!any || !n->has3d || !size[k][0]) continue;
        ext3 = width_of(n, S, e3, k, is3d, size[k][0], size[k][1]);
        float s = (float)size[k][0] / (ext3 * 2) < (float)size[k][1] / 192 ? (float)size[k][0] / (ext3 * 2) : (float)size[k][1] / 192;
        if (S->scale == 4) s *= 2; else if (S->scale == 3) s *= 1.5f;
        if (s > 2160 / 192.0f) s = 2160 / 192.0f;
        t3 = draw3d(n, S, (int)(ext3 * 2 * s) & ~3, (int)(192 * s) & ~3);
    }
    return t3;
}

void gl_draw(HdSnap *n, const HdSettings *S) {
    int size[2][2] = {{0, 0}, {0, 0}};
    for (int i = 0; i < 2; i++) if (win[i]) { eglQuerySurface(dpy, win[i], EGL_WIDTH, &size[i][0]); eglQuerySurface(dpy, win[i], EGL_HEIGHT, &size[i][1]); }
    if (!win[0] && !win[1]) return;
    eglMakeCurrent(dpy, idle, idle, ctx);
    GLuint t3 = prepare(n, S, size);
    for (int i = 0; i < 2; i++) {
        if (!win[i] || size[i][0] < 1 || size[i][1] < 1) continue;
        if (n->turns && !S->original && n->line[0][96].screen != i) continue;           /* its own turn comes next: until then it keeps its last picture */
        if (!eglMakeCurrent(dpy, win[i], win[i], ctx)) continue;
        put(n, S, i, 0, size[i][0], size[i][1], t3);
        eglSwapBuffers(dpy, win[i]);
    }
    eglMakeCurrent(dpy, idle, idle, ctx);
    static int told;
    GLenum e = glGetError();
    if (e && told++ < 5) fprintf(stderr, "hd: OpenGL error %x\n", e);
}

int gl_grab(HdSnap *n, const HdSettings *S, int screen, int w, int h, u32 *px) {
    static GLuint t, f;
    if (n->turns && !S->original && n->line[0][96].screen != screen) return 0;          /* as gl_draw: px keeps the last one */
    int bad = 0, size[2][2] = {{0, 0}, {0, 0}};
    size[screen][0] = w; size[screen][1] = h;
    GLuint t3 = prepare(n, S, size);
    GLuint nt = tex2d(GL_RGBA8, w, h, GL_RGBA, GL_UNSIGNED_BYTE, 0, GL_NEAREST);
    f = target(f, nt, 0, 0, 0, &bad);
    if (t) glDeleteTextures(1, &t);
    t = nt;
    put(n, S, screen, f, w, h, t3);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    GLenum e = glGetError();
    if (e || bad) { fprintf(stderr, "hd: OpenGL error %x\n", e); return 1; }
    return 0;
}
