/*
 * glheaders: the OpenGL headers and import lists the Windows test programs
 * build against, from what user/w64/gl.c exports:
 *
 *   user/w64/test/inc/GL/gl.h, GL/glu.h   declarations and constants
 *   user/w64/test/opengl32.def, glu32.def  for llvm-dlltool's import libraries
 *   user/w64/gl32sig.h                   the 32-bit signatures (user/w64/gl32.c)
 *   user/w64/test/pe32/opengl32.def, glu32.def   the 32-bit import lists (stdcall
 *                                       names with their bytes)
 *
 *   glheaders [TREE]
 *
 * TREE is the top of the Ditto tree (the current folder by default).  The
 * constants are the ones gl.c knows (its enum, the values worked out by
 * the C compiler cc), plus GLU's.  Run it after adding a function to gl.c:
 * make build/host/glheaders && build/host/glheaders
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* the macros that make functions, and the arguments each one's function takes */
static const char *const MACROS[][2] = {
    {"VTX2", "T x, T y"},          {"VTX3", "T x, T y, T z"},    {"VTX4", "T x, T y, T z, T w"},
    {"VTXV", "const T *v"},        {"COL3", "T r, T g, T b"},    {"COL4", "T r, T g, T b, T a"},
    {"COL3V", "const T *v"},       {"COL4V", "const T *v"},      {"NRM", "T x, T y, T z"},
    {"NRMV", "const T *v"},        {"TC1", "T s"},               {"TC2", "T s, T t"},
    {"TC3", "T s, T t, T r"},      {"TC4", "T s, T t, T r, T q"}, {"TCV", "const T *v"},
    {"RP2", "T x, T y"},           {"RP3", "T x, T y, T z"},     {"RP4", "T x, T y, T z, T w"},
    {"RPV", "const T *v"},         {"RECT_", "T x1, T y1, T x2, T y2"}, {"RECTV", "const T *a, const T *b"},
};

static const struct {
    const char *name;
    int value;
} GLU_CONSTS[] = {
    {"GLU_SMOOTH", 100000},        {"GLU_FLAT", 100001},       {"GLU_NONE", 100002},
    {"GLU_POINT", 100010},         {"GLU_LINE", 100011},       {"GLU_FILL", 100012},
    {"GLU_SILHOUETTE", 100013},    {"GLU_OUTSIDE", 100020},    {"GLU_INSIDE", 100021},
    {"GLU_VERSION", 100800},       {"GLU_EXTENSIONS", 100801}, {"GLU_INVALID_ENUM", 100900},
    {"GLU_INVALID_VALUE", 100901}, {"GLU_OUT_OF_MEMORY", 100902},
};

/* every constant of OpenGL 1.1's gl.h (and the 1.2 BGR/BGRA and
   multitexture ones gl.c uses), without GL_; gl.c's own enum must agree
   with these */
