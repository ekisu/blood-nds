// 3D on the bottom screen, behind the sprites and layers. It replaces the bottom screen's text.
#include "runtime.h"

static int *names; // texture names, by asset
static int bound = -1;
static u32 lights;

static bool drawn; // something new since the last frame; if not, the screen keeps the old picture

static void space_show(void) {
    if (drawn) glFlush(0);
    drawn = false;
}

static void open_space(void) {
    drawn = true;
    if (space_on) return;
    if (canvas_on) stop("the canvas and 3D textures", "share memory: use one of them");
    space_on = true;
    powerOn(POWER_ALL);
    set_main_mode();
    REG_BG0CNT = BG_PRIORITY(3);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankF(VRAM_F_TEX_PALETTE);
    glInit();
    glEnable(GL_TEXTURE_2D | GL_ANTIALIAS | GL_BLEND);
    glClearColor(0, 0, 0, 0); // see-through, so the backdrop shows
    glClearPolyID(63);
    glClearDepth(GL_MAX_DEPTH);
    glViewport(0, 0, 255, 191);
    if (nds_texture_count) {
        static int name_room[256];
        if (nds_texture_count > 256) stop("more than 256 textures", "");
        names = name_room;
        glGenTextures(nds_texture_count, names);
        for (u32 i = 0; i < nds_texture_count; i++) {
            const NdsTexture *t = &nds_textures[i];
            glBindTexture(0, names[i]);
            if (!glTexImageNtr2D(GL_RGBA, t->w, t->h, TEXGEN_TEXCOORD | GL_TEXTURE_WRAP_S | GL_TEXTURE_WRAP_T, t->pixels, NULL))
                stop("textures do not fit in 128 KB", "");
        }
    }
    glLight(0, RGB15(31, 31, 31), floattov10(-0.5), floattov10(-0.6), floattov10(-0.6));
    lights = 1;
    space_frame = space_show;
}

void nds_space_camera(float ex, float ey, float ez, float ax, float ay, float az, float degrees) {
    open_space();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(degrees, 256.0f / 192.0f, 0.1f, 100);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    gluLookAt(ex, ey, ez, ax, ay, az, 0, 1, 0);
}

static v10 unit(float a) { return a >= 1 ? 0x1FF : a <= -1 ? -0x1FF : (v10)(a * 511); }

void nds_space_light(u32 n, float x, float y, float z, u32 rgb15) {
    open_space();
    if (n > 3) return;
    if (rgb15) { glLight(n, rgb15, unit(x), unit(y), unit(z)); lights |= BIT(n); }
    else lights &= ~BIT(n);
}

static void use_texture(u32 texture) {
    if ((int)texture == bound) return;
    glBindTexture(0, texture < nds_texture_count ? names[texture] : 0);
    bound = texture;
}

static u32 polygon_format(u32 alpha) {
    // Overlapping see-through polygons only mix when their ids differ.
    static u32 id;
    if (alpha < 31) id = (id + 1) % 62;
    return POLY_ALPHA(alpha > 31 ? 31 : alpha) | POLY_CULL_BACK | (alpha < 31 ? POLY_ID(id + 1) : POLY_ID(0));
}

// at: x y z, degrees around x y z, scale
void nds_space_model(u32 model, u32 texture, const float *at, u32 at_len, u32 rgb15, u32 alpha) {
    open_space();
    if (model >= nds_model_count || at_len < 7 || alpha == 0) return;
    const NdsModel *m = &nds_models[model];
    bool textured = texture < nds_texture_count;
    s32 tw = textured ? nds_textures[texture].w : 0, th = textured ? nds_textures[texture].h : 0;
    glPushMatrix();
    glTranslatef(at[0], at[1], at[2]);
    glRotateYi((int)(at[4] * (32768.0f / 360)));
    glRotateXi((int)(at[3] * (32768.0f / 360)));
    glRotateZi((int)(at[5] * (32768.0f / 360)));
    s32 scale = mulf32(floattof32(at[6]), m->scale);
    glScalef32(scale, scale, scale);
    glPolyFmt(polygon_format(alpha) | (lights & 15));
    glMaterialf(GL_DIFFUSE, rgb15);
    glMaterialf(GL_AMBIENT, rgb15 >> 2 & RGB15(7, 7, 7));
    glMaterialf(GL_SPECULAR, 0);
    glMaterialf(GL_EMISSION, rgb15 >> 2 & RGB15(7, 7, 7));
    use_texture(textured ? texture : 0xFFFF);
    glBegin(GL_TRIANGLES);
    for (u32 i = 0; i < m->count; i++) {
        const NdsVertex *v = &m->vertices[i];
        if (textured) glTexCoord2t16((v->u * tw) >> 8, (v->v * th) >> 8); // 4.12 of the picture to 12.4 pixels
        GFX_NORMAL = v->normal;
        glVertex3v16(v->x, v->y, v->z);
    }
    glEnd();
    glPopMatrix(1);
}

// Loose triangles in world space, three numbers a corner, one plain color.
void nds_space_triangles(const float *points, u32 count, u32 rgb15, u32 alpha) {
    open_space();
    glPolyFmt((polygon_format(alpha) & ~POLY_CULL_BACK) | POLY_CULL_NONE);
    use_texture(0xFFFF);
    glColor(rgb15);
    glPushMatrix();
    glScalef32(inttof32(16), inttof32(16), inttof32(16)); // corners reach 128 units
    glBegin(GL_TRIANGLES);
    for (u32 i = 0; i + 9 <= count; i += 9)
        for (u32 c = 0; c < 9; c += 3)
            glVertex3v16(floattov16(points[i + c] / 16), floattov16(points[i + c + 1] / 16), floattov16(points[i + c + 2] / 16));
    glEnd();
    glPopMatrix(1);
}
