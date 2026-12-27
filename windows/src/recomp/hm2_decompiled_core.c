/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * High-Level Decompiled Glacier 1 Engine Core Structures & Subsystems ("Living Decomp")
 *
 * Reconstructs readable, idiomatic C11 representations of IO Interactive's core
 * Glacier 1 interfaces exported by hitman2.exe and imported by RenderOpenGL.dll / RenderD3D.dll:
 *   - ZSysMem        (?g_pSysMem@@3PAVZSysMem@@A)
 *   - ZSysFile       (?g_pSysFile@@3PAVZSysFile@@A)  -> Bridged to Hm2Vfs (Mod Overlay)
 *   - ZSysCom        (?g_pSysCom@@3PAVZSysCom@@A)    -> Diagnostic logger
 *   - ZEngineDataBase (??0ZEngineDataBase@@QAE@PBD@Z, GeomRefToPtr, RunTime)
 */

#include "hm2/hm2_recomp_rt.h"
#include <stdio.h>
#include <string.h>

typedef struct ZClassInfo32 {
    hm2_ptr32_t p_name;        /* char* class name, e.g. "ZActor" */
    hm2_ptr32_t p_parent_info; /* Parent ZClassInfo* in inheritance tree */
    uint32_t    instance_size; /* sizeof(ZClass) in 32-bit Glacier layout */
    hm2_ptr32_t p_factory_fn;  /* Constructor / factory VA in .text */
} ZClassInfo32;

typedef struct ZEngineDataBaseDecomp {
    char     current_scene[256];
    uint32_t geom_count;
    bool     is_runtime;
} ZEngineDataBaseDecomp;

void hm2_decomp_engine_db_init(ZEngineDataBaseDecomp *db, const char *scene_path) {
    memset(db, 0, sizeof(*db));
    if (scene_path) {
        snprintf(db->current_scene, sizeof(db->current_scene), "%s", scene_path);
    }
    db->is_runtime = true;
}
