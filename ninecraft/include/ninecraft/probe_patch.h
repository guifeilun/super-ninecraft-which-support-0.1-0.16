#ifndef NINECRAFT_PROBE_PATCH_H
#define NINECRAFT_PROBE_PATCH_H

/* In-memory entry probes for the 0.14.3 x86 Minecraft PE library.
 *
 * Patch a handful of function prologues with a small stub that prints a label
 * and then runs the original instructions, so the exact frame that dies can be
 * identified even when the failure is a __fastfail (stack-cookie / GS failure)
 * that never reaches abort/exit/unhandled-exception filters.
 */
void ninecraft_probe_patch_all(void *handle);
void ninecraft_install_diag_veh(void);
/* x86 hardware execution breakpoint on the calling thread (diagnostics only). */
void ninecraft_diag_set_bp(int slot, void *addr);
/* Live state of the engine, used by the host's input router. */
int ninecraft_input_mode(void);
void ninecraft_set_input_mode(int mode);
int ninecraft_is_in_game(void);
void ninecraft_apply_input_mode(void *client, int mode);
/* Resolve the cross-version engine queries (isInGame / isShowingMenu /
   getLocalPlayer / localPlayerTurn) and remember the client object. */
void ninecraft_bind_core(void *handle, int ver);
void ninecraft_set_client(void *client);

#endif
