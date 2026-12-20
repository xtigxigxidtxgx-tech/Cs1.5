
// main.c - FPS 3D estilo CS para PS2 (ps2sdk + gsKit, sin motor externo)
// Motor original inspirado en CS. Sin assets de Valve.
#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <libpad.h>
#include <gsKit.h>
#include <dmaKit.h>
#include <math.h>
#include <stdlib.h>

#define W 640
#define H 448
#define MAPW 7
#define MAPH 7
#define WALL_H 2.6f

static GSGLOBAL *gs;
static char padBuf[256] __attribute__((aligned(64)));

// 0 vacío | 1 hormigón | 2 contenedor rojo | 3 caja verde
static const int world[MAPH][MAPW] = {
    {1,1,1,1,1,1,1},
    {1,0,0,0,0,0,1},
    {1,0,2,0,3,0,1},
    {1,0,0,0,0,0,1},
    {1,0,3,0,2,0,1},
    {1,0,0,0,0,0,1},
    {1,1,1,1,1,1,1},
};

static float px = 3.5f, py = 3.5f, yaw = 0.0f, pitch = 0.0f;
static float jumpZ = 0.0f, vz = 0.0f;
static int hp = 100, armor = 100, money = 16000;
static float knifeT = 0.0f;

typedef struct { float x, y, z; } V3;
typedef struct { float x, y; int ok; } P2;
typedef struct { V3 a, b, c, d; int type, normal; float dist; } Face;

static Face faces[256];
static int faceCount = 0;

static u64 col(int r, int g, int b) {
    if (r < 0) r = 0; if (r > 255) r = 255;
    if (g < 0) g = 0; if (g > 255) g = 255;
    if (b < 0) b = 0; if (b > 255) b = 255;
    return GS_SETREG_RGBAQ(r, g, b, 0, 0);
}

static void sprite(float x, float y, float w, float h, u64 c) {
    if (w <= 0 || h <= 0) return;
    gsKit_prim_sprite(gs, x, y, w, h, c);
}

static int solid(int x, int y) {
    if (x < 0 || y < 0 || x >= MAPW || y >= MAPH) return 1;
    return world[y][x] != 0;
}

static P2 project(V3 p) {
    P2 o;
    float eye = 1.15f + jumpZ;
    float dx = p.x - px, dy = p.y - py, dz = p.z - eye;

    float cy = cosf(yaw), sy = sinf(yaw);
    float rx = dx * -sy + dy * cy;   // derecha
    float rz = dx *  cy + dy * sy;   // adelante
    float ry = dz;                   // arriba

    float cp = cosf(pitch), sp = sinf(pitch);
    float ry2 = ry * cp - rz * sp;
    float rz2 = ry * sp + rz * cp;

    if (rz2 < 0.08f) { o.ok = 0; o.x = o.y = 0; return o; }

    float f = 330.0f; // focal ~66°
    o.x = W * 0.5f + rx * f / rz2;
    o.y = H * 0.5f - ry2 * f / rz2;
    o.ok = 1;
    return o;
}

static void sortFloats(float *v, int n) {
    for (int i = 1; i < n; i++) {
        float t = v[i]; int j = i - 1;
        while (j >= 0 && v[j] > t) { v[j + 1] = v[j]; j--; }
        v[j + 1] = t;
    }
}

static void fillPoly(P2 p[4], u64 c) {
    for (int i = 0; i < 4; i++) if (!p[i].ok) return;

    float ymin = p[0].y, ymax = p[0].y;
    for (int i = 1; i < 4; i++) {
        if (p[i].y < ymin) ymin = p[i].y;
        if (p[i].y > ymax) ymax = p[i].y;
    }
    int y0 = (int)floorf(ymin), y1 = (int)ceilf(ymax);
    if (y0 < 0) y0 = 0;
    if (y1 > H) y1 = H;

    for (int y = y0; y < y1; y++) {
        float xs[8]; int n = 0;
        for (int i = 0; i < 4; i++) {
            int j = (i + 1) & 3;
            float ya = p[i].y, yb = p[j].y;
            if (ya == yb) continue;
            if ((y >= ya && y < yb) || (y >= yb && y < ya)) {
                float t = (y - ya) / (yb - ya);
                xs[n++] = p[i].x + t * (p[j].x - p[i].x);
            }
        }
        if (n < 2) continue;
        sortFloats(xs, n);
        for (int k = 0; k + 1 < n; k += 2)
            sprite(xs[k], (float)y, xs[k + 1] - xs[k], 1.0f, c);
    }
}

static void drawLine(float x0, float y0, float x1, float y1, u64 c, int thick) {
    int steps = (int)fmaxf(fabsf(x1 - x0), fabsf(y1 - y0));
    if (steps < 1) steps = 1;
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / (float)steps;
        float x = x0 + (x1 - x0) * t;
        float y = y0 + (y1 - y0) * t;
        sprite(x - thick * 0.5f, y - thick * 0.5f, (float)thick, (float)thick, c);
    }
}

