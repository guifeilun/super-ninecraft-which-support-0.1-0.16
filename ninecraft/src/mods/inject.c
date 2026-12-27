#include <ninecraft/version_ids.h>
#include <ninecraft/mods/inject.h>
#include <ninecraft/mods/usernames_mod.h>
#include <ninecraft/mods/wob_mod.h>
#include <ninecraft/mods/mouse_input_mod.h>
#include <ninecraft/mods/chat_mod.h>
#include <ninecraft/mods/header_buttons_fix_mod.h>
#include <ninecraft/mods/inputs_fix_mod.h>

void inject_mods(void *handle, int version_id) {
    // The bundled mods patch byte patterns and struct offsets taken from the 0.1-0.12
    // generations.  From 0.13 on the layouts are different, so running them blindly
    // writes past the end of the library mapping and the process dies with an AV.
    // Keep them on the versions they were written for and let 0.13+ start clean.
    if (version_id >= version_id_0_13_0) {
        puts("inject_mods: skipped for 0.13+ (mods target the old layouts)");
        return;
    }
    printf("  mod: usernames\n");
    usernames_mod_inject(version_id);
    printf("  mod: wob\n");
    wob_mod_inject(version_id);
    printf("  mod: mouse_input\n");
    mouse_input_mod_inject(handle, version_id);
    printf("  mod: chat\n");
    chat_mod_inject(handle);
    printf("  mod: header_buttons\n");
    header_buttons_fix_mod_inject(handle, version_id);
    printf("  mod: inputs_fix\n");
    inputs_fix_mod_inject(handle, version_id);
    printf("  mod: all injected\n");
}
