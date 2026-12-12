/* vtatheme: a loaded module's taiHEN and kernel info. */
#ifndef VTA_MOD_H
#define VTA_MOD_H

#include <psp2/kernel/modulemgr.h>
#include <taihen.h>

/* Fills both for the module named `name`; 0 on success, -1 if it isn't loaded. */
int vta_module_info(const char *name, tai_module_info_t *ti, SceKernelModuleInfo *mi);

#endif
