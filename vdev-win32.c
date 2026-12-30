#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <windows.h>
#include <d3d9.h>
#include <dxva2api.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <unistd.h>
#include <pthread.h>
#include "idev.h"
#include "vdev.h"
#include "utils.h"


typedef struct {
    #define MOD_THREAD_FLAG_STOP      (1 << 0)
    #define MOD_THREAD_FLAG_PAUSE_REQ (1 << 1)
    #define MOD_THREAD_FLAG_PAUSE_OK  (1 << 2)
    uint32_t    flags;
    void     *hthread;
    void*      (*proc)(void *arg);
    void         *arg;
} MOD_THREAD;

static int module_thread_get_state(MOD_THREAD *mt)
{
    if (!mt->hthread) return 0;
    else if ((mt->flags & (MOD_THREAD_FLAG_PAUSE_REQ|MOD_THREAD_FLAG_PAUSE_OK)) == (MOD_THREAD_FLAG_PAUSE_REQ|MOD_THREAD_FLAG_PAUSE_OK)) return 2;
    else return 1;
}

static void module_thread_set_state(MOD_THREAD *mt, int state)
{
    switch (state) {
    case 0: // stop
        if (mt->hthread) {
            mt->flags |= MOD_THREAD_FLAG_STOP;
            pthread_join((pthread_t)mt->hthread, NULL);
            mt->hthread = NULL;
        }
        break;
    case 1: // start
        mt->flags &= ~(MOD_THREAD_FLAG_STOP|MOD_THREAD_FLAG_PAUSE_REQ|MOD_THREAD_FLAG_PAUSE_OK);
        if (!mt->hthread) pthread_create((pthread_t*)&mt->hthread, NULL, mt->proc, mt->arg);
        break;
    case 2: // pause async
    case 3: // pause sync
        mt->flags = (mt->flags & ~MOD_THREAD_FLAG_PAUSE_OK) | MOD_THREAD_FLAG_PAUSE_REQ;
        if (state == 3) { while (mt->hthread && !(mt->flags & MOD_THREAD_FLAG_PAUSE_OK)) usleep(100 * 1000); }
        break;
    case 4: // restart
        module_thread_set_state(mt, 0);
        module_thread_set_state(mt, 1);
        break;
    }
}

static void module_thread_dump(MOD_THREAD *mt, char *str, int len)
{
    snprintf(str, len, "state: %d, flags: 0x%X, hthread: %p, proc: %p, arg: %p", module_thread_get_state(mt), mt->flags, mt->hthread, mt->proc, mt->arg);
}

typedef LPDIRECT3D9 (WINAPI *PFNDirect3DCreate9)(UINT);
typedef HRESULT (WINAPI *PFNDXVA2CreateDirect3DDeviceManager9)(UINT *pResetToken, IDirect3DDeviceManager9 **ppDeviceManager);

enum {
    SURFACE_PIXFMT_NONE    =-1,
    SURFACE_PIXFMT_ARGB    = 0,
    SURFACE_PIXFMT_YUYV    = 1,
    SURFACE_PIXFMT_UYVY    = 2,
    SURFACE_PIXFMT_NV12    = 3,
    SURFACE_PIXFMT_NV21    = 4,
    SURFACE_PIXFMT_YUV420P = 5,
};

typedef struct {
    int pixfmt; // see above enum (requested)
    int pixfmt_cur; // actual pixel format of created surface/texture (negotiated/fallback), see above enum
    int pixfmt_built; // pixfmt used when current surface/texture was created
    int rotate_built; // whether rotate was non-zero when surface/texture was created (YUV fallback to ARGB on rotate)
    int parent; // parent surface id, -1 means root surface
    float w, h; // w, h: 0.0 ~ 1.0, pw = parent.pw * w, ph = parent.ph * h
                // w, h, (0, 0) means surface disabled
                // w <= 20 && h <= 20, means keep w / h ratio and fill parent surface
                // w > 20 && h > 20, means surface width and height in pixel
    float x, y; // x, y: 0.0 ~ 1.0, means surface position in parent surface from left top
                //       dx = parent.dx + parent.dw * x, dy = parent.dy + parent.dh * y
                // x, y: -1.0 ~ -0.0, means surface position in parent surface from right bottom
                //       dx = parent.dx + parent.dw * (1.0 + x), dy = parent.dy + parent.dh * (1.0 + y)
                // x, y: > 1.0, mean surface position in parent surface in pixel
                // x, y: -65536, means h/v center in parent surface
    int   letterbox; // if w > 20 && h > 20, 1: letterbox, 0: stretch
    int   rotate;    // rotate angle, 0 - 360
    int   blend;     // 1: alpha blend this surface when compositing (non-zero surfaces default blend on legacy last surface)
    int   pw, ph;    // surface width & height in pixel
    int   dx, dy, dw, dh; // surface bitblt to parent dest rect in pixel
    LPDIRECT3DSURFACE9 surface; // direct3d offscreen surface in system memory
    LPDIRECT3DTEXTURE9 texture; // direct3d texture
    LPDIRECT3DTEXTURE9 prev_texture; // last valid texture kept across surface resize until redrawn
    int                 tex_valid;   // 1: texture contains current surface content
    LPDIRECT3DVERTEXBUFFER9 vb; // direct3d vertex buffer
    BMP                 bitmap; // bitmap for surface

    // external D3D9 surface path (zero-copy, e.g. DXVA2 decoder surface -> ext_rt GPU convert)
    LPDIRECT3DSURFACE9  ext_rt;  // RGB render target (ext_vw x ext_vh full video frame), D3DPOOL_DEFAULT
    LPDIRECT3DTEXTURE9  ext_tex; // render target texture owning ext_rt（rotate != 0 时按纹理旋转采样）
    LPDIRECT3DVERTEXBUFFER9 ext_vb; // rotated external texture quad with cropped UVs
    int                 ext_valid;  // 1: ext_rt holds latest posted external frame
    int                 ext_vw, ext_vh; // full video frame width/height in ext_rt
    int                 ext_src_x, ext_src_y, ext_src_w, ext_src_h; // crop rect in video pixels (applied at draw time)
    int                 ext_stretch; // 1: stretch to fill surface, 0: aspect-fit (letterbox)
    int                 dirty;       // 1: surface content changed since last texture upload
} SURFACE;

typedef struct {
    float    x, y, z;
    float    rhw;
    float    tu, tv;
} CUSTOMVERTEX;
#define D3DFVF_CUSTOMVERTEX (D3DFVF_XYZRHW|D3DFVF_TEX1)

typedef struct {
    HWND hwnd;
    int  window_width, window_height;
    char title[64];

    #define FLAG_FULLSCREEN (1 << 0)
    #define FLAG_INITED     (1 << 1)
    #define FLAG_CLOSED     (1 << 2)
    #define FLAG_NOSHOW     (1 << 3)
    #define FLAG_RESIZE     (1 << 4)
    #define FLAG_WMSIZE     (1 << 5)
    #define FLAG_REINITSURF (1 << 6)
    #define FLAG_DEVLOST    (1 << 7)
    #define FLAG_NOTITLE    (1 << 8)
    uint32_t flags;
    pthread_mutex_t lock;

    int pixfmt_probe[8]; // cache: 0 unknown, 1 supported, -1 unsupported (index: SURFACE_PIXFMT_*)

    LONG_PTR saved_style;
    RECT  saved_rect;
    int   saved_valid;
    int   saved_ww, saved_wh;
    DWORD thread_id; // vdev window thread id (avoid self-join in vdev_set close from UI thread)
    int   cursor_hidden; // 1 = cursor hidden over window (remote control mode)

    MOD_THREAD    mthread;
    PFN_VDEV_CB callback;
    void         *cbctx;
    IDEV         *idev;

    HMODULE               hDll;
    PFNDirect3DCreate9    pfnDirect3DCreate9;
    LPDIRECT3D9           pD3D9;
    LPDIRECT3DDEVICE9     pD3DDev;
    LPDIRECT3DSURFACE9    bkbuf;
    D3DPRESENT_PARAMETERS d3dpp;

    // dxva2 device manager on vdev's D3D9 device (shared with fanplayer/ffmpeg for zero-copy)
    HMODULE               hDxva2Dll;
    PFNDXVA2CreateDirect3DDeviceManager9 pfnDXVA2CreateDevMgr;
    IDirect3DDeviceManager9 *pDevMgr;
    UINT                  devmgr_token;
    int                   ext_err_logged;

    int surface_count;
    SURFACE surfaces[0];
} VDEV;

#define VDEV_WND_CLASS TEXT("VDevWndClass")
#define VDEV_WND_NAME  TEXT("VDevWindow"  )
#define WM_VDEV_FULLSCREEN (WM_APP + 1)
#define WM_VDEV_CURSOR_HIDE (WM_APP + 2)

// 探测 D3DFMT_YUY2 / D3DFMT_UYVY 是否可用：systemmem surface -> default texture 上传，
// 且 StretchRect(YUV 纹理表面 -> A8R8G8B8 render target) 的 GPU YUV->RGB 转换可用。
// 不可用时调用方回退到 ARGB，上层通过 pixfmt 查询获知实际格式。
static int vdev_probe_yuv_pixfmt(VDEV *vdev, int pixfmt)
{
    if (!vdev || !vdev->pD3DDev || !vdev->pD3D9) return 0;
    if (pixfmt != SURFACE_PIXFMT_YUYV && pixfmt != SURFACE_PIXFMT_UYVY) return 0;
    if (vdev->pixfmt_probe[pixfmt] == 0) {
        D3DFORMAT fmt = pixfmt == SURFACE_PIXFMT_YUYV ? D3DFMT_YUY2 : D3DFMT_UYVY;
        int ok = 0;
        // 不用 IDirect3D9_CheckDeviceFormat 作门控：部分驱动的 D3D9 对 YUY2/UYVY 纹理返回
        // D3DERR_NOTAVAILABLE，但实际创建/UpdateSurface/StretchRect 转换均可用；
        // 以整条链路（systemmem surface -> 纹理 -> StretchRect 到 A8R8G8B8 RT）实际成功为准。
        LPDIRECT3DSURFACE9 s = NULL, l = NULL, rts = NULL;
        LPDIRECT3DTEXTURE9 t = NULL, rt = NULL;
        if (SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(vdev->pD3DDev, 16, 16, fmt, D3DPOOL_SYSTEMMEM, &s, NULL)) &&
            SUCCEEDED(IDirect3DDevice9_CreateTexture(vdev->pD3DDev, 16, 16, 1, 0, fmt, D3DPOOL_DEFAULT, &t, NULL)) &&
            SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(t, 0, &l)) &&
            SUCCEEDED(IDirect3DDevice9_UpdateSurface(vdev->pD3DDev, s, NULL, l, NULL)) &&
            SUCCEEDED(IDirect3DDevice9_CreateTexture(vdev->pD3DDev, 16, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &rt, NULL)) &&
            SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(rt, 0, &rts)) &&
            SUCCEEDED(IDirect3DDevice9_StretchRect(vdev->pD3DDev, l, NULL, rts, NULL, D3DTEXF_POINT)))
            ok = 1;
        if (rts) IDirect3DSurface9_Release(rts);
        if (rt)  IDirect3DTexture9_Release(rt);
        if (l)   IDirect3DSurface9_Release(l);
        if (t)   IDirect3DTexture9_Release(t);
        if (s)   IDirect3DSurface9_Release(s);
        vdev->pixfmt_probe[pixfmt] = ok ? 1 : -1;
        printf("<6> vdev pixfmt probe: %s %s\n", fmt == D3DFMT_YUY2 ? "D3DFMT_YUY2" : "D3DFMT_UYVY", ok ? "supported" : "unsupported");
    }
    return vdev->pixfmt_probe[pixfmt] > 0;
}