static const char GL11[] =
    "FALSE 0 TRUE 1 NO_ERROR 0 NONE 0 ZERO 0 ONE 1\n"
    "BYTE 0x1400 UNSIGNED_BYTE 0x1401 SHORT 0x1402 UNSIGNED_SHORT 0x1403 INT 0x1404 UNSIGNED_INT 0x1405 FLOAT 0x1406\n"
    "2_BYTES 0x1407 3_BYTES 0x1408 4_BYTES 0x1409 DOUBLE 0x140A\n"
    "POINTS 0 LINES 1 LINE_LOOP 2 LINE_STRIP 3 TRIANGLES 4 TRIANGLE_STRIP 5 TRIANGLE_FAN 6 QUADS 7 QUAD_STRIP 8 "
    "POLYGON 9\n"
    "VERTEX_ARRAY 0x8074 NORMAL_ARRAY 0x8075 COLOR_ARRAY 0x8076 INDEX_ARRAY 0x8077 TEXTURE_COORD_ARRAY 0x8078\n"
    "EDGE_FLAG_ARRAY 0x8079 VERTEX_ARRAY_SIZE 0x807A VERTEX_ARRAY_TYPE 0x807B VERTEX_ARRAY_STRIDE 0x807C\n"
    "NORMAL_ARRAY_TYPE 0x807E NORMAL_ARRAY_STRIDE 0x807F COLOR_ARRAY_SIZE 0x8081 COLOR_ARRAY_TYPE 0x8082\n"
    "COLOR_ARRAY_STRIDE 0x8083 INDEX_ARRAY_TYPE 0x8085 INDEX_ARRAY_STRIDE 0x8086 TEXTURE_COORD_ARRAY_SIZE 0x8088\n"
    "TEXTURE_COORD_ARRAY_TYPE 0x8089 TEXTURE_COORD_ARRAY_STRIDE 0x808A EDGE_FLAG_ARRAY_STRIDE 0x808C\n"
    "VERTEX_ARRAY_POINTER 0x808E NORMAL_ARRAY_POINTER 0x808F COLOR_ARRAY_POINTER 0x8090 INDEX_ARRAY_POINTER 0x8091\n"
    "TEXTURE_COORD_ARRAY_POINTER 0x8092 EDGE_FLAG_ARRAY_POINTER 0x8093\n"
    "V2F 0x2A20 V3F 0x2A21 C4UB_V2F 0x2A22 C4UB_V3F 0x2A23 C3F_V3F 0x2A24 N3F_V3F 0x2A25 C4F_N3F_V3F 0x2A26\n"
    "T2F_V3F 0x2A27 T4F_V4F 0x2A28 T2F_C4UB_V3F 0x2A29 T2F_C3F_V3F 0x2A2A T2F_N3F_V3F 0x2A2B T2F_C4F_N3F_V3F 0x2A2C\n"
    "T4F_C4F_N3F_V4F 0x2A2D\n"
    "MATRIX_MODE 0x0BA0 MODELVIEW 0x1700 PROJECTION 0x1701 TEXTURE 0x1702\n"
    "POINT_SMOOTH 0x0B10 POINT_SIZE 0x0B11 POINT_SIZE_GRANULARITY 0x0B13 POINT_SIZE_RANGE 0x0B12\n"
    "LINE_SMOOTH 0x0B20 LINE_STIPPLE 0x0B24 LINE_STIPPLE_PATTERN 0x0B25 LINE_STIPPLE_REPEAT 0x0B26 LINE_WIDTH 0x0B21\n"
    "LINE_WIDTH_GRANULARITY 0x0B23 LINE_WIDTH_RANGE 0x0B22\n"
    "POINT 0x1B00 LINE 0x1B01 FILL 0x1B02 CW 0x0900 CCW 0x0901 FRONT 0x0404 BACK 0x0405 POLYGON_MODE 0x0B40\n"
    "POLYGON_SMOOTH 0x0B41 POLYGON_STIPPLE 0x0B42 EDGE_FLAG 0x0B43 CULL_FACE 0x0B44 CULL_FACE_MODE 0x0B45\n"
    "FRONT_FACE 0x0B46 POLYGON_OFFSET_FACTOR 0x8038 POLYGON_OFFSET_UNITS 0x2A00 POLYGON_OFFSET_POINT 0x2A01\n"
    "POLYGON_OFFSET_LINE 0x2A02 POLYGON_OFFSET_FILL 0x8037\n"
    "COMPILE 0x1300 COMPILE_AND_EXECUTE 0x1301 LIST_BASE 0x0B32 LIST_INDEX 0x0B33 LIST_MODE 0x0B30\n"
    "NEVER 0x0200 LESS 0x0201 EQUAL 0x0202 LEQUAL 0x0203 GREATER 0x0204 NOTEQUAL 0x0205 GEQUAL 0x0206 ALWAYS 0x0207\n"
    "DEPTH_TEST 0x0B71 DEPTH_BITS 0x0D56 DEPTH_CLEAR_VALUE 0x0B73 DEPTH_FUNC 0x0B74 DEPTH_RANGE 0x0B70\n"
    "DEPTH_WRITEMASK 0x0B72 DEPTH_COMPONENT 0x1902\n"
    "LIGHTING 0x0B50 LIGHT0 0x4000 LIGHT1 0x4001 LIGHT2 0x4002 LIGHT3 0x4003 LIGHT4 0x4004 LIGHT5 0x4005\n"
    "LIGHT6 0x4006 LIGHT7 0x4007 SPOT_EXPONENT 0x1205 SPOT_CUTOFF 0x1206 CONSTANT_ATTENUATION 0x1207\n"
    "LINEAR_ATTENUATION 0x1208 QUADRATIC_ATTENUATION 0x1209 AMBIENT 0x1200 DIFFUSE 0x1201 SPECULAR 0x1202\n"
    "SHININESS 0x1601 EMISSION 0x1600 POSITION 0x1203 SPOT_DIRECTION 0x1204 AMBIENT_AND_DIFFUSE 0x1602\n"
    "COLOR_INDEXES 0x1603 LIGHT_MODEL_TWO_SIDE 0x0B52 LIGHT_MODEL_LOCAL_VIEWER 0x0B51 LIGHT_MODEL_AMBIENT 0x0B53\n"
    "FRONT_AND_BACK 0x0408 SHADE_MODEL 0x0B54 FLAT 0x1D00 SMOOTH 0x1D01 COLOR_MATERIAL 0x0B57\n"
    "COLOR_MATERIAL_FACE 0x0B55 COLOR_MATERIAL_PARAMETER 0x0B56 NORMALIZE 0x0BA1\n"
    "CLIP_PLANE0 0x3000 CLIP_PLANE1 0x3001 CLIP_PLANE2 0x3002 CLIP_PLANE3 0x3003 CLIP_PLANE4 0x3004 CLIP_PLANE5 "
    "0x3005\n"
    "ACCUM_RED_BITS 0x0D58 ACCUM_GREEN_BITS 0x0D59 ACCUM_BLUE_BITS 0x0D5A ACCUM_ALPHA_BITS 0x0D5B\n"
    "ACCUM_CLEAR_VALUE 0x0B80 ACCUM 0x0100 ADD 0x0104 LOAD 0x0101 MULT 0x0103 RETURN 0x0102\n"
    "ALPHA_TEST 0x0BC0 ALPHA_TEST_REF 0x0BC2 ALPHA_TEST_FUNC 0x0BC1\n"
    "BLEND 0x0BE2 BLEND_SRC 0x0BE1 BLEND_DST 0x0BE0 SRC_COLOR 0x0300 ONE_MINUS_SRC_COLOR 0x0301 SRC_ALPHA 0x0302\n"
    "ONE_MINUS_SRC_ALPHA 0x0303 DST_ALPHA 0x0304 ONE_MINUS_DST_ALPHA 0x0305 DST_COLOR 0x0306\n"
    "ONE_MINUS_DST_COLOR 0x0307 SRC_ALPHA_SATURATE 0x0308\n"
    "FEEDBACK 0x1C01 RENDER 0x1C00 SELECT 0x1C02\n"
    "2D 0x0600 3D 0x0601 3D_COLOR 0x0602 3D_COLOR_TEXTURE 0x0603 4D_COLOR_TEXTURE 0x0604 POINT_TOKEN 0x0701\n"
    "LINE_TOKEN 0x0702 LINE_RESET_TOKEN 0x0707 POLYGON_TOKEN 0x0703 BITMAP_TOKEN 0x0704 DRAW_PIXEL_TOKEN 0x0705\n"
    "COPY_PIXEL_TOKEN 0x0706 PASS_THROUGH_TOKEN 0x0700 FEEDBACK_BUFFER_POINTER 0x0DF0 FEEDBACK_BUFFER_SIZE 0x0DF1\n"
    "FEEDBACK_BUFFER_TYPE 0x0DF2 SELECTION_BUFFER_POINTER 0x0DF3 SELECTION_BUFFER_SIZE 0x0DF4\n"
    "FOG 0x0B60 FOG_MODE 0x0B65 FOG_DENSITY 0x0B62 FOG_COLOR 0x0B66 FOG_INDEX 0x0B61 FOG_START 0x0B63 FOG_END "
    "0x0B64\n"
    "LINEAR 0x2601 EXP 0x0800 EXP2 0x0801\n"
    "LOGIC_OP 0x0BF1 INDEX_LOGIC_OP 0x0BF1 COLOR_LOGIC_OP 0x0BF2 LOGIC_OP_MODE 0x0BF0 CLEAR 0x1500 SET 0x150F\n"
    "COPY 0x1503 COPY_INVERTED 0x150C NOOP 0x1505 INVERT 0x150A AND 0x1501 NAND 0x150E OR 0x1507 NOR 0x1508\n"
    "XOR 0x1506 EQUIV 0x1509 AND_REVERSE 0x1502 AND_INVERTED 0x1504 OR_REVERSE 0x150B OR_INVERTED 0x150D\n"
    "STENCIL_BITS 0x0D57 STENCIL_TEST 0x0B90 STENCIL_CLEAR_VALUE 0x0B91 STENCIL_FUNC 0x0B92 STENCIL_VALUE_MASK "
    "0x0B93\n"
    "STENCIL_FAIL 0x0B94 STENCIL_PASS_DEPTH_FAIL 0x0B95 STENCIL_PASS_DEPTH_PASS 0x0B96 STENCIL_REF 0x0B97\n"
    "STENCIL_WRITEMASK 0x0B98 STENCIL_INDEX 0x1901 KEEP 0x1E00 REPLACE 0x1E01 INCR 0x1E02 DECR 0x1E03\n"
    "LEFT 0x0406 RIGHT 0x0407 FRONT_LEFT 0x0400 FRONT_RIGHT 0x0401 BACK_LEFT 0x0402 BACK_RIGHT 0x0403\n"
    "AUX0 0x0409 AUX1 0x040A AUX2 0x040B AUX3 0x040C COLOR_INDEX 0x1900 RED 0x1903 GREEN 0x1904 BLUE 0x1905\n"
    "ALPHA 0x1906 LUMINANCE 0x1909 LUMINANCE_ALPHA 0x190A ALPHA_BITS 0x0D55 RED_BITS 0x0D52 GREEN_BITS 0x0D53\n"
    "BLUE_BITS 0x0D54 INDEX_BITS 0x0D51 SUBPIXEL_BITS 0x0D50 AUX_BUFFERS 0x0C00 READ_BUFFER 0x0C02\n"
    "DRAW_BUFFER 0x0C01 DOUBLEBUFFER 0x0C32 STEREO 0x0C33 BITMAP 0x1A00 COLOR 0x1800 DEPTH 0x1801 STENCIL 0x1802\n"
    "DITHER 0x0BD0 RGB 0x1907 RGBA 0x1908\n"
    "MAX_LIST_NESTING 0x0B31 MAX_ATTRIB_STACK_DEPTH 0x0D35 MAX_MODELVIEW_STACK_DEPTH 0x0D36\n"
    "MAX_NAME_STACK_DEPTH 0x0D37 MAX_PROJECTION_STACK_DEPTH 0x0D38 MAX_TEXTURE_STACK_DEPTH 0x0D39\n"
    "MAX_EVAL_ORDER 0x0D30 MAX_LIGHTS 0x0D31 MAX_CLIP_PLANES 0x0D32 MAX_TEXTURE_SIZE 0x0D33\n"
    "MAX_PIXEL_MAP_TABLE 0x0D34 MAX_VIEWPORT_DIMS 0x0D3A MAX_CLIENT_ATTRIB_STACK_DEPTH 0x0D3B\n"
    "ATTRIB_STACK_DEPTH 0x0BB0 CLIENT_ATTRIB_STACK_DEPTH 0x0BB1 COLOR_CLEAR_VALUE 0x0C22 COLOR_WRITEMASK 0x0C23\n"
    "CURRENT_INDEX 0x0B01 CURRENT_COLOR 0x0B00 CURRENT_NORMAL 0x0B02 CURRENT_RASTER_COLOR 0x0B04\n"
    "CURRENT_RASTER_DISTANCE 0x0B09 CURRENT_RASTER_INDEX 0x0B05 CURRENT_RASTER_POSITION 0x0B07\n"
    "CURRENT_RASTER_TEXTURE_COORDS 0x0B06 CURRENT_RASTER_POSITION_VALID 0x0B08 CURRENT_TEXTURE_COORDS 0x0B03\n"
    "INDEX_CLEAR_VALUE 0x0C20 INDEX_MODE 0x0C30 INDEX_WRITEMASK 0x0C21 MODELVIEW_MATRIX 0x0BA6\n"
    "MODELVIEW_STACK_DEPTH 0x0BA3 NAME_STACK_DEPTH 0x0D70 PROJECTION_MATRIX 0x0BA7 PROJECTION_STACK_DEPTH 0x0BA4\n"
    "RENDER_MODE 0x0C40 RGBA_MODE 0x0C31 TEXTURE_MATRIX 0x0BA8 TEXTURE_STACK_DEPTH 0x0BA5 VIEWPORT 0x0BA2\n"
    "AUTO_NORMAL 0x0D80 MAP1_COLOR_4 0x0D90 MAP1_INDEX 0x0D91 MAP1_NORMAL 0x0D92 MAP1_TEXTURE_COORD_1 0x0D93\n"
    "MAP1_TEXTURE_COORD_2 0x0D94 MAP1_TEXTURE_COORD_3 0x0D95 MAP1_TEXTURE_COORD_4 0x0D96 MAP1_VERTEX_3 0x0D97\n"
    "MAP1_VERTEX_4 0x0D98 MAP2_COLOR_4 0x0DB0 MAP2_INDEX 0x0DB1 MAP2_NORMAL 0x0DB2 MAP2_TEXTURE_COORD_1 0x0DB3\n"
    "MAP2_TEXTURE_COORD_2 0x0DB4 MAP2_TEXTURE_COORD_3 0x0DB5 MAP2_TEXTURE_COORD_4 0x0DB6 MAP2_VERTEX_3 0x0DB7\n"
    "MAP2_VERTEX_4 0x0DB8 MAP1_GRID_DOMAIN 0x0DD0 MAP1_GRID_SEGMENTS 0x0DD1 MAP2_GRID_DOMAIN 0x0DD2\n"
    "MAP2_GRID_SEGMENTS 0x0DD3 COEFF 0x0A00 ORDER 0x0A01 DOMAIN 0x0A02\n"
    "PERSPECTIVE_CORRECTION_HINT 0x0C50 POINT_SMOOTH_HINT 0x0C51 LINE_SMOOTH_HINT 0x0C52 POLYGON_SMOOTH_HINT 0x0C53\n"
    "FOG_HINT 0x0C54 DONT_CARE 0x1100 FASTEST 0x1101 NICEST 0x1102\n"
    "SCISSOR_BOX 0x0C10 SCISSOR_TEST 0x0C11\n"
    "MAP_COLOR 0x0D10 MAP_STENCIL 0x0D11 INDEX_SHIFT 0x0D12 INDEX_OFFSET 0x0D13 RED_SCALE 0x0D14 RED_BIAS 0x0D15\n"
    "GREEN_SCALE 0x0D18 GREEN_BIAS 0x0D19 BLUE_SCALE 0x0D1A BLUE_BIAS 0x0D1B ALPHA_SCALE 0x0D1C ALPHA_BIAS 0x0D1D\n"
    "DEPTH_SCALE 0x0D1E DEPTH_BIAS 0x0D1F PIXEL_MAP_S_TO_S_SIZE 0x0CB1 PIXEL_MAP_I_TO_I_SIZE 0x0CB0\n"
    "PIXEL_MAP_I_TO_R_SIZE 0x0CB2 PIXEL_MAP_I_TO_G_SIZE 0x0CB3 PIXEL_MAP_I_TO_B_SIZE 0x0CB4 PIXEL_MAP_I_TO_A_SIZE "
    "0x0CB5\n"
    "PIXEL_MAP_R_TO_R_SIZE 0x0CB6 PIXEL_MAP_G_TO_G_SIZE 0x0CB7 PIXEL_MAP_B_TO_B_SIZE 0x0CB8 PIXEL_MAP_A_TO_A_SIZE "
    "0x0CB9\n"
    "PIXEL_MAP_S_TO_S 0x0C71 PIXEL_MAP_I_TO_I 0x0C70 PIXEL_MAP_I_TO_R 0x0C72 PIXEL_MAP_I_TO_G 0x0C73\n"
    "PIXEL_MAP_I_TO_B 0x0C74 PIXEL_MAP_I_TO_A 0x0C75 PIXEL_MAP_R_TO_R 0x0C76 PIXEL_MAP_G_TO_G 0x0C77\n"
    "PIXEL_MAP_B_TO_B 0x0C78 PIXEL_MAP_A_TO_A 0x0C79 PACK_ALIGNMENT 0x0D05 PACK_LSB_FIRST 0x0D01 PACK_ROW_LENGTH "
    "0x0D02\n"
    "PACK_SKIP_PIXELS 0x0D04 PACK_SKIP_ROWS 0x0D03 PACK_SWAP_BYTES 0x0D00 UNPACK_ALIGNMENT 0x0CF5\n"
    "UNPACK_LSB_FIRST 0x0CF1 UNPACK_ROW_LENGTH 0x0CF2 UNPACK_SKIP_PIXELS 0x0CF4 UNPACK_SKIP_ROWS 0x0CF3\n"
    "UNPACK_SWAP_BYTES 0x0CF0 ZOOM_X 0x0D16 ZOOM_Y 0x0D17\n"
    "TEXTURE_ENV 0x2300 TEXTURE_ENV_MODE 0x2200 TEXTURE_1D 0x0DE0 TEXTURE_2D 0x0DE1 TEXTURE_WRAP_S 0x2802\n"
    "TEXTURE_WRAP_T 0x2803 TEXTURE_MAG_FILTER 0x2800 TEXTURE_MIN_FILTER 0x2801 TEXTURE_ENV_COLOR 0x2201\n"
    "TEXTURE_GEN_S 0x0C60 TEXTURE_GEN_T 0x0C61 TEXTURE_GEN_R 0x0C62 TEXTURE_GEN_Q 0x0C63 TEXTURE_GEN_MODE 0x2500\n"
    "TEXTURE_BORDER_COLOR 0x1004 TEXTURE_WIDTH 0x1000 TEXTURE_HEIGHT 0x1001 TEXTURE_BORDER 0x1005\n"
    "TEXTURE_COMPONENTS 0x1003 TEXTURE_RED_SIZE 0x805C TEXTURE_GREEN_SIZE 0x805D TEXTURE_BLUE_SIZE 0x805E\n"
    "TEXTURE_ALPHA_SIZE 0x805F TEXTURE_LUMINANCE_SIZE 0x8060 TEXTURE_INTENSITY_SIZE 0x8061\n"
    "NEAREST_MIPMAP_NEAREST 0x2700 NEAREST_MIPMAP_LINEAR 0x2702 LINEAR_MIPMAP_NEAREST 0x2701\n"
    "LINEAR_MIPMAP_LINEAR 0x2703 OBJECT_LINEAR 0x2401 OBJECT_PLANE 0x2501 EYE_LINEAR 0x2400 EYE_PLANE 0x2502\n"
    "SPHERE_MAP 0x2402 DECAL 0x2101 MODULATE 0x2100 NEAREST 0x2600 REPEAT 0x2901 CLAMP 0x2900 S 0x2000 T 0x2001\n"
    "R 0x2002 Q 0x2003\n"
    "VENDOR 0x1F00 RENDERER 0x1F01 VERSION 0x1F02 EXTENSIONS 0x1F03\n"
    "INVALID_ENUM 0x0500 INVALID_VALUE 0x0501 INVALID_OPERATION 0x0502 STACK_OVERFLOW 0x0503\n"
    "STACK_UNDERFLOW 0x0504 OUT_OF_MEMORY 0x0505\n"
    "CURRENT_BIT 0x1 POINT_BIT 0x2 LINE_BIT 0x4 POLYGON_BIT 0x8 POLYGON_STIPPLE_BIT 0x10 PIXEL_MODE_BIT 0x20\n"
    "LIGHTING_BIT 0x40 FOG_BIT 0x80 DEPTH_BUFFER_BIT 0x100 ACCUM_BUFFER_BIT 0x200 STENCIL_BUFFER_BIT 0x400\n"
    "VIEWPORT_BIT 0x800 TRANSFORM_BIT 0x1000 ENABLE_BIT 0x2000 COLOR_BUFFER_BIT 0x4000 HINT_BIT 0x8000\n"
    "EVAL_BIT 0x10000 LIST_BIT 0x20000 TEXTURE_BIT 0x40000 SCISSOR_BIT 0x80000 ALL_ATTRIB_BITS 0xFFFFFFFF\n"
    "TEXTURE_PRIORITY 0x8066 TEXTURE_RESIDENT 0x8067 TEXTURE_BINDING_1D 0x8068 TEXTURE_BINDING_2D 0x8069\n"
    "TEXTURE_INTERNAL_FORMAT 0x1003 PROXY_TEXTURE_1D 0x8063 PROXY_TEXTURE_2D 0x8064\n"
    "ALPHA4 0x803B ALPHA8 0x803C ALPHA12 0x803D ALPHA16 0x803E LUMINANCE4 0x803F LUMINANCE8 0x8040\n"
    "LUMINANCE12 0x8041 LUMINANCE16 0x8042 LUMINANCE4_ALPHA4 0x8043 LUMINANCE6_ALPHA2 0x8044\n"
    "LUMINANCE8_ALPHA8 0x8045 LUMINANCE12_ALPHA4 0x8046 LUMINANCE12_ALPHA12 0x8047 LUMINANCE16_ALPHA16 0x8048\n"
    "INTENSITY 0x8049 INTENSITY4 0x804A INTENSITY8 0x804B INTENSITY12 0x804C INTENSITY16 0x804D R3_G3_B2 0x2A10\n"
    "RGB4 0x804F RGB5 0x8050 RGB8 0x8051 RGB10 0x8052 RGB12 0x8053 RGB16 0x8054 RGBA2 0x8055 RGBA4 0x8056\n"
    "RGB5_A1 0x8057 RGBA8 0x8058 RGB10_A2 0x8059 RGBA12 0x805A RGBA16 0x805B\n"
    "CLIENT_PIXEL_STORE_BIT 0x1 CLIENT_VERTEX_ARRAY_BIT 0x2 CLIENT_ALL_ATTRIB_BITS 0xFFFFFFFF\n"
    "BGR_EXT 0x80E0 BGRA_EXT 0x80E1 BGR 0x80E0 BGRA 0x80E1\n";

