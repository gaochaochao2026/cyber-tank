#pragma once
#include "Jelly.h"
#include "Manta.h"
#include "Turtle.h"
#include "Tank.h"
namespace tide {
// shared
inline void render(int ray,float cycle) {
  erase();
  float p=cycle*6.2831853f;
  if(ray==2) { tank(p); return; }
  if(ray==4) { ink=-1; palette(1); plankton(p); shark(); return; }
  if(ray==3) { ink=-1; palette(2); plankton(p); turtle(p); return; }
  ink=-1; palette(ray);
  plankton(p);
  if(ray) manta(p); else jelly(p);
}
}