static int init_free_for_d3d(VDEV *vdev, int init) // init: 1: init, 0: free, -1: reset
{
    if (init == 1) {
        if (!vdev->pD3D9) vdev->pD3D9 = vdev->pfnDirect3DCreate9(D3D_SDK_VERSION);
        if (!vdev->pD3D9) return -1;
        vdev->d3dpp.BackBufferWidth        = GetSystemMetrics(SM_CXSCREEN);
        vdev->d3dpp.BackBufferHeight       = GetSystemMetrics(SM_CYSCREEN);
        vdev->d3dpp.BackBufferFormat       = D3DFMT_A8R8G8B8;
        vdev->d3dpp.BackBufferCount        = 1;
        vdev->d3dpp.MultiSampleType        = D3DMULTISAMPLE_NONE;
        vdev->d3dpp.MultiSampleQuality     = 0;
        vdev->d3dpp.SwapEffect             = D3DSWAPEFFECT_DISCARD;
        vdev->d3dpp.hDeviceWindow          = vdev->hwnd;
        vdev->d3dpp.Windowed               = !(vdev->flags & FLAG_FULLSCREEN);
        vdev->d3dpp.EnableAutoDepthStencil = FALSE;
        IDirect3D9_CreateDevice(vdev->pD3D9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, vdev->hwnd,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED | D3DCREATE_FPU_PRESERVE,
            &vdev->d3dpp, &vdev->pD3DDev);
        if (!vdev->pD3DDev) return -1;
        IDirect3DDevice9_GetBackBuffer(vdev->pD3DDev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &vdev->bkbuf);
        if (!vdev->bkbuf  ) return -1;
        vdev->flags |= FLAG_INITED|FLAG_REINITSURF;
    } else if (init == 0 || init == -1) {
        for (int i = 0; i < vdev->surface_count; i++) {
            SURFACE *s = &vdev->surfaces[i];
            if (s->surface) { IDirect3DSurface9_Release(s->surface); s->surface = NULL; }
            if (s->texture) { IDirect3DTexture9_Release(s->texture); s->texture = NULL; }
            if (s->prev_texture) { IDirect3DTexture9_Release(s->prev_texture); s->prev_texture = NULL; }
            if (s->vb     ) { IDirect3DVertexBuffer9_Release(s->vb); s->vb      = NULL; }
            if (s->ext_rt ) { IDirect3DSurface9_Release(s->ext_rt); s->ext_rt   = NULL; }
            if (s->ext_tex) { IDirect3DTexture9_Release(s->ext_tex); s->ext_tex = NULL; }
            if (s->ext_vb ) { IDirect3DVertexBuffer9_Release(s->ext_vb); s->ext_vb = NULL; }
            s->ext_valid = 0;
            s->tex_valid = 0;
            s->dirty     = 0;
        }
        if (vdev->bkbuf) { IDirect3DSurface9_Release(vdev->bkbuf); vdev->bkbuf = NULL; }

        if (init == 0) {
            if (vdev->pDevMgr) { IDirect3DDeviceManager9_Release(vdev->pDevMgr); vdev->pDevMgr = NULL; }
            if (vdev->hDxva2Dll) { FreeLibrary(vdev->hDxva2Dll); vdev->hDxva2Dll = NULL; vdev->pfnDXVA2CreateDevMgr = NULL; }
            if (vdev->pD3DDev) { IDirect3DDevice9_Release(vdev->pD3DDev); vdev->pD3DDev = NULL; }
            if (vdev->pD3D9  ) { IDirect3D9_Release      (vdev->pD3D9  ); vdev->pD3D9   = NULL; }
            vdev->flags &= ~(FLAG_INITED|FLAG_REINITSURF);
            vdev->flags |=  FLAG_CLOSED;
        } else {
            // reset device
            vdev->d3dpp.BackBufferWidth  = GetSystemMetrics(SM_CXSCREEN);
            vdev->d3dpp.BackBufferHeight = GetSystemMetrics(SM_CYSCREEN);
            vdev->d3dpp.Windowed         = !(vdev->flags & FLAG_FULLSCREEN);
            HRESULT hr = IDirect3DDevice9_Reset(vdev->pD3DDev, &vdev->d3dpp);
            if (FAILED(hr)) return -1;
            if (!vdev->bkbuf) IDirect3DDevice9_GetBackBuffer(vdev->pD3DDev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &vdev->bkbuf);
            if (!vdev->bkbuf) return -1;
            if (vdev->pDevMgr) IDirect3DDeviceManager9_ResetDevice(vdev->pDevMgr, vdev->pD3DDev, vdev->devmgr_token);
            vdev->flags |= FLAG_REINITSURF;
        }
    }
    return 0;
}

static void setup_vertex_buffer(LPDIRECT3DVERTEXBUFFER9 vb, int dstx, int dsty, int dstw, int dsth, int srcw, int srch, int angle,
                                float u0, float v0, float u1, float v1)
{
    CUSTOMVERTEX *pv = NULL;
    if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, 0, 4 * sizeof(CUSTOMVERTEX), (void**)&pv, 0))) {
        pv[0].rhw = pv[1].rhw = pv[2].rhw = pv[3].rhw = 1.0f;
        pv[0].z   = pv[1].z   = pv[2].z   = pv[3].z   = 0.0f;
        pv[0].tu  = u0; pv[0].tv  = v0;
        pv[1].tu  = u1; pv[1].tv  = v0;
        pv[2].tu  = u1; pv[2].tv  = v1;
        pv[3].tu  = u0; pv[3].tv  = v1;
        if (angle) {
            float radian   = (float)(angle % 360) * M_PI / 180.0f;
            float cos_a    = cosf(radian);
            float sin_a    = sinf(radian);
            float abs_cos  = fabsf(cos_a);
            float abs_sin  = fabsf(sin_a);
            // bounding box of a w*h rect rotated by angle: bw = w*|cos|+h*|sin|, bh = w*|sin|+h*|cos|
            float bound_w  = dstw * abs_cos + dsth * abs_sin;
            float bound_h  = dstw * abs_sin + dsth * abs_cos;
            float scale    = fminf((float)dstw / bound_w, (float)dsth / bound_h); // shrink to fit target area
            float half_w   = dstw / 2.0f * scale;
            float half_h   = dsth / 2.0f * scale;
            float cx       = dstx + dstw / 2.0f;
            float cy       = dsty + dsth / 2.0f;
            // four corners relative to center (shrinked)
            float pts[4][2] = {
                { -half_w, -half_h },
                {  half_w, -half_h },
                {  half_w,  half_h },
                { -half_w,  half_h },
            };
            for (int i = 0; i < 4; i++) {
                pv[i].x = cos_a * pts[i][0] - sin_a * pts[i][1] + cx;
                pv[i].y = sin_a * pts[i][0] + cos_a * pts[i][1] + cy;
            }
        } else {
            #define OFFSET_XY -0.5f
            pv[0].x = OFFSET_XY + dstx;            pv[0].y = OFFSET_XY + dsty;
            pv[1].x = OFFSET_XY + dstx + dstw - 1; pv[1].y = OFFSET_XY + dsty;
            pv[2].x = OFFSET_XY + dstx + dstw - 1; pv[2].y = OFFSET_XY + dsty + dsth - 1;
            pv[3].x = OFFSET_XY + dstx;            pv[3].y = OFFSET_XY + dsty + dsth - 1;
        }
        IDirect3DVertexBuffer9_Unlock(vb);
    } else {
        printf("<4> setup_vertex_buffer: lock failed !\n");
    }
}

