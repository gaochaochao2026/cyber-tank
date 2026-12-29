#pragma once
#include "Light.h"
#include "Habitat.h"
namespace tide {
// shared
// Eight 32-step tints share the four 64-level banks, so every fish keeps a
// silver body and its own fin colour inside one 256-entry palette.
inline void tint(int k,int deep,int bright,int tip) {
  for(int l=0;l<32;l++) {
    int a,b,u;
    if(l<9) { a=0; b=deep; u=l*7; }
    else if(l<21) { a=deep; b=bright; u=(l-9)*64/12; }
    else { a=bright; b=tip; u=(l-21)*64/11; }
    colors[(k>>1)*64+(k&1)*32+l]=
      ((ramp(a>>16,b>>16,u)>>3)<<11)|((ramp((a>>8)&255,(b>>8)&255,u)>>2)<<5)|(ramp(a&255,b&255,u)>>3);
  }
}
// One tinted speck without the halo that trace() adds.
inline void fleck(float x,float y,float radius,int k,int level) {
  if(level<1) return;
  int l=int(x-radius), r=int(x+radius), top=int(y-radius), bot=int(y+radius);
  if(l<0) l=0; if(r>239) r=239; if(top<0) top=0; if(bot>239) bot=239;
  float gain=level/(radius*radius);
  for(int j=top;j<=bot;j++) {
    float row=level-(y-j)*(y-j)*gain;
    if(row<=0) continue;
    for(int i=l;i<=r;i++) {
      float v=row-(x-i)*(x-i)*gain;
      if((int)v>(light[j*240+i]&63)) light[j*240+i]=(k>>1)<<6|(k&1)*32+(int)v;
    }
  }
}
// A thin line; with a halo it also lays in a faint glow on alternate steps.
inline void strand(float x0,float y0,float x1,float y1,int k,int level,float radius,int halo) {
  if(level<1) return;
  float dx=x1-x0, dy=y1-y0;
  float major=fabsf(dx)>fabsf(dy)?fabsf(dx):fabsf(dy);
  int n=1+int(major*1.12f);
  for(int q=1;q<=n;q++) {
    float t=float(q)/n, x=x0+dx*t, y=y0+dy*t;
    if(halo && (q&1)) fleck(x,y,radius*2.7f,k,int(level*.24f));
    fleck(x,y,radius,k,level);
  }
}

// Guppies swim in three dimensions: psi is the heading in the horizontal
// plane (0: right, +-pi/2: straight away from or towards the viewer), so a
// turn towards the camera foreshortens the body instead of flipping it.
// Kinds: 0 red tuxedo, 1 neon blue, 2 gold, 3 turquoise.
static const int GUPPIES=6;
static float gx[6],gy[6],gz[6],gpsi[6],gphi[6],gspeed[6],ggoal[6];
static float gwx[6],gwy[6],gwz[6],ghold[6],gleg[6],gbeat[6],grow[6],gsize[6];
static int gkind[6]={0,1,2,3,1,0};
static float gTopT[41],gBotT[41];
static float reefClock=0;

inline float gTop(float s) {
  float f=s*40; int a=int(f); if(a>39) a=39;
  return gTopT[a]+(gTopT[a+1]-gTopT[a])*(f-a);
}
inline float gBot(float s) {
  float f=s*40; int a=int(f); if(a>39) a=39;
  return gBotT[a]+(gBotT[a+1]-gBotT[a])*(f-a);
}
inline float gRise(float s,float lo,float hi) {
  float t=limitTo((s-lo)/(hi-lo),0,1); return t*t*(3-2*t);
}
inline int gFlank(int kind,float s) {
  return kind==0?7+15*gRise(s,.36f,.8f):kind==1?12+9*s:kind==2?19-4*s:9+12*gRise(s,.3f,.85f);
}
inline int gTail(int kind,float e,float r) {
  int l=4+15*r;
  if(kind==0) l+=7*(1-e*e)*r;
  else if(kind==1) { if(r>.76f) l+=8; if(r>.5f) l+=4*(1-e*e); }
  else if(kind==2) l+=6*e*e*r;
  else { l+=5*(1-e*e)*r; if(r>.8f) l+=4; }
  return l+3>30?30:l+3;
}
inline float gWrap(float a) { return a-6.2831853f*floorf(a/6.2831853f+.5f); }
inline void pickWaypoint(int i) {
  for(int t=0;t<12;t++) {
    gwx[i]=between(50,190); gwy[i]=between(62,188); gwz[i]=between(-.85f,.85f);
    float dx=gwx[i]-gx[i], dy=gwy[i]-gy[i], dz=(gwz[i]-gz[i])*40;
    float r=sqrtf((gwx[i]-120)*(gwx[i]-120)+(gwy[i]-120)*(gwy[i]-120));
    if(r<94 && (dx*dx+dy*dy+dz*dz>70*70 || t==11)) return;
  }
}
inline void startReef(int seed) {
  rngState=seed&65535;
  reefClock=0;
  for(int j=0;j<=40;j++) {
    float s=j*.025f;
    float ft=s<.38f?powf(sinf(1.5707963f*s/.38f),.8f):1-.72f*powf((s-.38f)/.62f,1.25f);
    float fb=s<.46f?powf(sinf(1.5707963f*s/.46f),.8f):1-.70f*powf((s-.46f)/.54f,1.2f);
    gTopT[j]=-8.4f*ft; gBotT[j]=7.8f*fb;
  }
  static const float sizes[GUPPIES]={1.02f,.9f,1.06f,.86f,.95f,.8f};
  for(int i=0;i<GUPPIES;i++) {
    gx[i]=46+29*i; gy[i]=80+(i*47)%96; gz[i]=(i%3-1)*.5f;
    gpsi[i]=i&1?.3f:-.3f; gphi[i]=0; gspeed[i]=16; ghold[i]=0; gleg[i]=0;
    gbeat[i]=i*1.3f; grow[i]=i*.9f; gsize[i]=sizes[i];
    pickWaypoint(i); ggoal[i]=between(13,23);
  }
}
// Long glides between waypoints, easing out into a hover now and then.
inline void stepReef(float dt) {
  reefClock+=dt;
  for(int i=0;i<GUPPIES;i++) {
    float dx=gwx[i]-gx[i], dy=gwy[i]-gy[i], dz=(gwz[i]-gz[i])*40;
    gleg[i]+=dt;
    if(ghold[i]>0) {
      ghold[i]-=dt;
      if(ghold[i]<=0) { pickWaypoint(i); ggoal[i]=between(13,23); gleg[i]=0; }
    } else if(dx*dx+dy*dy+dz*dz<81 || gleg[i]>12) {
      ghold[i]=between(1.2f,3.2f); gleg[i]=0; ggoal[i]=between(3,7);
    }
    if((gx[i]-120)*(gx[i]-120)+(gy[i]-120)*(gy[i]-120)>86*86) { dx=120-gx[i]; dy=120-gy[i]; dz=0; }
    float goal=atan2f(dz,dx)+.12f*sinf(reefClock*.7f+i*1.9f);
    gpsi[i]=gWrap(gpsi[i]+limitTo(gWrap(goal-gpsi[i])*2.4f,-1.2f,1.2f)*dt);
    float pitch=limitTo(atan2f(dy,sqrtf(dx*dx+dz*dz)+.001f),-.6f,.6f);
    gphi[i]+=(pitch-gphi[i])*limitTo(dt*2.2f,0,1);
    gspeed[i]+=(ggoal[i]-gspeed[i])*limitTo(dt*1.6f,0,1);
    float reach=gspeed[i]*cosf(gphi[i])*dt;
    gx[i]+=reach*cosf(gpsi[i]);
    gy[i]-=reach*sinf(gphi[i]);
    gz[i]=limitTo(gz[i]+reach*sinf(gpsi[i])/40,-1,1);
    float r=sqrtf((gx[i]-120)*(gx[i]-120)+(gy[i]-120)*(gy[i]-120));
    if(r>96) { gx[i]=120+(gx[i]-120)*96/r; gy[i]=120+(gy[i]-120)*96/r; }
    gbeat[i]=fmodf(gbeat[i]+dt*(5.5f+.2f*gspeed[i]),6.2831853f);
    grow[i]=fmodf(grow[i]+dt*(15+.25f*gspeed[i]),6.2831853f);
  }
}
inline void guppy(int i) {
  float c=cosf(gpsi[i]), s=sinf(gpsi[i]), cp=cosf(gphi[i]), sp=sinf(gphi[i]);
  float S=gsize[i]*(1-.17f*gz[i]), f=1-.12f*(gz[i]+1);
  int kind=gkind[i], fin=3+kind;
  float amp=.6f+.07f*gspeed[i], beat=gbeat[i], ox=gx[i], oy=gy[i];
  float fo=(.2f+.8f*fabsf(c))*f;  // fins seen edge-on nearly vanish
  auto lf=[&](float level) { return int(level*f); };
  auto wave=[&](float sig) { return amp*sig*sig*sinf(beat-2.3f*sig); };
  auto at=[&](float a,float v,float b,float &X,float &Y) {
    X=ox+S*(c*(a*cp+v*sp)+b*s); Y=oy+S*(v*cp-a*sp);
  };
  float X0,Y0,X1,Y1;
  // Caudal fan: the wave travels on past the peduncle, rays leading the membrane.
  float w1=wave(1), tips[14][2];
  for(int i2=0;i2<25;i2++) {
    bool main=(i2&1)==0;
    float u=(main?i2*.5f:(i2>>1)+.5f)/6.5f, e=u-1;
    float alpha=e*.6f, sn=sinf(alpha), cs=cosf(alpha);
    float len=(40-9*e*e)*(main?1:.955f);
    at(-25.5f,w1+e*1.5f,0,X0,Y0);
    for(int k=1;k<=6;k++) {
      float r=k/6.f, back=r*len*cs, w2=wave(1+back/52);
      at(-26-back,r*len*sn+w2,w2*1.4f,X1,Y1);
      strand(X0,Y0,X1,Y1,fin,lf(gTail(kind,e,r)*fo*(main?1:.6f)),.85f,0);
      X0=X1; Y0=Y1;
    }
    if(main) { tips[i2>>1][0]=X0; tips[i2>>1][1]=Y0; }
  }
  for(int t=1;t<14;t++) strand(tips[t-1][0],tips[t-1][1],tips[t][0],tips[t][1],fin,lf(30*fo),.8f,0);
  // Dorsal fin, its tips trailing the back.
  for(int i2=0;i2<15;i2++) {
    bool main=(i2&1)==0;
    float u=(main?i2*.5f:(i2>>1)+.5f)/7, sig=.46f+.24f*u, a=26-52*sig, w=wave(sig);
    float h=(3+7.5f*sqrtf(u*(2-u)))*(main?1:.92f), sweep=.2f+.6f*u, lift=wave(sig+.2f)-w;
    at(a,gTop(sig)+w,0,X0,Y0);
    at(a-h*sweep*.5f,gTop(sig)+w-h*.6f+lift*.3f,0,X1,Y1);
    strand(X0,Y0,X1,Y1,fin,lf((main?16+5*u:9+5*u)*fo),.8f,0);
    if(main) tips[i2>>1][0]=X1; tips[i2>>1][1]=Y1;
    at(a-h*sweep,gTop(sig)+w-h+lift,0,X0,Y0);
    strand(X1,Y1,X0,Y0,fin,lf((main?16+5*u:9+5*u)*fo),.8f,0);
  }
  // Gonopodium and a pelvic fin.
  at(-10.4f,gBot(.7f)+wave(.7f),0,X0,Y0);
  at(-22.9f,gBot(.7f)+wave(.7f)+3.2f+1.3f*(wave(.9f)-wave(.7f)),0,X1,Y1);
  strand(X0,Y0,X1,Y1,fin,lf(15*fo),.8f,0);
  float wp=wave(.36f);
  at(7.3f,gBot(.36f)+wp,0,X0,Y0);
  at(2.8f,gBot(.36f)+wp+4.2f,0,X1,Y1);
  strand(X0,Y0,X1,Y1,fin,lf(11),.75f,0);
  at(4.1f,gBot(.36f)+wp+4.6f,0,X1,Y1);
  strand(X0,Y0,X1,Y1,fin,lf(9),.75f,0);
  // Body: vertical ribs, dark back, bright flank, pale belly.
  float tx[41],ty[41],bx[41],by[41],kx[41],ky[41],lx[41],ly[41];
  for(int j=0;j<=40;j++) {
    float sig=j*.025f, a=26-52*sig, w=wave(sig), b=w*1.4f;
    float top=gTopT[j]+w, bot=gBotT[j]+w;
    at(a,top,b,tx[j],ty[j]); at(a,bot,b,bx[j],by[j]);
    at(a,top+.38f*(bot-top),b,kx[j],ky[j]); at(a,top+.7f*(bot-top),b,lx[j],ly[j]);
  }
  float thick=.95f+1.5f*fabsf(s);
  for(int j=0;j<=40;j++) {
    int side=lf(gFlank(kind,j*.025f));
    strand(tx[j],ty[j],(tx[j]+kx[j])*.5f,(ty[j]+ky[j])*.5f,2,lf(6),thick,0);
    strand((tx[j]+kx[j])*.5f,(ty[j]+ky[j])*.5f,kx[j],ky[j],2,(6+side)>>1,thick,0);
    strand(kx[j],ky[j],lx[j],ly[j],2,side,thick,0);
    strand(lx[j],ly[j],bx[j],by[j],2,lf(13),thick,0);
  }
  for(int j=1;j<=40;j++) {
    strand(tx[j-1],ty[j-1],tx[j],ty[j],2,lf(29),.95f,1);
    strand(bx[j-1],by[j-1],bx[j],by[j],2,lf(24),.9f,1);
  }
  for(int j=12;j<39;j++) strand(kx[j],ky[j],kx[j+1],ky[j+1],2,lf(26),.75f,0);
  // Fin colour washes over the rear flank, with iridescent flecks along the lateral line.
  for(int q=0;q<5;q++) {
    int j=24+q*3>38?38:24+q*3;
    fleck(kx[j],ky[j],1.9f,fin,lf(27)); fleck(lx[j],ly[j],1.7f,fin,lf(23));
  }
  float shine=.4f+.6f*fabsf(c);
  for(int q=0;q<7;q++) {
    int j=13+q*2>27?27:13+q*2;
    fleck(kx[j]+(lx[j]-kx[j])*.2f*(q%3),ky[j]+(ly[j]-ky[j])*.2f*(q%3),.85f,fin,lf((22+(q*5)%6)*shine));
  }
  // Gill cover.
  at(10.6f,gTop(.3f)+.7f+wave(.3f),0,X0,Y0);
  for(int k=1;k<=6;k++) {
    float t=k/6.f;
    at(10.6f-2.4f*sinf(3.14159265f*t),gTop(.3f)+.7f+(gBot(.33f)-gTop(.3f)-1.4f)*t+wave(.3f),0,X1,Y1);
    strand(X0,Y0,X1,Y1,2,lf(15),.75f,0);
    X0=X1; Y0=Y1;
  }
  // Eyes: dark pupil, amber iris, one glint. Both show when the fish faces us.
  float re=2.5f, we=2.6f*(c>=0?1:-1), cc=(c>=0?1:-1)*fmaxf(fabsf(c),.4f);
  auto eye=[&](float b) {
    float Xc,Yc; at(18.6f,-1.5f,b,Xc,Yc);
    int l=int(Xc-re*S)-1, r=int(Xc+re*S)+2, t=int(Yc-re*S)-1, bot=int(Yc+re*S)+2;
    if(l<0) l=0; if(r>239) r=239; if(t<0) t=0; if(bot>239) bot=239;
    for(int j=t;j<=bot;j++) for(int i2=l;i2<=r;i2++) {
      float xp=(i2+.5f-Xc)/S-b*s, yp=(j+.5f-Yc)/S;
      float a=(xp*cp-yp*sp)/cc, v=xp*sp+yp*cp;
      float d=sqrtf((a-18.6f)*(a-18.6f)+(v+1.5f)*(v+1.5f));
      if(d>re) continue;
      int idx=128+32+13;
      if(sqrtf((a-17.9f)*(a-17.9f)+(v+.8f)*(v+.8f))<.5f) idx=128+32+31;
      else if(d<re*.66f) idx=66;
      light[j*240+i2]=idx;
    }
  };
  eye(we);
  if(fabsf(c)<.5f) eye(-we);
  // Pectoral oars scull out of time with the tail.
  float row=.95f+.42f*sinf(grow[i]), side=c>=0?1:-1, fp=(.5f+.5f*fabsf(c))*f;
  auto pectoral=[&](float sign,float gain) {
    for(int i2=0;i2<9;i2++) {
      bool main=(i2&1)==0;
      float u=i2*.125f, beta=row+(u-.5f)*.6f, len=(8.5f-2.2f*fabsf(2*u-1))*(main?1:.9f);
      at(13.5f,1.3f+wp,0,X0,Y0);
      for(int k=1;k<=2;k++) {
        float r=k*.5f;
        at(13.5f-r*len*cosf(beta),1.3f+wp+r*len*sinf(beta)+.6f*r,r*len*.45f*sign,X1,Y1);
        strand(X0,Y0,X1,Y1,fin,lf((main?17:9)*fp*gain),.8f,0);
        X0=X1; Y0=Y1;
      }
    }
  };
  pectoral(side,1);
  if(fabsf(c)<.5f) pectoral(-side,(.5f-fabsf(c))*2);
}
inline void reef(float p) {
  tint(0,0x04122e,0x0a2f66,0x10507f); tint(1,0x0d3d7a,0x1f8fd0,0x7fe6ff);
  tint(2,0x22495f,0x9fd3e6,0xffffff); tint(3,0x5a0a04,0xd9341c,0xffb347);
  tint(4,0x071f66,0x2277ee,0x7df3ff); tint(5,0x6b3a02,0xe0a018,0xfff070);
  tint(6,0x003a3a,0x0fb8a0,0xa8ffe8); tint(7,0x141033,0x3a3a7a,0x9aa0ff);
  ink=0;
  plankton(p);
  fronds(26,233,52,p,.5f); fronds(198,234,58,p,.5f); fronds(122,240,26,p,.4f);
  bubbles(p,0);
  int order[GUPPIES]={0,1,2,3,4,5};
  for(int a=1;a<GUPPIES;a++)
    for(int b=a;b>0 && gz[order[b]]>gz[order[b-1]];b--) {
      int t=order[b]; order[b]=order[b-1]; order[b-1]=t;
    }
  for(int i=0;i<GUPPIES;i++) guppy(order[i]);
}
}
