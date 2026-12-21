/*
 * The Linux DRM interface (/dev/dri/card0) as far as Ditto speaks it:
 * the core ioctls, mode setting (KMS) and dumb buffers.  Layouts and
 * numbers follow Linux's include/uapi/drm/drm.h and drm_mode.h, so
 * programs built for Linux (libdrm, Xorg's modesetting, Weston, wlroots,
 * kmscube) talk to Ditto unchanged; the sizes are checked below.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef UAPI_DITTO_DRM_H
#define UAPI_DITTO_DRM_H

#include <stdint.h>

#define DRM_IOCTL_TYPE 'd'

/* ioctl numbers (the low byte of the command; the size and direction bits
 * are those of Linux's _IOWR/_IOW/_IO for the struct named) */
#define DRM_NR_VERSION              0x00    /* struct drm_version */
#define DRM_NR_GET_UNIQUE           0x01    /* struct drm_unique */
#define DRM_NR_GET_MAGIC            0x02    /* struct drm_auth */
#define DRM_NR_GEM_CLOSE            0x09    /* struct drm_gem_close */
#define DRM_NR_GET_CAP              0x0c    /* struct drm_get_cap */
#define DRM_NR_SET_CLIENT_CAP       0x0d    /* struct drm_set_client_cap */
#define DRM_NR_AUTH_MAGIC           0x11    /* struct drm_auth */
#define DRM_NR_SET_MASTER           0x1e
#define DRM_NR_DROP_MASTER          0x1f
#define DRM_NR_PRIME_HANDLE_TO_FD   0x2d
#define DRM_NR_PRIME_FD_TO_HANDLE   0x2e
#define DRM_NR_WAIT_VBLANK          0x3a    /* union drm_wait_vblank */
#define DRM_NR_MODE_GETRESOURCES    0xa0    /* struct drm_mode_card_res */
#define DRM_NR_MODE_GETCRTC         0xa1    /* struct drm_mode_crtc */
#define DRM_NR_MODE_SETCRTC         0xa2    /* struct drm_mode_crtc */
#define DRM_NR_MODE_CURSOR          0xa3    /* struct drm_mode_cursor */
#define DRM_NR_MODE_GETGAMMA        0xa4    /* struct drm_mode_crtc_lut */
#define DRM_NR_MODE_SETGAMMA        0xa5
#define DRM_NR_MODE_GETENCODER      0xa6    /* struct drm_mode_get_encoder */
#define DRM_NR_MODE_GETCONNECTOR    0xa7    /* struct drm_mode_get_connector */
#define DRM_NR_MODE_GETPROPERTY     0xaa    /* struct drm_mode_get_property */
#define DRM_NR_MODE_SETPROPERTY     0xab    /* struct drm_mode_connector_set_property */
#define DRM_NR_MODE_GETPROPBLOB     0xac    /* struct drm_mode_get_blob */
#define DRM_NR_MODE_GETFB           0xad    /* struct drm_mode_fb_cmd */
#define DRM_NR_MODE_ADDFB           0xae    /* struct drm_mode_fb_cmd */
#define DRM_NR_MODE_RMFB            0xaf    /* uint32_t */
#define DRM_NR_MODE_PAGE_FLIP       0xb0    /* struct drm_mode_crtc_page_flip */
#define DRM_NR_MODE_DIRTYFB         0xb1    /* struct drm_mode_fb_dirty_cmd */
#define DRM_NR_MODE_CREATE_DUMB     0xb2    /* struct drm_mode_create_dumb */
#define DRM_NR_MODE_MAP_DUMB        0xb3    /* struct drm_mode_map_dumb */
#define DRM_NR_MODE_DESTROY_DUMB    0xb4    /* struct drm_mode_destroy_dumb */
#define DRM_NR_MODE_GETPLANERESOURCES 0xb5  /* struct drm_mode_get_plane_res */
#define DRM_NR_MODE_GETPLANE        0xb6    /* struct drm_mode_get_plane */
#define DRM_NR_MODE_SETPLANE        0xb7    /* struct drm_mode_set_plane */
#define DRM_NR_MODE_ADDFB2          0xb8    /* struct drm_mode_fb_cmd2 */
#define DRM_NR_MODE_OBJ_GETPROPERTIES 0xb9  /* struct drm_mode_obj_get_properties */
#define DRM_NR_MODE_OBJ_SETPROPERTY 0xba    /* struct drm_mode_obj_set_property */
#define DRM_NR_MODE_ATOMIC          0xbc

#define DRM_IOC(dir, nr, size) (((uint32_t)(dir) << 30) | ((uint32_t)(size) << 16) | (DRM_IOCTL_TYPE << 8) | (nr))
#define DRM_IOWR(nr, type) DRM_IOC(3, nr, sizeof(type))
#define DRM_IOW(nr, type)  DRM_IOC(1, nr, sizeof(type))
#define DRM_IOR(nr, type)  DRM_IOC(2, nr, sizeof(type))
#define DRM_IO(nr)         DRM_IOC(0, nr, 0)