/* ---- lists of strings ---- */

struct strs {
    char **v;
    size_t n;
};

static void push(struct strs *l, char *s)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = s;
}

static bool has_str(const struct strs *l, const char *s)
{
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s)) return true;
    return false;
}

static bool is_word(int c) { return isalnum(c) || c == '_'; }
static bool is_space(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

/* s with every from replaced by to, a new string */
static char *replace(const char *s, const char *from, const char *to)
{
    struct buf b = {0};
    buf_reserve(&b, 1);
    size_t n = strlen(from);
    for (const char *p = s; *p;) {
        if (!strncmp(p, from, n)) {
            buf_adds(&b, to);
            p += n;
        } else {
            buf_addc(&b, *p++);
        }
    }
    return (char *)b.data;
}

/* white space runs as one blank, none at the ends */
static char *squeeze(const char *s, size_t n)
{
    struct buf b = {0};
    buf_reserve(&b, 1);
    bool gap = false;
    for (size_t i = 0; i < n; i++) {
        if (is_space((unsigned char)s[i])) {
            gap = b.len > 0;
            continue;
        }
        if (gap) buf_addc(&b, ' ');
        gap = false;
        buf_addc(&b, s[i]);
    }
    return (char *)b.data;
}

/* ---- what gl.c exports ---- */

/* At a line that starts "WINAPI": the return type and the function
   PREFIX_NAME(ARGS) after it; false when the line holds none. */
static bool winapi_at(const char *line, const char *prefix, char **decl, const char **end)
{
    const char *p = line + 6;
    if (!is_space((unsigned char)*p)) return false;
    while (is_space((unsigned char)*p)) p++;
    size_t pn = strlen(prefix);
    for (const char *q = p; *q && *q != '('; q++) {
        if (q > p && is_word((unsigned char)q[-1])) continue;
        if (strncmp(q, prefix, pn) || q[pn] != '_') continue;
        const char *name = q + pn + 1, *ne = name;
        while (is_word((unsigned char)*ne)) ne++;
        if (ne == name) continue;
        const char *a = ne;
        while (is_space((unsigned char)*a)) a++;
        if (*a != '(') continue;
        const char *ae = strchr(a + 1, ')');
        if (!ae) return false;
        char *ret = squeeze(p, q - p), *args = squeeze(a + 1, ae - a - 1);
        *decl = xasprintf("%s APIENTRY %.*s(%s);", ret, (int)(ne - name), name, *args ? args : "void");
        free(ret), free(args);
        *end = ae + 1;
        return true;
    }
    return false;
}

static struct strs functions(const char *text, const char *prefix)
{
    struct strs out = {0};
    size_t pn = strlen(prefix);
    /* functions written out */
    for (const char *p = text; p && *p;) {
        const char *end = NULL;
        char *decl;
        if (!strncmp(p, "WINAPI", 6) && winapi_at(p, prefix, &decl, &end)) push(&out, decl);
        const char *from = end ? end : p;
        const char *nl = strchr(from, '\n');
        p = nl ? nl + 1 : NULL;
        /* a match ending mid-line leaves the next one to a later line */
    }
    /* and the ones the macros make: MACRO(PREFIX_NAME, TYPE */
    for (const char *p = text; p && *p;) {
        if (*p >= 'A' && *p <= 'Z') {
            const char *m = p;
            while ((*m >= 'A' && *m <= 'Z') || (*m >= '0' && *m <= '9') || *m == '_') m++;
            if (*m == '(' && !strncmp(m + 1, prefix, pn) && m[1 + pn] == '_') {
                const char *name = m + 2 + pn, *ne = name;
                while (is_word((unsigned char)*ne)) ne++;
                if (ne > name && *ne == ',') {
                    const char *t = ne + 1;
                    while (is_space((unsigned char)*t)) t++;
                    const char *te = t;
                    while (is_word((unsigned char)*te)) te++;
                    if (te > t)
                        for (size_t i = 0; i < sizeof MACROS / sizeof MACROS[0]; i++)
                            if (strlen(MACROS[i][0]) == (size_t)(m - p) && !strncmp(MACROS[i][0], p, m - p)) {
                                char *tt = xasprintf("%.*s ", (int)(te - t), t);
                                char *args = replace(MACROS[i][1], "T ", tt);
                                push(&out, xasprintf("void APIENTRY %.*s(%s);", (int)(ne - name), name, args));
                                free(tt), free(args);
                            }
                }
            }
        }
        const char *nl = strchr(p, '\n');
        p = nl ? nl + 1 : NULL;
    }
    return out;
}

struct consts {
    struct strs names;
    unsigned long *values;
};

/* gl.c's enum, its values worked out by a C compiler */
static struct consts constants(const char *text)
{
    const char *start = strstr(text, "/* ---- constants ---- */\nenum {");
    if (!start) die("gl.c has no constants enum");
    start += strlen("/* ---- constants ---- */\nenum {");
    const char *end = strstr(start, "\n};");
    if (!end) die("gl.c's constants enum does not end");
    char *body = xstrndup(start, end - start);
    struct consts c = {{0}, NULL};
    for (const char *p = body; *p; p++) {
        if (strncmp(p, "GL_", 3) || (p > body && is_word((unsigned char)p[-1]))) continue;
        const char *e = p + 3;
        while (is_word((unsigned char)*e)) e++;
        char *n = xstrndup(p, e - p);
        if (!has_str(&c.names, n)) push(&c.names, n);
        else free(n);
        p = e - 1;
    }
    char tmpl[] = "/tmp/glheaders.XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) die_errno("mkdtemp");
    char *src = xasprintf("%s/c.c", dir), *exe = xasprintf("%s/c", dir);
    struct buf prog = {0};
    buf_printf(&prog, "#include <stdio.h>\nenum {%s\n};\nint main(void) {\n", body);
    for (size_t i = 0; i < c.names.n; i++)
        buf_printf(&prog, "    printf(\"%s 0x%%X\\n\", (unsigned)%s);\n", c.names.v[i], c.names.v[i]);
    buf_adds(&prog, "    return 0;\n}\n");
    write_file(src, prog.data, prog.len);
    char *cmd = xasprintf("cc -w '%s' -o '%s'", src, exe);
    int st = system(cmd);
    if (st == -1 || !WIFEXITED(st) || WEXITSTATUS(st)) die("cc failed on the constants");
    FILE *f = popen(exe, "r");
    if (!f) die_errno("%s", exe);
    c.values = xcalloc(c.names.n + 1, sizeof *c.values);
    char name[256];
    unsigned long v;
    for (size_t i = 0; i < c.names.n; i++) {
        if (fscanf(f, "%255s %lx", name, &v) != 2 || strcmp(name, c.names.v[i])) die("the constants program went wrong");
        c.values[i] = v;
    }
    pclose(f);
    unlink(src), unlink(exe), rmdir(dir);
    free(src), free(exe), free(cmd), free(body);
    buf_free(&prog);
    return c;
}

static void write_lines(const char *path, const struct strs *l)
{
    struct buf b = {0};
    for (size_t i = 0; i < l->n; i++) buf_printf(&b, "%s%s", i ? "\n" : "", l->v[i]);
    write_file(path, b.data, b.len);
    buf_free(&b);
}

/* the NAME of "... APIENTRY NAME(" */
static char *decl_name(const char *d)
{
    const char *p = strstr(d, "APIENTRY ");
    if (!p) die("no name in %s", d);
    p += 9;
    const char *e = p;
    while (is_word((unsigned char)*e)) e++;
    return xstrndup(p, e - p);
}

static void write_def(const char *path, const char *dll, const struct strs *decls)
{
    struct strs names = {0};
    for (size_t i = 0; i < decls->n; i++) push(&names, decl_name(decls->v[i]));
    if (names.n) qsort(names.v, names.n, sizeof *names.v, cmp_strp);
    struct buf b = {0};
    buf_printf(&b, "LIBRARY %s.dll\nEXPORTS\n", dll);
    for (size_t i = 0; i < names.n; i++) buf_printf(&b, "%s\n", names.v[i]);
    write_file(path, b.data, b.len);
    buf_free(&b);
}

/* the glu.h form of a declaration: GLUquadric for the quadrics */
static char *glu_decl(const char *d)
{
    char *s = replace(d, "HANDLE", "void *");
    if (!strncmp(s, "void * APIENTRY gluNewQuadric", 29) || !strncmp(s, "void *APIENTRY gluNewQuadric", 28)) {
        const char *rest = strstr(s, "APIENTRY gluNewQuadric") + strlen("APIENTRY gluNewQuadric");
        char *t = xasprintf("GLUquadric *APIENTRY gluNewQuadric%s", rest);
        free(s);
        s = t;
    }
    /* "(void *q" and "(void *qv" as whole words */
    struct buf b = {0};
    buf_reserve(&b, 1);
    for (const char *p = s; *p;) {
        if (!strncmp(p, "(void *q", 8)) {
            size_t k = 8 + (p[8] == 'v');
            if (!is_word((unsigned char)p[k])) {
                buf_adds(&b, "(GLUquadric *");
                buf_add(&b, p + 7, k - 7);
                p += k;
                continue;
            }
        }
        buf_addc(&b, *p++);
    }
    free(s);
    return (char *)b.data;
}

/* ---- for 32-bit programs: pe32.c's signatures, and the import lists ----
 *
 * A function's signature has a letter for each argument: u and i for
 * 32-bit values (zero- and sign-extended), f and d for float and double
 * (d takes two stack slots), p for a pointer and h for a handle. */

/* the letter of one argument, as written in gl.c ("const GLfloat *v") */
static char arg_letter(const char *arg, const char *decl)
{
    if (strchr(arg, '*')) return 'p';
    while (!strncmp(arg, "const ", 6)) arg += 6;
    size_t n = 0;
    while (is_word((unsigned char)arg[n])) n++;
    static const char *const kinds[][2] = {
        {"u", "GLenum GLbitfield GLuint GLubyte GLboolean GLushort DWORD UINT BOOL"},
        {"i", "GLint GLsizei GLshort GLbyte int ptrdiff_t"},
        {"f", "GLfloat GLclampf float FLOAT"},
        {"d", "GLdouble GLclampd double"},
        {"h", "HANDLE"},
    };
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++)
        for (const char *w = kinds[k][1]; *w;) {
            size_t wn = strcspn(w, " ");
            if (wn == n && !strncmp(w, arg, n)) return kinds[k][0][0];
            w += wn + (w[wn] == ' ');
        }
    die("%s: no 32-bit letter for the argument \"%s\"", decl, arg);
    return 0;
}