static void vdev_reinit_surfaces(VDEV *vdev)
{
    if (vdev->flags & FLAG_DEVLOST) {
        if (0 != init_free_for_d3d(vdev, -1)) { printf("<4> reset d3d failed !\n"); return; }
        vdev->flags &= ~FLAG_DEVLOST;
    }
    if (vdev->flags & FLAG_REINITSURF) {
        printf("<6> vdev_reinit_surfaces: %d\n", vdev->surface_count);
        for (int i = 0; i < vdev->surface_count; i++) {
            SURFACE *s = &vdev->surfaces[i];
            int parent_root = s->parent < 0 || s->parent >= vdev->surface_count;
            int parent_pw   = !parent_root ? vdev->surfaces[s->parent].pw : vdev->window_width;
            int parent_ph   = !parent_root ? vdev->surfaces[s->parent].ph : vdev->window_height;
            int parent_dx   = !parent_root ? vdev->surfaces[s->parent].dx : 0;
            int parent_dy   = !parent_root ? vdev->surfaces[s->parent].dy : 0;
            int parent_dw   = !parent_root ? vdev->surfaces[s->parent].dw : parent_pw;
            int parent_dh   = !parent_root ? vdev->surfaces[s->parent].dh : parent_ph;
            int surface_pw, surface_ph;
            if ((s->w > 20 && s->h > 20) || (s->w > 1.0 && s->w <= 20 && s->h > 1.0 && s->h <= 20)) {
                if (s->w > 20 && s->h > 20) {
                    surface_pw = s->w;
                    surface_ph = s->h;
                } else {
                    if (s->w * parent_ph > s->h * parent_pw) {
                        surface_pw = parent_pw;
                        surface_ph = surface_pw * s->h / s->w;
                    } else {
                        surface_ph = parent_ph;
                        surface_pw = surface_ph * s->w / s->h;
                    }
                }
                if (s->letterbox) {
                    if (surface_pw * parent_ph > surface_ph * parent_pw) {
                        s->dw = parent_dw;
                        s->dh = s->dw * surface_ph / surface_pw;
                    } else {
                        s->dh = parent_dh;
                        s->dw = s->dh * surface_pw / surface_ph;
                    }
                } else {
                    s->dw = parent_dw;
                    s->dh = parent_dh;
                }
            } else {
                surface_pw = (s->w >= 0 && s->w <= 1.0) ? parent_pw * s->w : s->w;
                surface_ph = (s->h >= 0 && s->h <= 1.0) ? parent_ph * s->h : s->h;
                s->dw      = (s->w >= 0 && s->w <= 1.0) ? parent_dw * s->w : s->w;
                s->dh      = (s->h >= 0 && s->h <= 1.0) ? parent_dh * s->h : s->h;
            }

            if (surface_pw <= 0 || surface_ph <= 0) {
                s->pw = s->ph = 0;
                s->dw = s->dh = 0;
                s->dx = s->dy = 0;
                if (s->surface) { IDirect3DSurface9_Release(s->surface); s->surface = NULL; }
                if (s->texture) { IDirect3DTexture9_Release(s->texture); s->texture = NULL; }
                if (s->prev_texture) { IDirect3DTexture9_Release(s->prev_texture); s->prev_texture = NULL; }
                if (s->vb     ) { IDirect3DVertexBuffer9_Release(s->vb); s->vb = NULL; }
                if (s->ext_rt ) { IDirect3DSurface9_Release(s->ext_rt); s->ext_rt = NULL; }
                if (s->ext_tex) { IDirect3DTexture9_Release(s->ext_tex); s->ext_tex = NULL; }
                if (s->ext_vb ) { IDirect3DVertexBuffer9_Release(s->ext_vb); s->ext_vb = NULL; }
                s->ext_valid = 0;
                s->tex_valid = 0;
                s->dirty     = 0;
                continue;
            }
            // 与 vdev-lnxipc.c 及 SURFACE 注释公式一致：0~1 按父显示矩形比例，负值从父右/下边定位
            if (s->x == -65536) s->dx = parent_dx + (parent_dw - s->dw) / 2;
            else if (s->x >=  0.0 && s->x <= 1.0) s->dx = parent_dx + (int)(parent_dw * s->x);
            else if (s->x >= -1.0 && s->x <  0.0) s->dx = parent_dx + parent_dw + (int)(parent_dw * s->x) - s->dw;
            else s->dx = parent_dx + (int)s->x;
            if (s->y == -65536) s->dy = parent_dy + (parent_dh - s->dh) / 2;
            else if (s->y >=  0.0 && s->y <= 1.0) s->dy = parent_dy + (int)(parent_dh * s->y);
            else if (s->y >= -1.0 && s->y <  0.0) s->dy = parent_dy + parent_dh + (int)(parent_dh * s->y) - s->dh;
            else s->dy = parent_dy + (int)s->y;

            if (!s->surface || surface_pw != s->pw || surface_ph != s->ph || s->pixfmt_built != s->pixfmt
                || s->rotate_built != (s->rotate % 360 ? 1 : 0)) {
                s->pw = surface_pw;
                s->ph = surface_ph;
                s->pixfmt_built = s->pixfmt;
                s->rotate_built = s->rotate % 360 ? 1 : 0;

                if (s->surface) { IDirect3DSurface9_Release(s->surface); s->surface = NULL; }
                // create new direct3d offscreen surface
                // 保留上一帧的有效纹理（prev_texture），在新 surface 被填充前继续用它拉伸显示，
                // 避免窗口 resize 时在 REDRAW/新帧到来之前呈现空 surface（黑屏闪烁）。
                if (s->tex_valid && s->texture) {
                    if (s->prev_texture) { IDirect3DTexture9_Release(s->prev_texture); s->prev_texture = NULL; }
                    s->prev_texture = s->texture;
                    s->texture      = NULL;
                } else if (s->texture) {
                    IDirect3DTexture9_Release(s->texture);
                    s->texture = NULL;
                }
                s->tex_valid = 0;
                // 协商实际像素格式：YUYV/UYVY 由 sws 输出 2B/px 打包 4:2:2，D3D9 采样纹理时硬件做 YUV->RGB，
                // 省掉软件 YUV->ARGB 转换与一半上传量；探测不支持或创建失败时回退 ARGB，
                // 上层通过 vdev_get("i_surface_pixfmt<idx>") 读取实际格式并在回调里告知渲染端。
                int pixfmt = s->pixfmt;
                if (pixfmt == SURFACE_PIXFMT_YUYV || pixfmt == SURFACE_PIXFMT_UYVY) {
                    if (s->rotate % 360) {
                        // YUYV 走 StretchRect 直画后缓冲，不支持旋转；旋转时回退 ARGB 走纹理旋转路径
                        printf("<6> vdev surface rotate=%d, pixfmt %d fallback to argb\n", s->rotate, pixfmt);
                        pixfmt = SURFACE_PIXFMT_ARGB;
                    } else if (!vdev_probe_yuv_pixfmt(vdev, pixfmt)) {
                        int alt = (pixfmt == SURFACE_PIXFMT_YUYV) ? SURFACE_PIXFMT_UYVY : SURFACE_PIXFMT_YUYV;
                        if (vdev_probe_yuv_pixfmt(vdev, alt)) {
                            printf("<6> vdev surface pixfmt %d unsupported, fallback to %d\n", pixfmt, alt);
                            pixfmt = alt;
                        } else {
                            printf("<6> vdev surface pixfmt %d unsupported, fallback to argb\n", pixfmt);
                            pixfmt = SURFACE_PIXFMT_ARGB;
                        }
                    }
                }
                s->pixfmt_cur = pixfmt;
                D3DFORMAT fmt = D3DFMT_A8R8G8B8; // default argb
                switch (pixfmt) {
                case SURFACE_PIXFMT_ARGB   : fmt = D3DFMT_A8R8G8B8; break;
                case SURFACE_PIXFMT_YUYV   : fmt = D3DFMT_YUY2;     break;
                case SURFACE_PIXFMT_UYVY   : fmt = D3DFMT_UYVY;     break;
                case SURFACE_PIXFMT_NV12   :
                case SURFACE_PIXFMT_NV21   : fmt = D3DFMT_L16;      break; // nv12/nv21: use L16 as container
                case SURFACE_PIXFMT_YUV420P: fmt = D3DFMT_L8;       break;
                }
                if (pixfmt >= 0 && s->pw > 0 && s->ph > 0 && vdev->pD3DDev) {
                    IDirect3DDevice9_CreateOffscreenPlainSurface(vdev->pD3DDev, s->pw, s->ph, fmt, D3DPOOL_SYSTEMMEM, &s->surface, NULL);
                    if (!s->surface) printf("<4> vdev_reinit_surfaces, create surface failed: %d, %d\n", s->pw, s->ph);
                    IDirect3DDevice9_CreateTexture(vdev->pD3DDev, s->pw, s->ph, 1, 0, fmt, D3DPOOL_DEFAULT, &s->texture, NULL);
                    if (!s->texture) printf("<4> vdev_reinit_surfaces, create texture failed: %d, %d\n", s->pw, s->ph);
                    if (pixfmt != SURFACE_PIXFMT_ARGB && (!s->surface || !s->texture)) {
                        // 例如奇数宽高等不满足打包 YUV 纹理尺寸要求：回退 ARGB 重建
                        if (s->surface) { IDirect3DSurface9_Release(s->surface); s->surface = NULL; }
                        if (s->texture) { IDirect3DTexture9_Release(s->texture); s->texture = NULL; }
                        s->pixfmt_cur = SURFACE_PIXFMT_ARGB;
                        fmt = D3DFMT_A8R8G8B8;
                        printf("<5> vdev surface %dx%d pixfmt %d create failed, fallback argb\n", s->pw, s->ph, pixfmt);
                        IDirect3DDevice9_CreateOffscreenPlainSurface(vdev->pD3DDev, s->pw, s->ph, fmt, D3DPOOL_SYSTEMMEM, &s->surface, NULL);
                        IDirect3DDevice9_CreateTexture(vdev->pD3DDev, s->pw, s->ph, 1, 0, fmt, D3DPOOL_DEFAULT, &s->texture, NULL);
                    }
                    if (!s->vb) IDirect3DDevice9_CreateVertexBuffer(vdev->pD3DDev, sizeof(CUSTOMVERTEX) * 4, 0, D3DFVF_CUSTOMVERTEX, D3DPOOL_DEFAULT, &s->vb, NULL);
                    if (!s->vb) printf("<4> vdev_reinit_surfaces, create vb failed !\n");
                } else {
                    printf("<4> vdev_reinit_surfaces, invaid surface size: %d, %d, vdev->pD3DDev: %p\n", s->pw, s->ph, vdev->pD3DDev);
                }
                // 新 surface 重建后内容为空：不能立即标脏上传（会变成黑帧），
                // 等 vdev_unlock 写入新内容后再置 dirty。
                s->dirty = 0;
            }
            if (s->vb) setup_vertex_buffer(s->vb, s->dx, s->dy, s->dw, s->dh, s->pw, s->ph, s->rotate, 0.0f, 0.0f, 1.0f, 1.0f);
        }
        vdev->flags &= ~FLAG_REINITSURF;
    }
}

