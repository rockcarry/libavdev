#ifndef __LIBAVDEV_VDEV__
#define __LIBAVDEV_VDEV__

#include <stdint.h>

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

#ifndef DEFINE_TYPE_BITMAP
#define DEFINE_TYPE_BITMAP
typedef struct { // note: this struct must keep same as libfuncs/bitmap.h 
    int       width;
    int       height;
    int       stride;
    int       cdepth;
    uint8_t  *pdata;
    uint32_t *ppal;
    void (*setpixel)(void *pb, int x, int y, int c);
    int  (*getpixel)(void *pb, int x, int y);
} BMP;
#endif

enum {
    VDEV_CALLBACK_VDEV_INITED = 0x10170000,
    VDEV_CALLBACK_VDEV_RESIZE,
    VDEV_CALLBACK_VDEV_PAINT ,
    VDEV_CALLBACK_VDEV_CLOSED,
};

// surface 实际像素格式（值同 vdev 内部 SURFACE_PIXFMT_*；vdev_get(VDEV_KEY_SURFACE_PIXFMT<idx>) 返回）
enum {
    VDEV_PIXFMT_NONE    = -1,
    VDEV_PIXFMT_ARGB    = 0,
    VDEV_PIXFMT_YUYV    = 1,
    VDEV_PIXFMT_UYVY    = 2,
    VDEV_PIXFMT_NV12    = 3,
    VDEV_PIXFMT_NV21    = 4,
    VDEV_PIXFMT_YUV420P = 5,
};

typedef long (*PFN_VDEV_CB)(void *cbctx, int type, void *buf, int len);

void* vdev_init(void *params, PFN_VDEV_CB callback, void *cbctx); // params: example: "surfaces:3,resize,w:640,h:480", if NULL return NULL
void  vdev_exit(void *ctx);

BMP*  vdev_lock  (void *ctx, int idx);
void  vdev_unlock(void *ctx, int idx);
void  vdev_render(void *ctx);

// Windows only（win32 后端）：投递外部 D3D9 表面（如 DXVA2 解码表面 NV12/YV12/P010）到 surface idx，
// 由渲染端用 GPU StretchRect 直接呈现（零拷贝，不经系统内存）。其余平台实现返回 -1。
// d3d_surface : IDirect3DSurface9*（须与 vdev 的 D3D9 设备同设备，见 VDEV_KEY_D3D_DEVMGR）
//               NULL 表示仅更新当前外部帧的裁剪/放置参数（src_x/y/w/h、stretch），不重新上传（暂停时 zoom 用）
// width/height: 视频显示宽高（源坐标原点 0,0）
// src_x/y/w/h : 源裁剪矩形（视频像素坐标，zoom 用；非法则按整幅）
// stretch     : 0 - 等比 letterbox，1 - 拉伸铺满 surface
// 成功返回 0，失败返回 -1（调用方应回退到软件下载渲染路径）
long  vdev_post_surface(void *ctx, int idx, void *d3d_surface, int width, int height,
                        int src_x, int src_y, int src_w, int src_h, int stretch);

long  vdev_set (void *ctx, char *key, void *val);
long  vdev_get (void *ctx, char *key, void *val);
void  vdev_dump(void *ctx, char *str, int len, int page);

#define VDEV_KEY_STATE           "i_state"            // set/get, set 0 or 4 closes window; get VDEV_CALLBACK_VDEV_CLOSED - indicate window closed
#define VDEV_KEY_WIDTH           "i_width"            // get only, return vdev width
#define VDEV_KEY_HEIGHT          "i_height"           // get only, return vdev height
#define VDEV_KEY_DPI             "i_dpi"              // get only, return display DPI (96 on non-Windows / unknown)
#define VDEV_KEY_FULLSCREEN      "i_fullscreen"       // set/get (win32), 1: fullscreen, 0: windowed; toggles at runtime
#define VDEV_KEY_RESIZE          "s_resize"           // set, val: "w,h" resize window/client area to w x h pixels
#define VDEV_KEY_CURSOR_HIDE     "i_cursor_hide"      // set (win32), 1: hide cursor over window, 0: restore (remote control mode)
#define VDEV_KEY_SURFACE_PARAMS  "s_surface_params0"  // set, 图层参数，实际 key 为 "s_surface_params<idx>"（idx: 0..surfaces-1，下标小在下）
                                                      // 仅更新给出的字段；改完懒生效于下次 vdev_lock/vdev_post_surface/vdev_render
                                                      // example: "pixfmt:argb,parent:-1,sw:1,sh:1,sx:0,sy:0,letterbox:0,blend:1"
                                                      //          "pixfmt:argb,parent:-1,sw:640,sh:54,sx:0,sy:0,letterbox:1,blend:1"
                                                      //          "pixfmt:argb,parent:-1,sw:640,sh:78,sx:0,sy:-1e-13,letterbox:1,blend:1"
                                                      // pixfmt: argb / yuyv / uyvy / nv12 / nv21 / yuv420p / none(禁用)
                                                      // sw,sh : (0,1] 父宽高比例; (1,20] 宽高比; >20 像素; 0 禁用（不是 w:/h:）
                                                      // sx,sy : center 居中; [0,1] 自父左/上起比例; [-1,0) 自父右/下起定位(贴右下用极小负数如 -1e-13);
                                                      //         >1 像素（不是 x:/y:）
                                                      // parent: 父 surface idx，<0 或越界=根(窗口客户区); letterbox: 1 等比fit / 0 拉伸铺满父显示矩形
                                                      // rotate: 旋转角度(度); blend: 1 对该 ARGB 层做 alpha 混合（缺省仅最后一个 ARGB 层混合）
                                                      // win32 下 yuyv/uyvy 会探测 D3DFMT_YUY2/UYVY，旋转非 0 或不支持/创建失败时自动回退（另一个打包格式再 argb）；
                                                      // 实际格式用 vdev_get("i_surface_pixfmt<idx>", NULL) 查询（VDEV_PIXFMT_*）
#define VDEV_KEY_SURFACE_PIXFMT  "i_surface_pixfmt"   // get only, 加 surface 索引后缀，如 "i_surface_pixfmt0"；返回 VDEV_PIXFMT_* 实际格式
#define VDEV_KEY_IDEV            "p_idev"             // get only, get idev context
#define VDEV_KEY_HWND            "p_hwnd"             // get only, get vdev hwnd
#define VDEV_KEY_D3D_DEVICE      "p_d3d_device"       // get only (win32), val: void** receives IDirect3DDevice9*, return 0 ok / -1 fail
#define VDEV_KEY_D3D_DEVMGR      "p_d3d_devmgr"       // get only (win32), val: void** receives IDirect3DDeviceManager9*
                                                      // (created on vdev's D3D9 device, for DXVA2 zero-copy sharing), return 0 ok / -1 fail

#if defined(__cplusplus) || defined(c_plusplus)
}
#endif

#endif