static void addFace(V3 a, V3 b, V3 c, V3 d, int type, int normal) {
    if (faceCount >= 256) return;
    float cx = (a.x + b.x + c.x + d.x) * 0.25f;
    float cy = (a.y + b.y + c.y + d.y) * 0.25f;
    float dx = cx - px, dy = cy - py;
    faces[faceCount].a = a; faces[faceCount].b = b;
    faces[faceCount].c = c; faces[faceCount].d = d;
    faces[faceCount].type = type;
    faces[faceCount].normal = normal;
    faces[faceCount].dist = dx * dx + dy * dy;
    faceCount++;
}

static int faceCmp(const void *A, const void *B) {
    const Face *a = (const Face *)A, *b = (const Face *)B;
    if (a->dist < b->dist) return 1;
    if (a->dist > b->dist) return -1;
    return 0;
}

static void buildFaces(void) {
    faceCount = 0;
    for (int y = 0; y < MAPH; y++) {
        for (int x = 0; x < MAPW; x++) {
            int t = world[y][x];
            if (!t) continue;
            float x0 = (float)x, x1 = x0 + 1.0f;
            float y0 = (float)y, y1 = y0 + 1.0f;

            if (!solid(x + 1, y)) // cara este
                addFace((V3){x1,y0,0}, (V3){x1,y1,0}, (V3){x1,y1,WALL_H}, (V3){x1,y0,WALL_H}, t, 0);
            if (!solid(x - 1, y)) // cara oeste
                addFace((V3){x0,y1,0}, (V3){x0,y0,0}, (V3){x0,y0,WALL_H}, (V3){x0,y1,WALL_H}, t, 1);
            if (!solid(x, y + 1)) // cara sur
                addFace((V3){x1,y1,0}, (V3){x0,y1,0}, (V3){x0,y1,WALL_H}, (V3){x1,y1,WALL_H}, t, 2);
            if (!solid(x, y - 1)) // cara norte
                addFace((V3){x0,y0,0}, (V3){x1,y0,0}, (V3){x1,y0,WALL_H}, (V3){x0,y0,WALL_H}, t, 3);
        }
    }
    qsort(faces, faceCount, sizeof(Face), faceCmp);
}

static void drawFace(const Face *f) {
    P2 p[4] = { project(f->a), project(f->b), project(f->c), project(f->d) };
    for (int i = 0; i < 4; i++) if (!p[i].ok) return;

    float dist = sqrtf(f->dist);
    int shade = 235 - (int)(dist * 24.0f);
    if (f->normal == 1 || f->normal == 3) shade = shade * 68 / 100;
    if (shade < 28) shade = 28;
    if (shade > 255) shade = 255;

    int r = 165, g = 165, b = 175;              // hormigón
    if (f->type == 2) { r = 165; g = 68; b = 38; }  // contenedor rojo
    if (f->type == 3) { r = 55;  g = 155; b = 82; } // caja verde

    u64 c = col(r * shade / 255, g * shade / 255, b * shade / 255);
    u64 dark = col(r * shade / 420, g * shade / 420, b * shade / 420);

    fillPoly(p, c);

    // Borde + panelado tipo contenedor/hormigón
    drawLine(p[0].x, p[0].y, p[1].x, p[1].y, dark, 2);
    drawLine(p[1].x, p[1].y, p[2].x, p[2].y, dark, 2);
    drawLine(p[2].x, p[2].y, p[3].x, p[3].y, dark, 2);
    drawLine(p[3].x, p[3].y, p[0].x, p[0].y, dark, 2);

    float mAD_x = (p[0].x + p[3].x) * 0.5f, mAD_y = (p[0].y + p[3].y) * 0.5f;
    float mBC_x = (p[1].x + p[2].x) * 0.5f, mBC_y = (p[1].y + p[2].y) * 0.5f;
    float mAB_x = (p[0].x + p[1].x) * 0.5f, mAB_y = (p[0].y + p[1].y) * 0.5f;
    float mDC_x = (p[3].x + p[2].x) * 0.5f, mDC_y = (p[3].y + p[2].y) * 0.5f;
    drawLine(mAD_x, mAD_y, mBC_x, mBC_y, dark, 2);
    drawLine(mAB_x, mAB_y, mDC_x, mDC_y, dark, 2);
}

// ---------- Fuente 3x5 para HUD ----------
static const u8 GLYPH[11][5] = {
    {7,5,5,5,7}, {2,6,2,2,7}, {7,1,7,4,7}, {7,1,7,1,7}, {5,5,7,1,1},
    {7,4,7,1,7}, {7,4,7,5,7}, {7,1,2,2,2}, {7,5,7,5,7}, {7,5,7,1,7},
    {2,7,6,7,2}, // $
};