/* "RET APIENTRY NAME(ARGS);": its signature, and what it returns: 1 a
 * pointer (or a handle), which a 32-bit program cannot be given as is, 2
 * nothing (void), 0 a value */
static char *signature(const char *decl, int *ret, int *bytes)
{
    const char *a = strchr(decl, '('), *e = strrchr(decl, ')');
    if (!a || !e) die("no arguments in %s", decl);
    const char *r = strstr(decl, " APIENTRY");
    *ret = (r && memchr(decl, '*', r - decl)) || !strncmp(decl, "HANDLE ", 7) ? 1 : !strncmp(decl, "void ", 5) ? 2 : 0;
    struct buf b = {0};
    buf_reserve(&b, 1);
    *bytes = 0;
    char *args = xstrndup(a + 1, e - a - 1);
    if (strcmp(args, "void")) {
        for (char *p = args; *p;) {
            size_t n = strcspn(p, ",");
            char *one = squeeze(p, n);
            char c = arg_letter(one, decl);
            buf_addc(&b, c);
            *bytes += c == 'd' ? 8 : 4;
            free(one);
            p += n + (p[n] == ',');
        }
    }
    free(args);
    return (char *)b.data;
}

/* gl.c's macros that write ext_ functions (MTC, SEC3, WPOS), expanded
 * where they are used: the text of every ext_ function they make */
