#pragma once
#include "Jelly.h"
#include "Manta.h"
#include "Tank.h"
#include "Guppy.h"
namespace tide {
// shared
inline void render(int ray,float cycle) {
  erase();
  float p=cycle*6.2831853f;
  if(ray==2) { tank(p); return; }
  if(ray==3) { reef(p); return; }
  ink=-1;
  palette(ray==1 ? 1 : 0);
  plankton(p);
  if(ray==0) jelly(p);
  else if(ray==1) manta(p);
}
}