static LRESULT CALLBACK VDEV_WNDPROC(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
#ifdef _WIN64
    VDEV *vdev = (VDEV*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
#else
    VDEV *vdev = (VDEV*)GetWindowLong(hwnd, GWL_USERDATA);
#endif
    IDEV *idev = vdev ? vdev->idev : NULL;
    int   press, ret = -1;
    switch (uMsg) {
    case WM_KEYUP: case WM_KEYDOWN: case WM_SYSKEYUP: case WM_SYSKEYDOWN:
        if (!idev) break;
        press = (uMsg == WM_KEYDOWN || uMsg == WM_SYSKEYDOWN);
        ret = idev->callback(idev->cbctx, IDEV_CALLBACK_KEY_EVENT, (void*)press, wParam);
        if (ret != 0 && uMsg == WM_KEYDOWN && wParam == VK_ESCAPE) PostQuitMessage(0);
        idev_enqueue_key(idev, (wParam & 0xFF) | (press << 8));
        return 0;
    case WM_MOUSEMOVE:
        if (!idev) break;
        idev->last_mouse_x = idev->curr_mouse_x;
        idev->last_mouse_y = idev->curr_mouse_y;
        {
            int mx = (int32_t)((lParam >> 0) & 0xFFFF);
            int my = (int32_t)((lParam >>16) & 0xFFFF);
            /* 窗口 resize 后 surface 可能 letterbox 居中/缩放，需要将客户区坐标映射回 surface 像素坐标 */
            SURFACE *s = &vdev->surfaces[0];
            if (s->dw > 0 && s->dh > 0 && s->pw > 0 && s->ph > 0) {
                mx = (mx - s->dx) * s->pw / s->dw;
                my = (my - s->dy) * s->ph / s->dh;
            }
            idev->curr_mouse_x = mx;
            idev->curr_mouse_y = my;
        }
        idev->callback(idev->cbctx, IDEV_CALLBACK_MOUSE_MOVE, idev, sizeof(IDEV));
        return 0;
    case WM_MOUSEWHEEL:
        if (!idev) break;
        idev->callback(idev->cbctx, IDEV_CALLBACK_MOUSE_WHEEL, idev, (int)(short)HIWORD(wParam));
        return 0;
    case WM_LBUTTONUP:
        if (!idev) break;
        idev->last_mouse_btns  = idev->curr_mouse_btns;
        idev->curr_mouse_btns &= ~(1 << 0);
        idev->callback(idev->cbctx, IDEV_CALLBACK_MOUSE_LBTNUP, idev, sizeof(IDEV));
        return 0;
    case WM_LBUTTONDOWN:
        if (!idev) break;
        idev->last_mouse_btns  = idev->curr_mouse_btns;
        idev->curr_mouse_btns |=  (1 << 0);
        idev->callback(idev->cbctx, IDEV_CALLBACK_MOUSE_LBTNDOWN, idev, sizeof(IDEV));
        return 0;
    case WM_MBUTTONUP:
        if (!idev) break;
        idev->last_mouse_btns  = idev->curr_mouse_btns;
        idev->curr_mouse_btns &= ~(1 << 1);
        idev->callback(idev->cbctx, IDEV_CALLBACK_MOUSE_MBTNUP, idev, sizeof(IDEV));
        return 0;
    case WM_MBUTTONDOWN:
        if (!idev) break;
        idev->last_mouse_btns  = idev->curr_mouse_btns;
        idev->curr_mouse_btns |=  (1 << 1);
        idev->callback(idev->cbctx, IDEV_CALLBACK_MOUSE_MBTNDOWN, idev, sizeof(IDEV));
        return 0;
    case WM_RBUTTONUP:
        if (!idev) break;
        idev->last_mouse_btns  = idev->curr_mouse_btns;
        idev->curr_mouse_btns &= ~(1 << 2);
        idev->callback(idev->cbctx, IDEV_CALLBACK_MOUSE_RBTNUP, idev, sizeof(IDEV));
        return 0;
    case WM_RBUTTONDOWN:
        if (!idev) break;
        idev->last_mouse_btns  = idev->curr_mouse_btns;
        idev->curr_mouse_btns |=  (1 << 2);
        idev->callback(idev->cbctx, IDEV_CALLBACK_MOUSE_RBTNDOWN, idev, sizeof(IDEV));
        return 0;
    case WM_GETMINMAXINFO: {
        // 无边框(WS_POPUP)窗口最大化默认会盖住任务栏；限制到当前显示器工作区。
        MINMAXINFO *mmi = (MINMAXINFO*)lParam;
        if (!mmi) break;
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi = { .cbSize = sizeof(mi) };
        if (mon && GetMonitorInfo(mon, &mi)) {
            RECT wa = mi.rcWork, mr = mi.rcMonitor;
            mmi->ptMaxSize.x      = wa.right - wa.left;
            mmi->ptMaxSize.y      = wa.bottom - wa.top;
            mmi->ptMaxPosition.x  = wa.left - mr.left;
            mmi->ptMaxPosition.y  = wa.top - mr.top;
            mmi->ptMaxTrackSize.x = wa.right - wa.left;
            mmi->ptMaxTrackSize.y = wa.bottom - wa.top;
        }
        return 0;
    }
    case WM_NCCALCSIZE:
        // borderless window (notitle / fullscreen): client area covers the whole window,
        // removing the native white resize border above the overlay
        if (wParam) {
            LONG_PTR st = GetWindowLongPtr(hwnd, GWL_STYLE);
            if ((st & WS_POPUP) && !(st & WS_CAPTION)) return 0;
        }
        break;
    case WM_NCHITTEST: {
        // borderless resizable window: custom hit-test for edges/corners (invisible border)
        LONG_PTR st = GetWindowLongPtr(hwnd, GWL_STYLE);
        if ((st & WS_POPUP) && (st & WS_THICKFRAME) && !(st & WS_CAPTION)) {
            int px = (int)(short)LOWORD(lParam);
            int py = (int)(short)HIWORD(lParam);
            RECT r;
            GetWindowRect(hwnd, &r);
            int bx = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
            int by = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
            if (bx < 4) bx = 4;
            if (by < 4) by = 4;
            int left   = px < r.left + bx;
            int right  = px >= r.right - bx;
            int top    = py < r.top + by;
            int bottom = py >= r.bottom - by;
            if (top && left)     return HTTOPLEFT;
            if (top && right)    return HTTOPRIGHT;
            if (bottom && left)  return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left)            return HTLEFT;
            if (right)           return HTRIGHT;
            if (top)             return HTTOP;
            if (bottom)          return HTBOTTOM;
            return HTCLIENT;
        }
        break;
    }
    case WM_ERASEBKGND:
        // D3D presents the whole client area; never let GDI erase to the black class brush
        // (that caused black flashes while resizing / repainting)
        return 1;
    case WM_SIZE:
        if (lParam == 0 || !vdev) break;
        pthread_mutex_lock(&vdev->lock);
        vdev->window_width  = LOWORD(lParam);
        vdev->window_height = HIWORD(lParam);
        vdev->flags |= FLAG_REINITSURF;
        pthread_mutex_unlock(&vdev->lock);
        // Do NOT recreate surfaces here on the window thread: the previous video surface
        // would be wiped while another thread is about to present it (black flash).
        // Surfaces are recreated lazily by the next vdev_lock/vdev_render under the
        // app's render/ui serialization.
        if (vdev->flags & FLAG_INITED)
            if (0 != vdev->callback(vdev->cbctx, VDEV_CALLBACK_VDEV_RESIZE, NULL, 0)) vdev_render(vdev);
        break;
    case WM_PAINT:
        if (!vdev) break;
        if (0 != vdev->callback(vdev->cbctx, VDEV_CALLBACK_VDEV_PAINT, NULL, 0)) vdev_render(vdev);
        ValidateRect(hwnd, NULL);
        return 0;
    case WM_SETCURSOR:
        if (vdev && vdev->cursor_hidden) { SetCursor(NULL); return TRUE; }
        break;
    case WM_VDEV_CURSOR_HIDE: {
        if (!vdev) break;
        int want = wParam ? 1 : 0;
        if (want && !vdev->cursor_hidden) {
            ShowCursor(FALSE);
            vdev->cursor_hidden = 1;
            SetCursor(NULL);
        } else if (!want && vdev->cursor_hidden) {
            ShowCursor(TRUE);
            vdev->cursor_hidden = 0;
            SetCursor(LoadCursor(NULL, IDC_ARROW));
        }
        return 0;
    }
    case WM_VDEV_FULLSCREEN: {
        if (!vdev || !vdev->hwnd) break;
        int want = wParam ? 1 : 0;
        int cur  = (vdev->flags & FLAG_FULLSCREEN) ? 1 : 0;
        if (want == cur) return 0;
        if (want) {
            vdev->saved_style = GetWindowLongPtr(vdev->hwnd, GWL_STYLE);
            GetWindowRect(vdev->hwnd, &vdev->saved_rect);
            vdev->saved_ww = vdev->window_width;
            vdev->saved_wh = vdev->window_height;
            vdev->saved_valid = 1;
            LONG_PTR style = (vdev->saved_style & ~(WS_OVERLAPPEDWINDOW | WS_POPUP | WS_THICKFRAME | WS_BORDER)) | WS_POPUP | WS_VISIBLE;
            SetWindowLongPtr(vdev->hwnd, GWL_STYLE, style);
            vdev->flags |= FLAG_FULLSCREEN;
            int sw = GetSystemMetrics(SM_CXSCREEN);
            int sh = GetSystemMetrics(SM_CYSCREEN);
            SetWindowPos(vdev->hwnd, HWND_TOP, 0, 0, sw, sh, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
        } else {
            vdev->flags &= ~FLAG_FULLSCREEN;
            if (vdev->saved_valid) {
                SetWindowLongPtr(vdev->hwnd, GWL_STYLE, vdev->saved_style);
                int w = vdev->saved_rect.right  - vdev->saved_rect.left;
                int h = vdev->saved_rect.bottom - vdev->saved_rect.top;
                SetWindowPos(vdev->hwnd, HWND_TOP, vdev->saved_rect.left, vdev->saved_rect.top,
                             w > 0 ? w : vdev->saved_ww, h > 0 ? h : vdev->saved_wh,
                             SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
                // make sure the client area returns to the exact pre-fullscreen size
                RECT cr, wr;
                GetClientRect(vdev->hwnd, &cr);
                int dw = vdev->saved_ww - cr.right;
                int dh = vdev->saved_wh - cr.bottom;
                if (dw || dh) {
                    GetWindowRect(vdev->hwnd, &wr);
                    SetWindowPos(vdev->hwnd, HWND_TOP, wr.left, wr.top,
                                 (wr.right - wr.left) + dw, (wr.bottom - wr.top) + dh,
                                 SWP_NOZORDER | SWP_NOOWNERZORDER);
                }
                vdev->saved_valid = 0;
            }
        }
        // Runtime fullscreen is borderless-windowed (no D3D device reset): resetting the
        // D3D9 device would invalidate the DXVA2 decoder surfaces shared with fanplayer.
        // Only an app created with exclusive "fullscreen" needs a device reset to leave it.
        if (!vdev->d3dpp.Windowed) {
            int want_windowed = !(vdev->flags & FLAG_FULLSCREEN);
            if (want_windowed) {
                pthread_mutex_lock(&vdev->lock);
                if (vdev->flags & FLAG_INITED) {
                    vdev->d3dpp.Windowed = TRUE;
                    if (0 != init_free_for_d3d(vdev, -1)) printf("<4> vdev fullscreen reset d3d failed !\n");
                }
                pthread_mutex_unlock(&vdev->lock);
            }
        }
        InvalidateRect(vdev->hwnd, NULL, FALSE);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

static void* vdev_thread_proc(void *param)
{
    VDEV    *vdev = (VDEV*)param;
    WNDCLASS wc   = {0};
    RECT     rect = {0};
    MSG      msg  = {0};
    int      winflags = 0, x, y, w, h, ret;
    HICON    hIconSmall = NULL;

    wc.lpfnWndProc   = VDEV_WNDPROC;
    wc.hInstance     = GetModuleHandle(NULL);
    vdev->thread_id  = GetCurrentThreadId();
    // 应用 exe 内嵌的程序图标（资源 ID 1）；宿主没带图标资源时退回系统默认图标
    wc.hIcon         = LoadIcon(wc.hInstance, MAKEINTRESOURCE(1));
    if (!wc.hIcon) wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    hIconSmall       = (HICON)LoadImage(wc.hInstance, MAKEINTRESOURCE(1), IMAGE_ICON,
                                        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = VDEV_WND_CLASS;
    if (!RegisterClass(&wc)) { printf("<4> vdev RegisterClass failed !\n"); return NULL; }

    pthread_mutex_lock(&vdev->lock);
    // 重新打开窗口（close 后未 vdev_exit 又 set state 0x10001）：先释放上一次残留的 D3D/DXVA2 资源
    if (vdev->pD3DDev || vdev->pD3D9 || vdev->pDevMgr) init_free_for_d3d(vdev, 0);
    vdev->flags &= ~(FLAG_INITED|FLAG_CLOSED);
    pthread_mutex_unlock(&vdev->lock);
    if (vdev->flags & FLAG_FULLSCREEN) {
        winflags = WS_POPUP;
    } else if (vdev->flags & FLAG_NOTITLE) {
        winflags = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;
        if (vdev->flags & FLAG_RESIZE) winflags |= WS_THICKFRAME;
    } else {
        winflags = WS_SYSMENU|WS_MINIMIZEBOX;
        if (vdev->flags & FLAG_RESIZE) winflags |= WS_MAXIMIZEBOX|WS_SIZEBOX;
    }
    vdev->hwnd = CreateWindow(VDEV_WND_CLASS, vdev->title, winflags, CW_USEDEFAULT, CW_USEDEFAULT,
        vdev->window_width, vdev->window_height, NULL, NULL, wc.hInstance, NULL);
    if (!vdev->hwnd) { printf("<4> vdev CreateWindow failed !\n"); goto done; }

#ifdef _WIN64
    SetWindowLongPtr(vdev->hwnd, GWLP_USERDATA, (LONG_PTR)vdev);
#else
    SetWindowLong(vdev->hwnd, GWL_USERDATA, (LONG)vdev);
#endif
    if (wc.hIcon  ) SendMessage(vdev->hwnd, WM_SETICON, ICON_BIG  , (LPARAM)wc.hIcon  );
    if (hIconSmall) SendMessage(vdev->hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSmall);

    if (vdev->flags & FLAG_FULLSCREEN) {
        w = GetSystemMetrics(SM_CXSCREEN);
        h = GetSystemMetrics(SM_CYSCREEN);
        x = 0; y = 0;
    } else {
        if (vdev->flags & FLAG_NOTITLE) {
            // borderless window: client area == window rect (WM_NCCALCSIZE returns 0)
            w = vdev->window_width;
            h = vdev->window_height;
        } else {
            GetClientRect(vdev->hwnd, &rect);
            w = vdev->window_width  + (vdev->window_width  - rect.right );
            h = vdev->window_height + (vdev->window_height - rect.bottom);
        }
        x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
        y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
        x = x > 0 ? x : 0;
        y = y > 0 ? y : 0;
    }

    MoveWindow(vdev->hwnd, x, y, w, h, FALSE);
    pthread_mutex_lock(&vdev->lock);
    ret = init_free_for_d3d(vdev, 1);
    pthread_mutex_unlock(&vdev->lock);
    if (ret == -1) goto done;
    if (!(vdev->flags & FLAG_NOSHOW)) {
        ShowWindow(vdev->hwnd, SW_SHOW);
        UpdateWindow(vdev->hwnd);
    }

    vdev->callback(vdev->cbctx, VDEV_CALLBACK_VDEV_INITED, NULL, 0);
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage (&msg);
    }
    vdev->callback(vdev->cbctx, VDEV_CALLBACK_VDEV_CLOSED, NULL, 0);

done:
    // 不能在窗口线程里立即释放 D3D/DXVA2 资源（D3D 设备、设备管理器、表面）：
    // 播放端此时可能还在解码（DXVA2 共享同一设备/设备管理器），应用看到 CLOSED 后
    // 还要在 player_exit 里等解码线程退出并释放 DXVA2 解码器，过早销毁会导致崩溃。
    // 这里只退出窗口线程并标记 CLOSED，D3D 资源统一留给 vdev_exit（主线程）释放。
    if (vdev->cursor_hidden) { ShowCursor(TRUE); vdev->cursor_hidden = 0; }
    if (vdev->hwnd) { DestroyWindow(vdev->hwnd); vdev->hwnd = NULL; }
    UnregisterClass(VDEV_WND_CLASS, wc.hInstance);
    pthread_mutex_lock(&vdev->lock);
    vdev->flags |= FLAG_CLOSED;
    pthread_mutex_unlock(&vdev->lock);
    return NULL;
}

static long defcb(void *cbctx, int type, void *buf, int len) { return -1; }

static void vdev_enable_dpi_aware(void)
{
    HMODULE u = GetModuleHandle(TEXT("user32.dll"));
    if (!u) return;
    typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(void*);
    PFN_SetProcessDpiAwarenessContext p1 =
        (PFN_SetProcessDpiAwarenessContext)(void*)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (p1) {
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4
        if (p1((void*)(intptr_t)-4)) return;
    }
    HMODULE s = GetModuleHandle(TEXT("shcore.dll"));
    if (s) {
        typedef HRESULT (WINAPI *PFN_SetProcessDpiAwareness)(int);
        PFN_SetProcessDpiAwareness p2 =
            (PFN_SetProcessDpiAwareness)(void*)GetProcAddress(s, "SetProcessDpiAwareness");
        if (p2 && SUCCEEDED(p2(2))) return; // PROCESS_PER_MONITOR_DPI_AWARE
    }
    typedef BOOL (WINAPI *PFN_SetProcessDPIAware)(void);
    PFN_SetProcessDPIAware p3 = (PFN_SetProcessDPIAware)(void*)GetProcAddress(u, "SetProcessDPIAware");
    if (p3) p3();
}

void* vdev_init(void *params, PFN_VDEV_CB callback, void *cbctx)
{
    int surfaces_count = 0, dpi_scale = 96;
    if (!params) return NULL;
    if (strstr(params, "dpiaware")) {
        vdev_enable_dpi_aware();
        HDC hdc = GetDC(NULL);
        if (hdc) {
            int d = GetDeviceCaps(hdc, LOGPIXELSX);
            if (d > 0) dpi_scale = d;
            ReleaseDC(NULL, hdc);
        }
    }
    char *str = strstr(params, "surfaces:"); if (str) sscanf(str, "surfaces:%d", &surfaces_count);
    surfaces_count = surfaces_count ? surfaces_count : 2;
    VDEV *vdev = calloc(1, sizeof(VDEV) + surfaces_count * sizeof(SURFACE));
    if (!vdev) return NULL;
    vdev->surface_count = surfaces_count;

    if (strstr(params, "fullscreen")) vdev->flags |= FLAG_FULLSCREEN;
    if (strstr(params, "inithidden")) vdev->flags |= FLAG_NOSHOW;
    if (strstr(params, "resize"    )) vdev->flags |= FLAG_RESIZE;
    if (strstr(params, "notitle"   )) vdev->flags |= FLAG_NOTITLE;

    str = strstr(params, "title:");
    if (str) sscanf(str, "title:%63[^,]", vdev->title);
    else strncpy(vdev->title, VDEV_WND_NAME, sizeof(vdev->title) - 1);

    str = strstr(params, "w:"); if (str) sscanf(str, "w:%d", &vdev->window_width );
    str = strstr(params, "h:"); if (str) sscanf(str, "h:%d", &vdev->window_height);
    vdev->window_width  = vdev->window_width  ? vdev->window_width  : (640 * dpi_scale / 96);
    vdev->window_height = vdev->window_height ? vdev->window_height : (480 * dpi_scale / 96);

    pthread_mutex_init(&vdev->lock, NULL);
    vdev->callback           = callback ? callback : defcb;
    vdev->cbctx              = cbctx;
    vdev->idev               = idev_init("", vdev->callback, vdev->cbctx);
    vdev->mthread.proc       = vdev_thread_proc;
    vdev->mthread.arg        = vdev;
    vdev->hDll               = LoadLibrary(TEXT("d3d9.dll"));
    vdev->pfnDirect3DCreate9 = (PFNDirect3DCreate9)GetProcAddress(vdev->hDll, "Direct3DCreate9");

    char tmp[64]; snprintf(tmp, sizeof(tmp), "parent:-1,letterbox:1,sw:%d,sh:%d,sx:center,sy:center", vdev->window_width, vdev->window_height);
    vdev_set(vdev, VDEV_KEY_SURFACE_PARAMS, tmp);

    if (strstr(params, "show")) vdev_set(vdev, VDEV_KEY_STATE, (void*)0x10001);
    return vdev;
}

void vdev_exit(void *ctx)
{
    if (!ctx) return;
    VDEV *vdev = ctx;
    if (vdev->hwnd) PostMessage(vdev->hwnd, WM_CLOSE, 0, 0);
    module_thread_set_state(&vdev->mthread, 0);
    // 窗口线程已退出；调用方（应用主线程）此时已完成播放器停止/解码线程回收，可安全释放 D3D/DXVA2 资源
    pthread_mutex_lock(&vdev->lock);
    init_free_for_d3d(vdev, 0);
    pthread_mutex_unlock(&vdev->lock);
    if (vdev->hDll) FreeLibrary(vdev->hDll);
    pthread_mutex_destroy(&vdev->lock);
    idev_exit(vdev->idev);
    free(vdev);
}

BMP* vdev_lock(void *ctx, int idx)
{
    VDEV *vdev = ctx;
    if (!vdev || !vdev->pD3DDev || idx < 0 || idx >= vdev->surface_count) {
        printf("<4> vdev_lock failed, vdev: %p, pD3DDev: %p, idx: %d, surface_count: %d !\n", vdev, vdev->pD3DDev, idx, vdev->surface_count);
        return NULL;
    }

    pthread_mutex_lock(&vdev->lock);
    vdev_reinit_surfaces(vdev);

    SURFACE *surf = &vdev->surfaces[idx];
    if (surf->ext_valid) { // software path takes over this surface, drop external frame
        if (surf->ext_rt ) { IDirect3DSurface9_Release(surf->ext_rt);  surf->ext_rt  = NULL; }
        if (surf->ext_tex) { IDirect3DTexture9_Release(surf->ext_tex); surf->ext_tex = NULL; }
        if (surf->ext_vb ) { IDirect3DVertexBuffer9_Release(surf->ext_vb); surf->ext_vb = NULL; }
        surf->ext_valid = 0;
    }
    D3DLOCKED_RECT lr;
    if (!surf->surface || FAILED(IDirect3DSurface9_LockRect(surf->surface, &lr, NULL, 0))) {
        printf("<4> vdev IDirect3DSurface9_LockRect failed, surf->surface: %p !\n", surf->surface); goto fail;
    }

    surf->bitmap.width  = surf->pw;
    surf->bitmap.height = surf->ph;
    surf->bitmap.stride = lr.Pitch;
    surf->bitmap.pdata  = lr.pBits;
    switch (surf->pixfmt_cur) {
    case SURFACE_PIXFMT_ARGB                       : surf->bitmap.cdepth = 32; break;
    case SURFACE_PIXFMT_YUYV: case SURFACE_PIXFMT_UYVY : surf->bitmap.cdepth = 16; break;
    default                                        : surf->bitmap.cdepth = 12; break;
    }
    return &surf->bitmap;

fail:
    pthread_mutex_unlock(&vdev->lock);
    return NULL;
}

void vdev_unlock(void *ctx, int idx)
{
    VDEV *vdev = ctx;
    if (!vdev || !vdev->pD3DDev || idx < 0 || idx >= vdev->surface_count) return;
    if (vdev->surfaces[idx].surface) IDirect3DSurface9_UnlockRect(vdev->surfaces[idx].surface);
    vdev->surfaces[idx].dirty = 1;
    pthread_mutex_unlock(&vdev->lock);
}

static int copy_surface_to_texture(VDEV *vdev, LPDIRECT3DSURFACE9 surface, LPDIRECT3DTEXTURE9 texture)
{
    if (!surface || !texture) return 0;
    LPDIRECT3DSURFACE9 textSurf = NULL;
    int ok = 0;
    IDirect3DTexture9_GetSurfaceLevel(texture, 0, &textSurf);
    if (textSurf) {
        HRESULT hr = IDirect3DDevice9_UpdateSurface(vdev->pD3DDev, surface, NULL, textSurf, NULL);
        if (FAILED(hr)) printf("<4> vdev IDirect3DDevice9_UpdateSurface failed !\n");
        else ok = 1;
        IDirect3DSurface9_Release(textSurf);
    } else { printf("<4> vdev IDirect3DTexture9_GetSurfaceLevel failed !\n"); }
    return ok;
}

void vdev_render(void *ctx)
{
    VDEV *vdev = ctx;
    if (!vdev || !vdev->pD3DDev || !vdev->bkbuf || !(vdev->flags & FLAG_INITED)) return;

    pthread_mutex_lock(&vdev->lock);
    vdev_reinit_surfaces(vdev);

    int has_ext = 0, has_yuv = 0;
    for (int i = 0; i < vdev->surface_count; i++) {
        SURFACE *surf = &vdev->surfaces[i];
        if (surf->ext_valid && surf->ext_rt) {
            if (!surf->rotate) has_ext = 1; // non-rotated external surface renders via StretchRect
            continue;
        }
        if (surf->dirty) {
            if (copy_surface_to_texture(vdev, surf->surface, surf->texture)) {
                surf->tex_valid = 1;
                if (surf->prev_texture) { IDirect3DTexture9_Release(surf->prev_texture); surf->prev_texture = NULL; }
            }
            surf->dirty = 0;
        }
        if ((surf->pixfmt_cur == SURFACE_PIXFMT_YUYV || surf->pixfmt_cur == SURFACE_PIXFMT_UYVY) && surf->tex_valid && surf->texture)
            has_yuv = 1;
    }

    if (has_ext || has_yuv) {
        // 外部 D3D 表面（DXVA2 零拷贝）/ YUYV 打包格式：先清屏，再用 GPU StretchRect 画到后缓冲，
        // StretchRect 须在 BeginScene/EndScene 之外调用；overlay（进度条/选框）仍在场景内纹理绘制。
        // YUYV 纹理直接采样不会做 YUV->RGB（D3D9 固定管线），必须用 StretchRect 完成硬件转换。
        IDirect3DDevice9_Clear(vdev->pD3DDev, 0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
    }
    if (has_ext) {
        for (int i = 0; i < vdev->surface_count; i++) {
            SURFACE *surf = &vdev->surfaces[i];
            if (!surf->ext_valid || !surf->ext_rt) continue;
            if (surf->rotate) continue; // rotated external surface is drawn as a textured quad below
            if (surf->pw <= 0 || surf->ph <= 0 || surf->dw <= 0 || surf->dh <= 0) continue;
            int cw = surf->ext_src_w, ch = surf->ext_src_h;
            int dstx, dsty, dstw, dsth;
            if (surf->ext_stretch) {
                dstw = surf->pw; dsth = surf->ph; dstx = 0; dsty = 0;
            } else {
                // 与 ffrender 软件路径一致：按裁剪后的宽高比在 surface 内等比居中（8 像素对齐）
                if (cw * surf->ph > ch * surf->pw) {
                    dstw = surf->pw & ~7; dsth = (surf->pw * ch / cw) & ~7;
                } else {
                    dsth = surf->ph & ~7; dstw = (surf->ph * cw / ch) & ~7;
                }
                dstx = (surf->pw - dstw) / 2; dsty = (surf->ph - dsth) / 2;
            }
            if (dstw <= 0 || dsth <= 0) continue;
            // surface 像素坐标 -> 窗口坐标（surface 可能被缩放/letterbox 到窗口）
            int wx = surf->dx + dstx * surf->dw / surf->pw;
            int wy = surf->dy + dsty * surf->dh / surf->ph;
            int ww = dstw * surf->dw / surf->pw;
            int wh = dsth * surf->dh / surf->ph;
            if (ww <= 0 || wh <= 0) continue;
            RECT srcrect = { surf->ext_src_x, surf->ext_src_y, surf->ext_src_x + cw, surf->ext_src_y + ch };
            RECT dstrc = { wx, wy, wx + ww, wy + wh };
            HRESULT hrr = IDirect3DDevice9_StretchRect(vdev->pD3DDev, surf->ext_rt, &srcrect, vdev->bkbuf, &dstrc, D3DTEXF_LINEAR);
            if (FAILED(hrr)) {
                if (hrr == D3DERR_DEVICELOST) vdev->flags |= FLAG_DEVLOST;
                if (!vdev->ext_err_logged) {
                    vdev->ext_err_logged = 1;
                    printf("<4> vdev ext StretchRect failed: 0x%08x (%d,%d %dx%d -> %d,%d %dx%d)\n",
                        (unsigned)hrr, surf->ext_src_x, surf->ext_src_y, cw, ch, wx, wy, ww, wh);
                }
            } else vdev->ext_err_logged = 0;
        }
    }

    if (has_yuv) {
        for (int i = 0; i < vdev->surface_count; i++) {
            SURFACE *surf = &vdev->surfaces[i];
            if ((surf->pixfmt_cur != SURFACE_PIXFMT_YUYV && surf->pixfmt_cur != SURFACE_PIXFMT_UYVY) || !surf->tex_valid || !surf->texture) continue;
            if (surf->pw <= 0 || surf->ph <= 0 || surf->dw <= 0 || surf->dh <= 0) continue;
            LPDIRECT3DSURFACE9 yuvsurf = NULL;
            if (FAILED(IDirect3DTexture9_GetSurfaceLevel(surf->texture, 0, &yuvsurf)) || !yuvsurf) continue;
            RECT srcrect = { 0, 0, surf->pw, surf->ph };
            RECT dstrc   = { surf->dx, surf->dy, surf->dx + surf->dw, surf->dy + surf->dh };
            HRESULT hrr  = IDirect3DDevice9_StretchRect(vdev->pD3DDev, yuvsurf, &srcrect, vdev->bkbuf, &dstrc, D3DTEXF_POINT);
            IDirect3DSurface9_Release(yuvsurf);
            if (FAILED(hrr)) {
                if (hrr == D3DERR_DEVICELOST) vdev->flags |= FLAG_DEVLOST;
                if (!vdev->ext_err_logged) {
                    vdev->ext_err_logged = 1;
                    printf("<4> vdev yuv StretchRect failed: 0x%08x (%dx%d -> %d,%d %dx%d)\n",
                        (unsigned)hrr, surf->pw, surf->ph, surf->dx, surf->dy, surf->dw, surf->dh);
                }
            } else vdev->ext_err_logged = 0;
        }
    }

    if (SUCCEEDED(IDirect3DDevice9_BeginScene(vdev->pD3DDev))) {
        if (!has_ext && !has_yuv) IDirect3DDevice9_Clear(vdev->pD3DDev, 0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
        for (int i = 0; i < vdev->surface_count; i++) {
            SURFACE *surf = &vdev->surfaces[i];
            if (surf->pixfmt_cur == SURFACE_PIXFMT_YUYV || surf->pixfmt_cur == SURFACE_PIXFMT_UYVY) continue; // drawn via StretchRect above
            LPDIRECT3DTEXTURE9 tex = NULL;
            int ext_tex_draw = 0;
            if (surf->ext_valid && surf->ext_rt) {
                if (!surf->rotate ) continue; // already drawn via StretchRect
                if (!surf->ext_tex) continue; // rotated external surface draws its render-target texture
                tex = surf->ext_tex;
                ext_tex_draw = 1;
            } else {
                // 新 surface 尚未被填充时退回上一帧纹理（resize 期间拉伸显示旧画面，不闪黑）
                tex = surf->tex_valid ? surf->texture : surf->prev_texture;
                if (!tex) continue;
            }
            LPDIRECT3DVERTEXBUFFER9 drawvb = surf->vb;
            if (ext_tex_draw) {
                if (!surf->ext_vb) {
                    IDirect3DDevice9_CreateVertexBuffer(vdev->pD3DDev, sizeof(CUSTOMVERTEX) * 4, 0, D3DFVF_CUSTOMVERTEX, D3DPOOL_DEFAULT, &surf->ext_vb, NULL);
                }
                if (!surf->ext_vb || surf->ext_vw <= 0 || surf->ext_vh <= 0) continue;
                float u0 = (float)surf->ext_src_x / surf->ext_vw;
                float v0 = (float)surf->ext_src_y / surf->ext_vh;
                float u1 = (float)(surf->ext_src_x + surf->ext_src_w) / surf->ext_vw;
                float v1 = (float)(surf->ext_src_y + surf->ext_src_h) / surf->ext_vh;
                setup_vertex_buffer(surf->ext_vb, surf->dx, surf->dy, surf->dw, surf->dh, surf->pw, surf->ph, surf->rotate, u0, v0, u1, v1);
                drawvb = surf->ext_vb;
            }
            if (!drawvb) continue;

            int blend = ext_tex_draw ? 0 : (surf->blend || (i == vdev->surface_count - 1 && surf->pixfmt_cur == SURFACE_PIXFMT_ARGB));
            if (blend) {
                IDirect3DDevice9_SetRenderState(vdev->pD3DDev, D3DRS_ALPHABLENDENABLE, TRUE);
                IDirect3DDevice9_SetRenderState(vdev->pD3DDev, D3DRS_SRCBLEND , D3DBLEND_SRCALPHA   );
                IDirect3DDevice9_SetRenderState(vdev->pD3DDev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
                IDirect3DDevice9_SetTextureStageState(vdev->pD3DDev, 0, D3DTSS_ALPHAOP  , D3DTOP_SELECTARG1);
                IDirect3DDevice9_SetTextureStageState(vdev->pD3DDev, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE    );
            }

            IDirect3DDevice9_SetSamplerState(vdev->pD3DDev, 0, D3DSAMP_MINFILTER, surf->rotate ? D3DTEXF_LINEAR : D3DTEXF_POINT);
            IDirect3DDevice9_SetSamplerState(vdev->pD3DDev, 0, D3DSAMP_MAGFILTER, surf->rotate ? D3DTEXF_LINEAR : D3DTEXF_POINT);
            IDirect3DDevice9_SetSamplerState(vdev->pD3DDev, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);

            IDirect3DDevice9_SetStreamSource(vdev->pD3DDev, 0, drawvb, 0, sizeof(CUSTOMVERTEX));
            IDirect3DDevice9_SetFVF(vdev->pD3DDev, D3DFVF_CUSTOMVERTEX);
            IDirect3DDevice9_SetTexture(vdev->pD3DDev, 0, (IDirect3DBaseTexture9*)tex);
            IDirect3DDevice9_DrawPrimitive(vdev->pD3DDev, D3DPT_TRIANGLEFAN, 0, 2);

            if (blend) IDirect3DDevice9_SetRenderState(vdev->pD3DDev, D3DRS_ALPHABLENDENABLE, FALSE);
        }

        IDirect3DDevice9_EndScene(vdev->pD3DDev);
    } else {
        printf("<4> vdev IDirect3DDevice9_BeginScene failed !\n");
    }

    RECT rect = { 0, 0, vdev->window_width, vdev->window_height };
    HRESULT hr = IDirect3DDevice9_Present(vdev->pD3DDev, &rect, &rect, NULL, NULL);
    if (hr == D3DERR_DEVICELOST) vdev->flags |= FLAG_DEVLOST;
    pthread_mutex_unlock(&vdev->lock);
}

long vdev_post_surface(void *ctx, int idx, void *d3d_surface, int width, int height,
                       int src_x, int src_y, int src_w, int src_h, int stretch)
{
    VDEV *vdev = ctx;
    if (!vdev) return -1;
    if (d3d_surface && (width <= 0 || height <= 0)) return -1;

    pthread_mutex_lock(&vdev->lock);
    if (!vdev->pD3DDev || !(vdev->flags & FLAG_INITED) || idx < 0 || idx >= vdev->surface_count) {
        pthread_mutex_unlock(&vdev->lock);
        return -1;
    }
    SURFACE *surf = &vdev->surfaces[idx];

    if (!d3d_surface) {
        // 仅更新当前外部帧的裁剪/填充参数（暂停时 zoom 框选 / stretch 切换），不重新上传
        if (!surf->ext_valid || !surf->ext_rt || surf->ext_vw <= 0 || surf->ext_vh <= 0) {
            pthread_mutex_unlock(&vdev->lock);
            return -1;
        }
        if (src_w <= 0 || src_h <= 0) { src_x = 0; src_y = 0; src_w = surf->ext_vw; src_h = surf->ext_vh; }
        if (src_x < 0) src_x = 0;
        if (src_y < 0) src_y = 0;
        if (src_x + src_w > surf->ext_vw) src_w = surf->ext_vw - src_x;
        if (src_y + src_h > surf->ext_vh) src_h = surf->ext_vh - src_y;
        if (src_w <= 0 || src_h <= 0) {
            pthread_mutex_unlock(&vdev->lock);
            return -1;
        }
        surf->ext_src_x = src_x; surf->ext_src_y = src_y; surf->ext_src_w = src_w; surf->ext_src_h = src_h;
        surf->ext_stretch = stretch ? 1 : 0;
        pthread_mutex_unlock(&vdev->lock);
        return 0;
    }

    if (vdev->flags & FLAG_DEVLOST) {
        pthread_mutex_unlock(&vdev->lock);
        return -1;
    }
    vdev_reinit_surfaces(vdev);
    if (!vdev->pD3DDev || (vdev->flags & FLAG_DEVLOST)) {
        pthread_mutex_unlock(&vdev->lock);
        return -1;
    }

    if (src_w <= 0 || src_h <= 0) { src_x = 0; src_y = 0; src_w = width; src_h = height; }
    if (src_x < 0) src_x = 0;
    if (src_y < 0) src_y = 0;
    if (src_x + src_w > width ) src_w = width  - src_x;
    if (src_y + src_h > height) src_h = height - src_y;
    if (src_w <= 0 || src_h <= 0) {
        pthread_mutex_unlock(&vdev->lock);
        return -1;
    }

    // ext_rt 保存完整视频帧（width x height），裁剪在显示时按 ext_src_* 进行，
    // 这样暂停时修改 zoom 裁剪无需重新上传/保留解码表面。
    D3DSURFACE_DESC desc = {0};
    if (surf->ext_rt) IDirect3DSurface9_GetDesc(surf->ext_rt, &desc);
    if (!surf->ext_rt || (int)desc.Width != width || (int)desc.Height != height) {
        if (surf->ext_rt ) { IDirect3DSurface9_Release(surf->ext_rt);  surf->ext_rt  = NULL; }
        if (surf->ext_tex) { IDirect3DTexture9_Release(surf->ext_tex); surf->ext_tex = NULL; }
        surf->ext_valid = 0;
        // 用 render target texture 承接 RGB 结果：rotate==0 走 StretchRect，rotate!=0 时可作为纹理采样旋转
        HRESULT hr = IDirect3DDevice9_CreateTexture(vdev->pD3DDev, width, height, 1, D3DUSAGE_RENDERTARGET,
            D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &surf->ext_tex, NULL);
        if (SUCCEEDED(hr) && surf->ext_tex) hr = IDirect3DTexture9_GetSurfaceLevel(surf->ext_tex, 0, &surf->ext_rt);
        else if (SUCCEEDED(hr)) hr = E_FAIL;
        if (FAILED(hr) || !surf->ext_rt) {
            if (surf->ext_rt ) { IDirect3DSurface9_Release(surf->ext_rt);  surf->ext_rt  = NULL; }
            if (surf->ext_tex) { IDirect3DTexture9_Release(surf->ext_tex); surf->ext_tex = NULL; }
            if (!vdev->ext_err_logged) {
                vdev->ext_err_logged = 1;
                printf("<4> vdev ext CreateTexture(%dx%d) failed: 0x%08x\n", width, height, (unsigned)hr);
            }
            pthread_mutex_unlock(&vdev->lock);
            return -1;
        }
    }

    // GPU 端把解码表面（NV12/YV12/P010 等）按同尺寸转成完整 RGB render target，不经过系统内存
    RECT rectsrc = { 0, 0, width, height };
    HRESULT hr = IDirect3DDevice9_StretchRect(vdev->pD3DDev, (LPDIRECT3DSURFACE9)d3d_surface, &rectsrc, surf->ext_rt, NULL, D3DTEXF_POINT);
    if (FAILED(hr)) {
        if (hr == D3DERR_DEVICELOST) vdev->flags |= FLAG_DEVLOST;
        if (!vdev->ext_err_logged) {
            vdev->ext_err_logged = 1;
            printf("<4> vdev ext StretchRect(src %d,%d %dx%d) failed: 0x%08x\n", 0, 0, width, height, (unsigned)hr);
        }
        pthread_mutex_unlock(&vdev->lock);
        return -1;
    }
    surf->ext_vw = width; surf->ext_vh = height;
    surf->ext_src_x = src_x; surf->ext_src_y = src_y; surf->ext_src_w = src_w; surf->ext_src_h = src_h;
    surf->ext_stretch = stretch ? 1 : 0;
    surf->ext_valid = 1;
    vdev->ext_err_logged = 0;
    pthread_mutex_unlock(&vdev->lock);
    return 0;
}

long vdev_set(void *ctx, char *key, void *val)
{
    if (!ctx || !key) return -1;
    VDEV *vdev = (VDEV*)ctx;
    if (strcmp(key, VDEV_KEY_STATE) == 0) {
        int state = (int)((intptr_t)val & 0xFFFF);
        if (vdev->hwnd && ((intptr_t)val == 0 || (intptr_t)val == 4)) PostMessage(vdev->hwnd, WM_CLOSE, 0, 0);
        // 关闭窗口的调用可能来自窗口线程自身（点击关闭按钮的鼠标回调）：
        // 不能 join 自己，交给自己投递的 WM_CLOSE 退出，vdev_exit 再回收线程。
        if (!(state == 0 && vdev->thread_id && GetCurrentThreadId() == vdev->thread_id))
            module_thread_set_state(&vdev->mthread, state);
        if (state != 0 && ((intptr_t)val >> 16)) {
            for (int i = 0; i < 10 && !(vdev->flags & FLAG_INITED); i++) usleep(100 * 1000);
            if (!(vdev->flags & FLAG_INITED)) printf("<4> wait for vdev window create timeout !\n");
        }
    } else if (strcmp(key, VDEV_KEY_CURSOR_HIDE) == 0) {
        if (vdev->hwnd) PostMessage(vdev->hwnd, WM_VDEV_CURSOR_HIDE, (WPARAM)((intptr_t)val ? 1 : 0), 0);
    } else if (strcmp(key, VDEV_KEY_FULLSCREEN) == 0) {
        int on = (intptr_t)val ? 1 : 0;
        if (vdev->hwnd) PostMessage(vdev->hwnd, WM_VDEV_FULLSCREEN, (WPARAM)on, 0);
        else if (on) vdev->flags |=  FLAG_FULLSCREEN;
        else         vdev->flags &= ~FLAG_FULLSCREEN;
    } else if (strcmp(key, VDEV_KEY_RESIZE) == 0 && val) {
        int w = 0, h = 0;
        if (sscanf((const char*)val, "%d,%d", &w, &h) != 2 || w <= 0 || h <= 0) return -1;
        if (vdev->hwnd) {
            // 目标为客户区(输出)尺寸：带边框窗口把非客户区大小补上
            RECT wr = {0}, cr = {0};
            GetWindowRect(vdev->hwnd, &wr);
            GetClientRect(vdev->hwnd, &cr);
            int ww = w + ((wr.right - wr.left) - (cr.right - cr.left));
            int wh = h + ((wr.bottom - wr.top) - (cr.bottom - cr.top));
            SetWindowPos(vdev->hwnd, NULL, 0, 0, ww > 0 ? ww : w, wh > 0 ? wh : h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        pthread_mutex_lock(&vdev->lock);
        vdev->window_width  = w;
        vdev->window_height = h;
        vdev->flags |= FLAG_REINITSURF;
        pthread_mutex_unlock(&vdev->lock);
        if (!vdev->hwnd) vdev->callback(vdev->cbctx, VDEV_CALLBACK_VDEV_RESIZE, NULL, 0);
    } else if (strncmp(key, VDEV_KEY_SURFACE_PARAMS, sizeof(VDEV_KEY_SURFACE_PARAMS) - 2) == 0 && val) {
        int idx = atoi(key + sizeof(VDEV_KEY_SURFACE_PARAMS) - 2);
        if (idx < 0 || idx >= vdev->surface_count) return -1;

        pthread_mutex_lock(&vdev->lock);
        SURFACE *surf = &vdev->surfaces[idx];
        char    *str  = NULL;
        if (strstr(val, "pixfmt:")) {
            if (strstr(val, "none"   )) surf->pixfmt = SURFACE_PIXFMT_NONE;
            if (strstr(val, "argb"   )) surf->pixfmt = SURFACE_PIXFMT_ARGB;
            if (strstr(val, "yuyv"   )) surf->pixfmt = SURFACE_PIXFMT_YUYV;
            if (strstr(val, "uyvy"   )) surf->pixfmt = SURFACE_PIXFMT_UYVY;
            if (strstr(val, "nv12"   )) surf->pixfmt = SURFACE_PIXFMT_NV12;
            if (strstr(val, "nv21"   )) surf->pixfmt = SURFACE_PIXFMT_NV21;
            if (strstr(val, "yuv420p")) surf->pixfmt = SURFACE_PIXFMT_YUV420P;
            // 不在此处改 pixfmt_cur：实际格式由 vdev_reinit_surfaces 协商后决定，
            // 若请求格式变化，pixfmt_built != pixfmt 会触发重建并重新协商。
        }
        str = strstr(val, "sw:"); if (str) sscanf(str, "sw:%f", &surf->w);
        str = strstr(val, "sh:"); if (str) sscanf(str, "sh:%f", &surf->h);
        str = strstr(val, "sx:");
        if (str) {
            if (strstr(str, "sx:center")) surf->x = -65536;
            else sscanf(str, "sx:%f", &surf->x);
        }
        str = strstr(val, "sy:");
        if (str) {
            if (strstr(str, "sy:center")) surf->y = -65536;
            else sscanf(str, "sy:%f", &surf->y);
        }
        str = strstr(val, "parent:"   ); if (str) sscanf(str, "parent:%d"   , &surf->parent   );
        str = strstr(val, "letterbox:"); if (str) sscanf(str, "letterbox:%d", &surf->letterbox);
        str = strstr(val, "rotate:"   ); if (str) sscanf(str, "rotate:%d"   , &surf->rotate   );
        str = strstr(val, "blend:"    ); if (str) sscanf(str, "blend:%d"    , &surf->blend    );
        vdev->flags |= FLAG_REINITSURF;
        pthread_mutex_unlock(&vdev->lock);
        vdev->callback(vdev->cbctx, VDEV_CALLBACK_VDEV_RESIZE, NULL, 0);
    } else return -1;
    return 0;
}

static int vdev_ensure_devmgr(VDEV *vdev)
{
    if (vdev->pDevMgr) return 0;
    if (!vdev->pD3DDev) return -1;
    if (!vdev->hDxva2Dll) {
        vdev->hDxva2Dll = LoadLibrary(TEXT("dxva2.dll"));
        if (vdev->hDxva2Dll) {
            vdev->pfnDXVA2CreateDevMgr = (PFNDXVA2CreateDirect3DDeviceManager9)GetProcAddress(vdev->hDxva2Dll, "DXVA2CreateDirect3DDeviceManager9");
        }
    }
    if (!vdev->pfnDXVA2CreateDevMgr) return -1;
    UINT    token = 0;
    HRESULT hr = vdev->pfnDXVA2CreateDevMgr(&token, &vdev->pDevMgr);
    if (FAILED(hr) || !vdev->pDevMgr) { vdev->pDevMgr = NULL; return -1; }
    hr = IDirect3DDeviceManager9_ResetDevice(vdev->pDevMgr, vdev->pD3DDev, token);
    if (FAILED(hr)) {
        printf("<4> vdev IDirect3DDeviceManager9_ResetDevice failed: 0x%08x\n", (unsigned)hr);
        IDirect3DDeviceManager9_Release(vdev->pDevMgr);
        vdev->pDevMgr = NULL;
        return -1;
    }
    vdev->devmgr_token = token;
    return 0;
}

long vdev_get(void *ctx, char *key, void *val)
{
    if (!ctx || !key) return 0;
    VDEV *vdev = (VDEV*)ctx;
    if (strcmp(key, VDEV_KEY_STATE ) == 0) return (vdev->flags & FLAG_CLOSED) ? VDEV_CALLBACK_VDEV_CLOSED : (long)module_thread_get_state(&vdev->mthread);
    if (strcmp(key, VDEV_KEY_WIDTH ) == 0) return vdev->window_width;
    if (strcmp(key, VDEV_KEY_HEIGHT) == 0) return vdev->window_height;
    if (strcmp(key, VDEV_KEY_FULLSCREEN) == 0) return (vdev->flags & FLAG_FULLSCREEN) ? 1 : 0;
    if (strcmp(key, VDEV_KEY_DPI   ) == 0) {
        HMODULE u = GetModuleHandle(TEXT("user32.dll"));
        if (u && vdev->hwnd) {
            typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
            PFN_GetDpiForWindow p = (PFN_GetDpiForWindow)(void*)GetProcAddress(u, "GetDpiForWindow");
            if (p) {
                UINT d = p(vdev->hwnd);
                if (d > 0) return (long)d;
            }
        }
        HDC hdc = GetDC(vdev->hwnd);
        int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
        if (hdc) ReleaseDC(vdev->hwnd, hdc);
        return dpi > 0 ? dpi : 96;
    }
    if (strcmp(key, VDEV_KEY_IDEV  ) == 0) return (long)vdev->idev;
    if (strcmp(key, VDEV_KEY_HWND  ) == 0) return (long)vdev->hwnd;
    if (strncmp(key, VDEV_KEY_SURFACE_PIXFMT, strlen(VDEV_KEY_SURFACE_PIXFMT)) == 0) {
        int idx = atoi(key + strlen(VDEV_KEY_SURFACE_PIXFMT));
        if (idx >= 0 && idx < vdev->surface_count) return vdev->surfaces[idx].pixfmt_cur;
        return VDEV_PIXFMT_NONE;
    }
    if (strcmp(key, VDEV_KEY_D3D_DEVICE) == 0) {
        if (val) *(void**)val = vdev->pD3DDev;
        return vdev->pD3DDev ? 0 : -1;
    }
    if (strcmp(key, VDEV_KEY_D3D_DEVMGR) == 0) {
        pthread_mutex_lock(&vdev->lock);
        int ret = vdev_ensure_devmgr(vdev);
        pthread_mutex_unlock(&vdev->lock);
        if (val) *(void**)val = vdev->pDevMgr;
        return ret;
    }
    return 0;
}

void vdev_dump(void *ctx, char *str, int len, int page)
{
    if (!ctx) return;
    VDEV *vdev = (VDEV*)ctx;
    char  buf[256];
    if (page == 0) {
        module_thread_dump(&vdev->mthread, buf, sizeof(buf));
        snprintf(str, len,
            "self: %p, flags: 0x%x\n"
            "hwnd: %p, title: %s, window_width: %d, window_height: %d\n"
            "callback: %p, cbctx: %p, idev: %p\n"
            "hDll: %p, pfnDirect3DCreate9: %p\n"
            "pD3D9: %p, pD3DDev: %p, bkbuf: %p\n"
            "mod_thread: %s\n",
            vdev, vdev->flags,
            vdev->hwnd, vdev->title, vdev->window_width, vdev->window_height,
            vdev->callback, vdev->cbctx, vdev->idev,
            vdev->hDll, vdev->pfnDirect3DCreate9,
            vdev->pD3D9, vdev->pD3DDev, vdev->bkbuf,
            buf);
    } else if (page == 1) {
        for (int i = 0; i < vdev->surface_count; i++) {
            SURFACE *surf = &vdev->surfaces[i];
            int ret = snprintf(str, len,
                "surface[%d]: %p\n"
                "  pixfmt: %d, parent: %d\n"
                "  w: %.2f, h: %.2f, x: %.2f, y: %.2f\n"
                "  letterbox: %d\n"
                "  rotate: %d\n"
                "  pw: %d, ph: %d\n"
                "  dx: %d, dy: %d, dw: %d, dh: %d\n"
                "  surface: %p\n"
                "  texture: %p\n"
                "  vb: %p\n",
                i, surf,
                surf->pixfmt, surf->parent,
                surf->w, surf->h, surf->x, surf->y,
                surf->letterbox,
                surf->rotate,
                surf->pw, surf->ph,
                surf->dx, surf->dy, surf->dw, surf->dh,
                surf->surface,
                surf->texture,
                surf->vb);
            if (ret <= 0) break;
            str += ret; len -= ret;
        }
    }
}
