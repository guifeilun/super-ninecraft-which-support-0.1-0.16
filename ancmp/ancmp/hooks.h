#ifndef ANCMP_HOOKS_H
#define ANCMP_HOOKS_H

void add_custom_hook(char *name, void *addr);

void *get_hooked_symbol(char *name);

/* 0.16 (and later) builds carry their own GLAD table: instead of importing
   glGetString() they define a glad_glGetString variable inside the .so and fill
   it at startup through their own loader.  That loader cannot see the host GL,
   so the slot stays NULL and the first gl call (mce::FeatureSupportOGL asking
   for GL_VENDOR) jumps to address 0.  These accessors let the port bind every
   entry point the port already implements into those variables. */
int get_custom_hook_count(void);
const char *get_custom_hook_name(int index);
void *get_custom_hook_addr(int index);

#endif
