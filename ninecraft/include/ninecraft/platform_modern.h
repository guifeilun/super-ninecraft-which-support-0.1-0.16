#pragma once

/* Installs a Linux-backed AppPlatform vtable for 0.13+ builds.
   Returns non-zero when the vtable could be built. */
int ninecraft_platform_modern_install(void *handle, void *app_platform);