static char *expand_ext_macros(const char *text)
{
    struct buf out = {0};
    buf_reserve(&out, 1);
    for (const char *p = text; p && *p;) {
        const char *nl = strchr(p, '\n');
        if (!strncmp(p, "#define ", 8)) {
            const char *name = p + 8, *ne = name;
            while (is_word((unsigned char)*ne)) ne++;
            /* the whole definition, its continued lines joined */
            struct buf def = {0};
            buf_reserve(&def, 1);
            const char *q = p;
            for (;;) {
                const char *le = strchr(q, '\n');
                if (!le) le = q + strlen(q);
                const char *back = le;
                while (back > q && is_space((unsigned char)back[-1])) back--;
                bool more = back > q && back[-1] == '\\';
                buf_add(&def, q, (more ? back - 1 : le) - q);
                buf_addc(&def, ' ');
                q = *le ? le + 1 : le;
                if (!more || !*q) break;
            }
            nl = q > p ? q - 1 : nl;
            const char *body = (const char *)def.data;
            if (*ne == '(' && strstr(body, "static WINAPI") && strstr(body, "ext_")) {
                const char *pe = strchr(ne, ')');
                char *params = xstrndup(ne + 1, pe - ne - 1);
                char *mname = xstrndup(name, ne - name);
                const char *mbody = strchr(body, ')') + 1;
                /* each use: "NAME(arg, arg)" at the start of a line */
                size_t ml = strlen(mname);
                for (const char *u = text; (u = strstr(u, mname));) {
                    if ((u == text || u[-1] == '\n') && u[ml] == '(') {
                        const char *ue = strchr(u, ')');
                        char *uargs = xstrndup(u + ml + 1, ue - u - ml - 1);
                        char *s = xstrdup(mbody);
                        char *ps = xstrdup(params), *as = xstrdup(uargs), *sp = NULL, *sa = NULL;
                        for (char *pn = strtok_r(ps, ", ", &sp), *an = strtok_r(as, ", ", &sa); pn && an;
                             pn = strtok_r(NULL, ", ", &sp), an = strtok_r(NULL, ", ", &sa)) {
                            /* the parameter as a whole word */
                            struct buf t = {0};
                            buf_reserve(&t, 1);
                            size_t pl = strlen(pn);
                            for (const char *c = s; *c;) {
                                if (!strncmp(c, pn, pl) && (c == s || !is_word((unsigned char)c[-1])) &&
                                    !is_word((unsigned char)c[pl])) {
                                    buf_adds(&t, an);
                                    c += pl;
                                } else buf_addc(&t, *c++);
                            }
                            free(s);
                            s = (char *)t.data;
                        }
                        char *joined = replace(s, "##", ""), *lines = replace(joined, "static WINAPI", "\nstatic WINAPI");
                        buf_adds(&out, lines);
                        buf_addc(&out, '\n');
                        free(joined), free(lines), free(s), free(ps), free(as), free(uargs);
                    }
                    u += ml;
                }
                free(params), free(mname);
            }
            buf_free(&def);
        }
        p = nl ? nl + 1 : NULL;
    }
    return (char *)out.data;
}

