#ifndef __M_INPUTLATENCY__
#define __M_INPUTLATENCY__

#include "doomtype.h"

extern boolean inputlatency_recording;

void M_RegisterInputLatency(void);
void M_InputLatencyKeyDown(INT32 key, precise_t posted, precise_t source);
void M_InputLatencyReleased(INT32 key);
void M_InputLatencyBuilt(void);
void M_InputLatencySent(void);
void M_InputLatencyServerTics(tic_t first, tic_t end, boolean recovering_from_gap);
void M_InputLatencyApplied(precise_t tick_started);
void M_InputLatencyPresented(precise_t frame_started, precise_t present_started,
	precise_t finished, boolean presented);
void M_InputLatencyCancel(void);

#endif