struct drm_version {
    int32_t version_major, version_minor, version_patchlevel;
    uint64_t name_len; uint64_t name;   /* char *, in user memory */
    uint64_t date_len; uint64_t date;
    uint64_t desc_len; uint64_t desc;
};
struct drm_unique { uint64_t unique_len; uint64_t unique; };
struct drm_auth { uint32_t magic; };
struct drm_gem_close { uint32_t handle, pad; };
struct drm_get_cap { uint64_t capability, value; };
struct drm_set_client_cap { uint64_t capability, value; };
struct drm_prime_handle { uint32_t handle, flags; int32_t fd; };

#define DRM_CAP_DUMB_BUFFER          0x1
#define DRM_CAP_VBLANK_HIGH_CRTC     0x2
#define DRM_CAP_DUMB_PREFERRED_DEPTH 0x3
#define DRM_CAP_DUMB_PREFER_SHADOW   0x4
#define DRM_CAP_PRIME                0x5
#define DRM_CAP_TIMESTAMP_MONOTONIC  0x6
#define DRM_CAP_ASYNC_PAGE_FLIP      0x7
#define DRM_CAP_CURSOR_WIDTH         0x8
#define DRM_CAP_CURSOR_HEIGHT        0x9
#define DRM_CAP_ADDFB2_MODIFIERS     0x10
#define DRM_CAP_PAGE_FLIP_TARGET     0x11
#define DRM_CAP_CRTC_IN_VBLANK_EVENT 0x12
#define DRM_CAP_SYNCOBJ              0x13

#define DRM_CLIENT_CAP_STEREO_3D            1
#define DRM_CLIENT_CAP_UNIVERSAL_PLANES     2
#define DRM_CLIENT_CAP_ATOMIC               3
#define DRM_CLIENT_CAP_ASPECT_RATIO         4
#define DRM_CLIENT_CAP_WRITEBACK_CONNECTORS 5

struct drm_mode_modeinfo {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh;
    uint32_t flags;
    uint32_t type;
    char name[32];
};
#define DRM_MODE_TYPE_PREFERRED (1 << 3)
#define DRM_MODE_TYPE_DRIVER    (1 << 6)
#define DRM_MODE_FLAG_PHSYNC    (1 << 0)
#define DRM_MODE_FLAG_PVSYNC    (1 << 2)

struct drm_mode_card_res {
    uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
    uint32_t count_fbs, count_crtcs, count_connectors, count_encoders;
    uint32_t min_width, max_width, min_height, max_height;
};

struct drm_mode_crtc {
    uint64_t set_connectors_ptr;
    uint32_t count_connectors;
    uint32_t crtc_id;
    uint32_t fb_id;
    uint32_t x, y;
    uint32_t gamma_size;
    uint32_t mode_valid;
    struct drm_mode_modeinfo mode;
};

struct drm_mode_cursor {
    uint32_t flags, crtc_id;
    int32_t x, y;
    uint32_t width, height;
    uint32_t handle;
};

struct drm_mode_crtc_lut {
    uint32_t crtc_id, gamma_size;
    uint64_t red, green, blue;
};

struct drm_mode_get_encoder {
    uint32_t encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones;
};
#define DRM_MODE_ENCODER_VIRTUAL 5

struct drm_mode_get_connector {
    uint64_t encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
    uint32_t count_modes, count_props, count_encoders;
    uint32_t encoder_id, connector_id, connector_type, connector_type_id;
    uint32_t connection;
    uint32_t mm_width, mm_height;
    uint32_t subpixel;
    uint32_t pad;
};
#define DRM_MODE_CONNECTOR_VIRTUAL 15
#define DRM_MODE_CONNECTED 1
#define DRM_MODE_SUBPIXEL_UNKNOWN 1

struct drm_mode_get_property {
    uint64_t values_ptr, enum_blob_ptr;
    uint32_t prop_id, flags;
    char name[32];
    uint32_t count_values, count_enum_blobs;
};
struct drm_mode_property_enum { uint64_t value; char name[32]; };
#define DRM_MODE_PROP_IMMUTABLE (1 << 2)
#define DRM_MODE_PROP_ENUM      (1 << 3)

struct drm_mode_get_blob { uint32_t blob_id, length; uint64_t data; };

struct drm_mode_connector_set_property { uint64_t value; uint32_t prop_id, connector_id; };
struct drm_mode_obj_get_properties {
    uint64_t props_ptr, prop_values_ptr;
    uint32_t count_props, obj_id, obj_type;
};
struct drm_mode_obj_set_property { uint64_t value; uint32_t prop_id, obj_id, obj_type; };
#define DRM_MODE_OBJECT_CRTC      0xcccccccc
#define DRM_MODE_OBJECT_CONNECTOR 0xc0c0c0c0
#define DRM_MODE_OBJECT_ENCODER   0xe0e0e0e0
#define DRM_MODE_OBJECT_PLANE     0xeeeeeeee