/* the ext_ functions gl.c writes out, and those its macros make */
static struct strs ext_functions(const char *text)
{
    struct strs out = {0};
    char *more = expand_ext_macros(text);
    const char *texts[] = {text, more};
    for (int k = 0; k < 2; k++)
        for (const char *p = texts[k]; p && *p;) {
            const char *end = NULL;
            char *decl;
            if (!strncmp(p, "static WINAPI", 13) && winapi_at(p + 7, "ext", &decl, &end)) push(&out, decl);
            const char *nl = strchr(end ? end : p, '\n');
            p = nl ? nl + 1 : NULL;
        }
    free(more);
    return out;
}

struct sig32 {
    char *name, *sig;
    int ret;
    int bytes;
};

static int cmp_sig32(const void *a, const void *b)
{
    return strcmp(((const struct sig32 *)a)->name, ((const struct sig32 *)b)->name);
}

static struct sig32 *signatures(const struct strs *decls, size_t *n)
{
    struct sig32 *s = xcalloc(decls->n + 1, sizeof *s);
    *n = 0;
    for (size_t i = 0; i < decls->n; i++) {
        char *name = decl_name(decls->v[i]);
        bool dup = false;
        for (size_t k = 0; k < *n && !dup; k++) dup = !strcmp(s[k].name, name);
        if (dup) {
            free(name);
            continue;
        }
        s[*n].name = name;
        s[*n].sig = signature(decls->v[i], &s[*n].ret, &s[*n].bytes);
        (*n)++;
    }
    qsort(s, *n, sizeof *s, cmp_sig32);
    return s;
}

