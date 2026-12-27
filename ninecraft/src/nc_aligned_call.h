#ifndef NC_ALIGNED_CALL_H
#define NC_ALIGNED_CALL_H

/* Every engine entry point has to be entered with ESP%16 == 12, the SysV i386
   convention the Android builds were compiled for: their prologues realign with
   `lea -N(%esp),%esp` and then use `movaps` on that frame.  call_with_custom_stack
   hands out a stack whose ESP is 4 higher than that at the call, which only shows
   up much later as a #GP on an aligned SSE move (0.12-0.14.1 crash in
   GameRenderer::_setupForFrame right after the main loop starts).  These naked
   entries rebuild the frame the compiler expects before jumping into the engine. */
void nc_call1_aligned(void (*fn)(void *), void *arg);
void nc_call2_aligned(void (*fn)(void *, void *), void *a, void *b);
void nc_call3_aligned(void (*fn)(void *, void *, void *), void *a, void *b, void *c);

#endif