struct drm_mode_fb_cmd {
    uint32_t fb_id, width, height, pitch, bpp, depth, handle;
};
struct drm_mode_fb_cmd2 {
    uint32_t fb_id, width, height, pixel_format, flags;
    uint32_t handles[4], pitches[4], offsets[4];
    uint64_t modifier[4];
};

#define DRM_FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define DRM_FORMAT_XRGB8888 DRM_FOURCC('X', 'R', '2', '4')
#define DRM_FORMAT_ARGB8888 DRM_FOURCC('A', 'R', '2', '4')
#define DRM_FORMAT_XBGR8888 DRM_FOURCC('X', 'B', '2', '4')
#define DRM_FORMAT_ABGR8888 DRM_FOURCC('A', 'B', '2', '4')
#define DRM_FORMAT_RGB565   DRM_FOURCC('R', 'G', '1', '6')

struct drm_mode_crtc_page_flip {
    uint32_t crtc_id, fb_id, flags, reserved;
    uint64_t user_data;
};
#define DRM_MODE_PAGE_FLIP_EVENT 0x01
#define DRM_MODE_PAGE_FLIP_ASYNC 0x02

struct drm_clip_rect { uint16_t x1, y1, x2, y2; };
struct drm_mode_fb_dirty_cmd {
    uint32_t fb_id, flags, color, num_clips;
    uint64_t clips_ptr;
};

struct drm_mode_create_dumb {
    uint32_t height, width, bpp, flags;
    uint32_t handle, pitch;
    uint64_t size;
};
struct drm_mode_map_dumb { uint32_t handle, pad; uint64_t offset; };
struct drm_mode_destroy_dumb { uint32_t handle; };

struct drm_mode_get_plane_res { uint64_t plane_id_ptr; uint32_t count_planes; uint32_t pad_; };
struct drm_mode_get_plane {
    uint32_t plane_id, crtc_id, fb_id, possible_crtcs, gamma_size, count_format_types;
    uint64_t format_type_ptr;
};
struct drm_mode_set_plane {
    uint32_t plane_id, crtc_id, fb_id, flags;
    int32_t crtc_x, crtc_y;
    uint32_t crtc_w, crtc_h;
    uint32_t src_x, src_y, src_h, src_w;    /* 16.16 */
};

/* What read() on the device gives: events, each a header and its body. */
struct drm_event { uint32_t type, length; };
#define DRM_EVENT_VBLANK        0x01
#define DRM_EVENT_FLIP_COMPLETE 0x02
struct drm_event_vblank {
    struct drm_event base;
    uint64_t user_data;
    uint32_t tv_sec, tv_usec, sequence, crtc_id;
};

/* DRM_IOCTL_WAIT_VBLANK: a request, answered in place. */
struct drm_wait_vblank_request { uint32_t type, sequence; uint64_t signal; };
struct drm_wait_vblank_reply { uint32_t type, sequence; int64_t tval_sec, tval_usec; };
union drm_wait_vblank { struct drm_wait_vblank_request request; struct drm_wait_vblank_reply reply; };
#define DRM_VBLANK_RELATIVE 0x1
#define DRM_VBLANK_EVENT    0x4000000

/* The sizes Linux has (checked against its headers). */
_Static_assert(sizeof(struct drm_version) == 64, "drm_version");
_Static_assert(sizeof(struct drm_mode_card_res) == 64, "card_res");
_Static_assert(sizeof(struct drm_mode_crtc) == 104, "crtc");
_Static_assert(sizeof(struct drm_mode_modeinfo) == 68, "modeinfo");
_Static_assert(sizeof(struct drm_mode_get_connector) == 80, "get_connector");
_Static_assert(sizeof(struct drm_mode_get_property) == 64, "get_property");
_Static_assert(sizeof(struct drm_mode_property_enum) == 40, "property_enum");
_Static_assert(sizeof(struct drm_mode_fb_cmd2) == 104, "fb_cmd2");
_Static_assert(sizeof(struct drm_mode_get_plane) == 32, "get_plane");
_Static_assert(sizeof(struct drm_mode_set_plane) == 48, "set_plane");
_Static_assert(sizeof(struct drm_mode_obj_get_properties) == 32, "obj_get_properties");
_Static_assert(sizeof(struct drm_mode_create_dumb) == 32, "create_dumb");
_Static_assert(sizeof(struct drm_event_vblank) == 32, "event_vblank");
_Static_assert(sizeof(union drm_wait_vblank) == 24, "wait_vblank");

#endif