static void drawGlyph(float x, float y, int idx, int s, u64 c) {
    for (int r = 0; r < 5; r++)
        for (int b = 2; b >= 0; b--)
            if ((GLYPH[idx][r] >> b) & 1)
                sprite(x + (2 - b) * s, y + r * s, (float)s, (float)s, c);
}

static void drawNumber(float x, float y, int value, int s, u64 c) {
    char buf[8]; int n = 0, v = value;
    if (v == 0) buf[n++] = '0';
    while (v > 0 && n < 7) { buf[n++] = (char)('0' + (v % 10)); v /= 10; }
    for (int i = n - 1; i >= 0; i--) { drawGlyph(x, y, buf[i] - '0', s, c); x += 4 * s; }
}

static void drawRadar(void) {
    float rx = 14, ry = 14, cell = 13;
    sprite(rx - 3, ry - 3, MAPW * cell + 6, MAPH * cell + 6, col(8, 55, 8));
    sprite(rx, ry, MAPW * cell, MAPH * cell, col(18, 105, 22));
    for (int y = 0; y < MAPH; y++)
        for (int x = 0; x < MAPW; x++)
            if (world[y][x])
                sprite(rx + x * cell + 1, ry + y * cell + 1, cell - 2, cell - 2, col(65, 205, 75));
    sprite(rx + px * cell - 2, ry + py * cell - 2, 5, 5, col(255, 255, 255));
}

static void drawKnife(void) {
    float swing = (knifeT > 0.0f) ? sinf((1.0f - knifeT) * 3.14159f) : 0.0f;
    float hx = W * 0.68f, hy = H * 0.96f;
    float ang = -2.18f - swing * 0.72f;
    float len = 225.0f + swing * 48.0f;

    // Hoja roja segmentada, se afina a la punta
    for (int i = 0; i < 26; i++) {
        float s = i / 25.0f;
        float x = hx + cosf(ang) * s * len;
        float y = hy + sinf(ang) * s * len;
        float w = 18.0f * (1.0f - s * 0.80f);
        int rr = 145 + (int)(80 * s);
        sprite(x - w * 0.5f, y - w * 0.5f, w, w, col(rr, 12, 16));
    }
    // Filo claro
    for (int i = 1; i < 24; i++) {
        float s = i / 24.0f;
        float x = hx + cosf(ang) * s * len + 4.0f;
        float y = hy + sinf(ang) * s * len + 4.0f;
        sprite(x - 1, y - 1, 3, 3, col(235, 95, 95));
    }
    // Canal central oscuro
    for (int i = 2; i < 19; i++) {
        float s = i / 19.0f;
        float x = hx + cosf(ang) * s * len;
        float y = hy + sinf(ang) * s * len;
        sprite(x - 2, y - 2, 4, 4, col(65, 5, 8));
    }
    // Empuñadura
    sprite(hx - 16, hy - 12, 68, 34, col(28, 24, 22));
    sprite(hx - 16, hy - 12, 68, 6,  col(62, 57, 52));
    // Guantes tácticos con remaches
    sprite(W * 0.76f, H * 0.85f, 132, 76, col(34, 32, 30));
    sprite(W * 0.76f + 18, H * 0.85f + 12, 10, 10, col(125, 125, 125));
    sprite(W * 0.76f + 100, H * 0.85f + 12, 10, 10, col(125, 125, 125));
    sprite(W * 0.05f, H * 0.87f, 118, 68, col(34, 32, 30));
    sprite(W * 0.05f + 16, H * 0.87f + 10, 10, 10, col(125, 125, 125));
}

static void drawHUD(void) {
    u64 yellow = col(240, 220, 60);

    // Salud
    sprite(20, H - 34, 14, 5, yellow);
    sprite(24, H - 38, 5, 13, yellow);
    sprite(44, H - 30, 150, 14, col(60, 0, 0));
    sprite(44, H - 30, (hp * 150) / 100, 14, col(0, 220, 0));
    drawNumber(200, H - 34, hp, 3, yellow);

    // Armadura
    sprite(300, H - 36, 16, 12, yellow);
    sprite(303, H - 24, 10, 5,  yellow);
    sprite(330, H - 30, 150, 14, col(0, 0, 60));
    sprite(330, H - 30, (armor * 150) / 100, 14, col(80, 170, 255));
    drawNumber(486, H - 34, armor, 3, yellow);

    // $ 16000
    drawGlyph(W - 150, H - 34, 10, 3, yellow);
    drawNumber(W - 128, H - 34, money, 3, yellow);

    // Mira verde
    sprite(W / 2 - 1, H / 2 - 9, 2, 7, col(0, 255, 0));
    sprite(W / 2 - 1, H / 2 + 2, 2, 7, col(0, 255, 0));
    sprite(W / 2 - 9, H / 2 - 1, 7, 2, col(0, 255, 0));
    sprite(W / 2 + 2, H / 2 - 1, 7, 2, col(0, 255, 0));
}

