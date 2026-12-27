/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_AUDIO_H
#define HM2_AUDIO_H

#include "hm2_types.h"
#include "hm2_formats.h"
#include "hm2_vfs.h"

bool hm2_audio_init(int master_volume_pct);
void hm2_audio_shutdown(void);
void hm2_audio_set_volume(int master_volume_pct);
bool hm2_audio_play_bank_entry(const Hm2Vfs *vfs, const Hm2AudioBank *bank, int entry_index);
void hm2_audio_stop_all(void);

#endif /* HM2_AUDIO_H */
