/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_recomp_stub_registry.c — Empty fallback registry when src/recomp/gen/ is not yet generated.
 * Allows building & linking the runtime in pure x86+x87 interpreter mode (BYOG without hitman2.exe at build time).
 */
#include "hm2/hm2_recomp_rt.h"

const Hm2RecompEntry g_hm2_recomp_table[1] = { { 0u, NULL, NULL } };
const size_t g_hm2_recomp_count = 0;

const Hm2ClassDescriptor g_hm2_classes[1] = { { 0u, NULL } };
const size_t g_hm2_class_count = 0;