/* the import list of a 32-bit DLL: stdcall names carry their bytes */
static void write_def32(const char *path, const char *dll, const struct sig32 *s, size_t n)
{
    struct buf b = {0};
    buf_printf(&b, "LIBRARY %s.dll\nEXPORTS\n", dll);
    for (size_t i = 0; i < n; i++) buf_printf(&b, "%s@%d\n", s[i].name, s[i].bytes);
    write_file(path, b.data, b.len);
    buf_free(&b);
}

int main(int argc, char **argv)
{
    tool_name = "glheaders";
    const char *root = argc > 1 ? argv[1] : ".";
    char *gl_c = xasprintf("%s/user/w64/gl.c", root);
    size_t n;
    char *text = (char *)read_file(gl_c, &n);
    struct strs gl = functions(text, "opengl32"), glu = functions(text, "glu32");
    struct consts consts = constants(text);

    /* OpenGL 1.1's names and values */
    struct strs extra_names = {0};
    unsigned long *extra_values = NULL;
    size_t nextra = 0;
    {
        char *copy = xstrdup(GL11), *save = NULL;
        for (char *w = strtok_r(copy, " \n", &save); w; w = strtok_r(NULL, " \n", &save)) {
            char *v = strtok_r(NULL, " \n", &save);
            if (!v) die("GL11 is odd");
            push(&extra_names, xasprintf("GL_%s", w));
            extra_values = xrealloc(extra_values, (nextra + 1) * sizeof *extra_values);
            extra_values[nextra++] = strtoul(v, NULL, 0);
        }
        free(copy);
    }
    for (size_t i = 0; i < nextra; i++)
        for (size_t k = 0; k < consts.names.n; k++)
            if (!strcmp(consts.names.v[k], extra_names.v[i]) && consts.values[k] != extra_values[i])
                fprintf(stderr, "glheaders: gl.c has %s = 0x%lX, OpenGL says 0x%lX\n", extra_names.v[i],
                        consts.values[k], extra_values[i]);

    static const char head[] = "/* Generated by tools/glheaders.c from user/w64/gl.c: what Ditto's\n"
                               " * opengl32.dll %s.  SPDX-License-Identifier: MIT */\n";
    struct strs h = {0};
    push(&h, xasprintf(head, "has"));
    static const char *const types[] = {
        "#ifndef DITTO_GL_H", "#define DITTO_GL_H", "#ifndef APIENTRY", "#if defined(_M_IX86) || defined(__i386__)",
        "#define APIENTRY __stdcall", "#else", "#define APIENTRY", "#endif", "#endif",
        "typedef unsigned int GLenum, GLbitfield, GLuint;", "typedef int GLint, GLsizei;",
        "typedef float GLfloat, GLclampf;", "typedef double GLdouble, GLclampd;",
        "typedef unsigned char GLubyte, GLboolean;", "typedef signed char GLbyte;", "typedef short GLshort;",
        "typedef unsigned short GLushort;", "typedef void GLvoid;", "",
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) push(&h, xstrdup(types[i]));
    for (size_t i = 0; i < consts.names.n; i++) push(&h, xasprintf("#define %s 0x%lX", consts.names.v[i], consts.values[i]));
    struct strs seen = {0};
    for (size_t i = 0; i < consts.names.n; i++) push(&seen, consts.names.v[i]);
    for (size_t i = 0; i < nextra; i++)
        if (!has_str(&seen, extra_names.v[i])) {
            push(&seen, extra_names.v[i]);
            push(&h, xasprintf("#define %s 0x%lX", extra_names.v[i], extra_values[i]));
        }
    push(&h, xstrdup(""));
    for (size_t i = 0; i < gl.n; i++)
        if (!strstr(gl.v[i], "APIENTRY wgl")) push(&h, xstrdup(gl.v[i]));
    push(&h, xstrdup(""));
    push(&h, xstrdup("/* wgl: contexts on a window's DC (opengl32.dll; wingdi.h on Windows) */"));
    push(&h, xstrdup("#ifndef DITTO_NO_WGL"));
    push(&h, xstrdup("typedef void *HGLRC;"));
    for (size_t i = 0; i < gl.n; i++)
        if (strstr(gl.v[i], "APIENTRY wgl")) push(&h, replace(gl.v[i], "HANDLE ctx", "HGLRC ctx"));
    push(&h, xstrdup("#endif"));
    push(&h, xstrdup(""));
    push(&h, xstrdup("#endif"));
    push(&h, xstrdup(""));
    for (size_t i = 0; i < h.n; i++) {
        char *s = replace(h.v[i], "HANDLE", "void *");
        free(h.v[i]);
        h.v[i] = s;
    }
    char *inc = xasprintf("%s/user/w64/test/inc/GL", root);
    mkdir(inc, 0755);
    char *p = xasprintf("%s/gl.h", inc);
    write_lines(p, &h);
    free(p);

    struct strs u = {0};
    push(&u, xasprintf(head, "and glu32.dll have"));
    push(&u, xstrdup("#ifndef DITTO_GLU_H"));
    push(&u, xstrdup("#define DITTO_GLU_H"));
    push(&u, xstrdup("#include <GL/gl.h>"));
    push(&u, xstrdup("typedef struct GLUquadric GLUquadric, GLUquadricObj;"));
    push(&u, xstrdup(""));
    for (size_t i = 0; i < sizeof GLU_CONSTS / sizeof GLU_CONSTS[0]; i++)
        push(&u, xasprintf("#define %s %d", GLU_CONSTS[i].name, GLU_CONSTS[i].value));
    push(&u, xstrdup(""));
    for (size_t i = 0; i < glu.n; i++) push(&u, glu_decl(glu.v[i]));
    push(&u, xstrdup(""));
    push(&u, xstrdup("#endif"));
    push(&u, xstrdup(""));
    p = xasprintf("%s/glu.h", inc);
    write_lines(p, &u);
    free(p);

    p = xasprintf("%s/user/w64/test/opengl32.def", root);
    write_def(p, "opengl32", &gl);
    free(p);
    p = xasprintf("%s/user/w64/test/glu32.def", root);
    write_def(p, "glu32", &glu);
    free(p);

    /* 32-bit: the signatures of everything opengl32 and glu32 export and
     * wglGetProcAddress gives (by the ext_ function's name), for gl32.c */
    struct strs ext = ext_functions(text), all = {0};
    for (size_t i = 0; i < gl.n; i++) push(&all, gl.v[i]);
    for (size_t i = 0; i < glu.n; i++) push(&all, glu.v[i]);
    for (size_t i = 0; i < ext.n; i++) push(&all, ext.v[i]);
    size_t ns, ngl, nglu;
    struct sig32 *s = signatures(&all, &ns), *sgl = signatures(&gl, &ngl), *sglu = signatures(&glu, &nglu);
    struct buf b = {0};
    buf_adds(&b, "/* Generated by tools/glheaders.c from user/w64/gl.c: the 32-bit signatures\n"
                 " * (pe32.c's letters) of what opengl32.dll and glu32.dll export and of the\n"
                 " * ext_ functions wglGetProcAddress gives, sorted by name; then what each\n"
                 " * returns: 1 a pointer or handle, 2 nothing, 0 a value.  SPDX-License-Identifier: MIT */\n");
    for (size_t i = 0; i < ns; i++) buf_printf(&b, "{ \"%s\", \"%s\", %d },\n", s[i].name, s[i].sig, s[i].ret);
    p = xasprintf("%s/user/w64/gl32sig.h", root);
    write_file(p, b.data, b.len);
    free(p);
    buf_free(&b);
    p = xasprintf("%s/user/w64/test/pe32/opengl32.def", root);
    write_def32(p, "opengl32", sgl, ngl);
    free(p);
    p = xasprintf("%s/user/w64/test/pe32/glu32.def", root);
    write_def32(p, "glu32", sglu, nglu);
    free(p);
    fprintf(stderr, "gl.h: %zu functions, %zu constants; glu.h: %zu functions; 32-bit: %zu signatures (%zu ext_)\n",
            gl.n, consts.names.n, glu.n, ns, ext.n);
    return 0;
}
