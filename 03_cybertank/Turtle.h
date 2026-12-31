#pragma once
#include "Light.h"
namespace tide {

// 龟甲侧视轮廓：u∈[0,1] 从前缘到后缘。最高点偏前，后缘缓缓收低。
inline float shellX(float u) { return -38.f + 78.f * u; }
inline float shellTop(float u) {
  return -3.f - 24.f * sinf(3.14159f * u) * (1 - .22f * u) - 2.f * u;
}
inline float shellBottom(float u) {
  return -1.f + 4.f * u + 2.5f * sinf(3.14159f * u) * (1 - u);
}

// 桨状肢：肩关节为轴划水，桨尖随行程后弯。side=+1/-1 相位相反
//（近侧下划时远侧回收），base 是行程中心角：前肢约 2.05（前下方），后肢约 .55（后下方）。
inline void turtleFlipper(float beat, float rootX, float rootY,
                          float len, float base, int side, float power) {
  float sweep = sinf(beat);
  float a0 = base + side * .48f * sweep;
  float curl = .5f + .3f * fabsf(sweep);
  float prevX = rootX, prevY = rootY, prevW = 2.2f, tipX = rootX, tipY = rootY;
  for (int j = 1; j <= 15; ++j) {
    float t = j / 15.f;-
    float a = a0 - curl * t * t;
    float c = cosf(a), s = sinf(a);
    float x = rootX + len * t * c;
    float y = rootY + len * t * s;
    float w = 2.2f + 6.3f * sinf(3.14159f * t) * (1 - .25f * t);  // 根窄、中宽、尖收
    float nx = -s, ny = c;                                       // 桨叶法线
    move(prevX + nx * prevW, prevY + ny * prevW);
    trace(x + nx * w, y + ny * w, power * (1 - .42f * t), 1.1f);  // 前缘更亮
    move(prevX - nx * prevW, prevY - ny * prevW);
    trace(x - nx * w, y - ny * w, power * (.62f - .3f * t), 1.02f);
    if (j % 3 == 0) {                                            // 弦线把桨叶填实
      move(x + nx * w, y + ny * w);
      trace(x - nx * w, y - ny * w, power * (.82f - .38f * t), w * .5f);
    }
    prevX = x; prevY = y; prevW = w;
    tipX = x; tipY = y;
  }
  bead(tipX, tipY, 1.4f, power * .55f);
}

// 一只海龟：暖褐网格盾甲 + 四肢交替划水 + 带鳞斑的头颈。
// scale 用于鱼缸内缩小；offX/offY 在鱼缸里把它挪到左上水域（单看时居中）。
inline void turtle(float p, float scale = 1.0f, float offX = 0.f, float offY = 0.f) {
  float beat = 2.8f * p;
  // 巡游节奏比蝠鲼慢得多：小范围漂浮，头部微微俯仰。
  pose(120 + 10 * sinf(.8f * p) + offX,
       104 + 15 * sinf(1.5f * p + .5f) + offY,
       .09f * sinf(.8f * p) + .04f * sinf(2.1f * p));
  co *= scale; si *= scale;

  // 远侧前后肢 + 尾（先画，根部被壳盖住）。
  turtleFlipper(beat, -22, -1, 31, 2.05f, -1, 100);
  turtleFlipper(beat, 34, -2, 14, .45f, -1, 78);
  move(39, 0); trace(47, 3, 140, 1.08f);
  move(39, 3); trace(46, 5.5f, 105, .98f);

  // 背甲：竖向盾片列，3 条亮带起伏出大盾片的分块感。
  for (int i = -17; i <= 17; ++i) {
    float su = i / 17.f, u = (su + 1) * .5f;
    move(shellX(u), shellBottom(u));
    trace(shellX(u), shellTop(u), 138 + 55 * cosf(18.5f * su + 1.3f), 1.35f);
  }
  // 生长纹：三条同心弧横过盾片列，交织出盾甲的网格。
  for (int j = 1; j <= 3; ++j) {
    float s = .3f + .21f * j;
    float rpx = shellX(0), rpy = 0.f;
    for (int k = 0; k <= 30; ++k) {
      float u = k / 30.f;
      float y = shellBottom(u) + (shellTop(u) - shellBottom(u)) * s;
      if (k) { move(rpx, rpy); trace(shellX(u), y, 70 + 46 * j, 1.05f); }
      rpx = shellX(u); rpy = y;
    }
  }
  // 甲缘上轮廓 + 鳞状缘板亮珠。
  float tpx = shellX(0), tpy = shellTop(0);
  for (int k = 1; k <= 44; ++k) {
    float u = k / 44.f;
    move(tpx, tpy);
    trace(shellX(u), shellTop(u), 228, 1.7f);
    if (k % 5 == 0) bead(shellX(u), shellTop(u) + 2.4f, 1.35f, k % 10 ? 205 : 238);
    tpx = shellX(u); tpy = shellTop(u);
  }
  // 腹缘（甲壳下沿）。
  float bpx = shellX(0), bpy = shellBottom(0);
  for (int k = 1; k <= 40; ++k) {
    float u = k / 40.f;
    move(bpx, bpy);
    trace(shellX(u), shellBottom(u), 210, 1.9f);
    bpx = shellX(u); bpy = shellBottom(u);
  }
  // 盾心高光（落在亮带中心）。
  static const float spotU[4] = {-.07f, .27f, .61f, .94f};
  for (int i = 0; i < 4; ++i) {
    float u = (spotU[i] + 1) * .5f;
    bead(shellX(u), (shellTop(u) + shellBottom(u)) * .5f, 1.7f, 236);
  }

  // 颈与头：竖向短线填出圆头，吻尖、下颌、亮眼和鳞斑。
  move(-36, -7); trace(-42, -9, 165, 1.3f);
  move(-36, -1); trace(-42, -4, 128, 1.15f);
  for (int i = -4; i <= 4; ++i) {
    float u = i / 4.f, g = sqrtf(1 - u * u);
    move(-48 + 7 * u, -6 - 7 * g);
    trace(-48 + 7 * u, -6 + 4.5f * g, 128 + 42 * u * u, 1.06f);
  }
  move(-54.5f, -4); trace(-56, -6.5f, 190, .9f);
  move(-55.5f, -3.5f); trace(-50, -1.5f, 150, 1.05f);
  bead(-50, -8, 2.1f, 128);
  bead(-50, -8, 1.15f, 242);
  bead(-46, -10.5f, 1.05f, 200);
  bead(-43.5f, -3, .95f, 185);
  bead(-51, -2.5f, .9f, 175);

  // 近侧前后肢（最后画，划水时盖在壳前）。
  turtleFlipper(beat, 36, 2, 15, .55f, 1, 120);
  turtleFlipper(beat, -24, 1, 34, 2.05f, 1, 175);
}
}
