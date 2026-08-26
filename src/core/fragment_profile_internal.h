#ifndef FRAGMENT_PROFILE_INTERNAL_H
#define FRAGMENT_PROFILE_INTERNAL_H

#include "fragment_profile.h"
#include "pipeline.h"

void fragment_profile_reset(void);
sr_fragment_profile fragment_profile_snapshot(void);
void fragment_profile_record(const rdp_primitive_state *primitive,
                             const rdp_fragment_block *packet);

#endif