static void render(void) {
    int horizon = H / 2 + (int)(pitch * 170.0f) - (int)(jumpZ * 185.0f);

    gsKit_clear(gs, col(8, 10, 14));

    // Cielo en bandas
    for (int i = 0; i < 24; i++) {
        int y = horizon - (24 - i) * 18;
        int s = 28 + i * 5;
        sprite(0, (float)y, W, 19, col(s, s + 8, s + 28));
    }
    // Suelo en bandas
    for (int i = 0; i < 24; i++) {
        int y = horizon + i * 18;
        int s = 82 - i * 3;
        if (s < 18) s = 18;
        sprite(0, (float)y, W, 19, col(s, s - 6, s - 14));
    }

    // Raíles 3D en el suelo
    for (int rail = 0; rail < 2; rail++) {
        float x = (rail == 0) ? 3.05f : 3.95f;
        P2 a = project((V3){x, 0.0f, 0.02f});
        P2 b = project((V3){x, 7.0f, 0.02f});
        if (a.ok && b.ok) drawLine(a.x, a.y, b.x, b.y, col(95, 88, 78), 4);
    }
    // Juntas horizontales del suelo
    for (int y = 1; y < MAPH; y++) {
        P2 a = project((V3){0.0f, (float)y, 0.02f});
        P2 b = project((V3){7.0f, (float)y, 0.02f});
        if (a.ok && b.ok) drawLine(a.x, a.y, b.x, b.y, col(42, 39, 34), 2);
    }

    // Paredes 3D, pintor de atrás hacia adelante
    buildFaces();
    for (int i = 0; i < faceCount; i++) drawFace(&faces[i]);

    drawRadar();
    drawKnife();
    drawHUD();
}

static void update(void) {
    struct padButtonStatus pad;
    padRead(0, 0, (u8 *)&pad);
    const float dt = 1.0f / 60.0f;

    float rot = (pad.rjoy_h - 128) / 128.0f;
    float pit = (pad.rjoy_v - 128) / 128.0f;
    float fwd = (128 - pad.ljoy_v) / 128.0f;
    float str = (pad.ljoy_h - 128) / 128.0f;
    if (fabsf(rot) < 0.18f) rot = 0;
    if (fabsf(pit) < 0.18f) pit = 0;
    if (fabsf(fwd) < 0.18f) fwd = 0;
    if (fabsf(str) < 0.18f) str = 0;

    yaw += rot * 0.055f;
    pitch += pit * 0.030f;
    if (pitch > 0.85f) pitch = 0.85f;
    if (pitch < -0.85f) pitch = -0.85f;

    float speed = 0.088f;
    float nx = px + cosf(yaw) * fwd * speed - sinf(yaw) * str * speed;
    float ny = py + sinf(yaw) * fwd * speed + cosf(yaw) * str * speed;
    if (!solid((int)nx, (int)py)) px = nx;
    if (!solid((int)px, (int)ny)) py = ny;

    // Salto con X + gravedad
    int onGround = (jumpZ <= 0.0f);
    if (onGround && (pad.btns & PAD_CROSS)) vz = 4.7f;
    vz -= 10.8f * dt;
    jumpZ += vz * dt;
    if (jumpZ <= 0.0f) { jumpZ = 0.0f; vz = 0.0f; }

    // Knife con R1
    if ((pad.btns & PAD_R1) && knifeT <= 0.0f) knifeT = 1.0f;
    if (knifeT > 0.0f) knifeT -= dt * 1.9f;
    if (knifeT < 0.0f) knifeT = 0.0f;

    // Reset
    if (pad.btns & PAD_START) {
        hp = 100; armor = 100; money = 16000;
        px = 3.5f; py = 3.5f; yaw = 0.0f; pitch = 0.0f;
        jumpZ = 0.0f; vz = 0.0f; knifeT = 0.0f;
    }
}

int main(void) {
    SifInitRpc(0);
    SifLoadModule("rom0:SIO2MAN", 0, NULL);
    SifLoadModule("rom0:PADMAN", 0, NULL);

    padInit(0);
    padPortOpen(0, 0, padBuf);

    gs = gsKit_init_global();
    gsKit_init_screen(gs);
    gs->PSM = GS_PSM_CT24;
    gs->Mode = GS_MODE_PAL;   // GS_MODE_NTSC si tu consola es NTSC
    gs->Width = W;
    gs->Height = H;
    gsKit_mode_switch(gs, GS_ONESHOT);

    while (1) {
        update();
        render();
        gsKit_queue_exec(gs);
        gsKit_sync_flip(gs);
    }
    return 0;
}
