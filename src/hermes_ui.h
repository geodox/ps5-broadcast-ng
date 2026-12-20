#ifndef HERMES_UI_H
#define HERMES_UI_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef uintptr_t (*fn_remote_mmap_rwx_t)(pid_t pid, uintptr_t gadget, size_t len);
typedef int (*fn_remote_read_t)(pid_t pid, uintptr_t addr, void *buf, size_t len);
typedef int (*fn_remote_write_t)(pid_t pid, uintptr_t addr, const void *buf, size_t len);

/* Install our chainable Hermes evaluateJavaScript hook into SceShellUI
 * (while PT_ATTACHed under shellui_coord_attach_lock). Chains cleanly onto
 * ps5-wh-widgets and ps5-discord-ng in any load order. Returns 0 on success.
 */
int hermes_ui_install(pid_t shell_pid, uintptr_t gadget,
                      fn_remote_mmap_rwx_t r_mmap,
                      fn_remote_read_t r_read,
                      fn_remote_write_t r_write);

/* Poll for pending HBC classification requests from hermes_cave. */
void hermes_ui_poll(pid_t shell_pid, fn_remote_read_t r_read, fn_remote_write_t r_write);

/* Clear cached cave pointer when SceShellUI respawns. */
void hermes_ui_reset(void);

/* Returns 1 if the last hermes_ui_install() freshly hooked vslot. */
int hermes_ui_was_fresh(void);

#endif
