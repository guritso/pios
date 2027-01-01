#pragma once
#include "pios/proc.h"
#include "pios/input.h"
#include "pios/display.h"
#include "pios/wm.h"
extern int wm_owner;
int wm_acquire(struct proc *p);
void wm_release(int pid);
int wm_descendant(const struct proc *p);
int wm_take_activation(void);
int wm_open_client(struct proc *p,unsigned type);
void wm_close_client(int pid,unsigned type);
int wm_write(int pid,const void *buf,unsigned len);
int wm_read(int pid,void *buf,unsigned len);
int wm_writable(int pid);
int wm_set_immediate(int pid,unsigned enabled);
int wm_focus_immediate(void);
int wm_keep_awake_set(int pid,unsigned enabled);
int wm_keep_awake_get(int pid);
int wm_idle_inhibitor(void); /* -1 if no mounted focused client, else PID or 0. */
int wm_input_pending(int pid);
int wm_next(struct wm_client *r);
int wm_focus(uint32_t target);
int wm_copy(const struct wm_copy *r);
int wm_direct(unsigned pid);
void wm_direct_cancel(void);
int wm_direct_pending(void);
int wm_direct_prepare(void);
int wm_send_key(const struct input_event *e);
int wm_signal(const struct wm_signal *s);
unsigned wm_events(void);
void wm_physical_key(void);
void wm_clock(void);
void wm_child_exit(int parent);
void proc_wm_wake(int pid);
void proc_signal_group_member(int pid,int sig);
void proc_wm_revoke(void);
int wm_set_routes(int pid,unsigned flags);
unsigned wm_hash_routing(void);
int wm_input_target_pid(void);
int wm_text_target(struct uinput_target *target);
int wm_text(const struct uinput_text *text);
int wm_get_geometry(int pid);
int wm_published_geometry(int pid);
int wm_set_geometry(int pid,unsigned geometry);
unsigned wm_copy_bytes(const struct wm_copy *r);
void wm_output_changed(void);
int wm_direct_active(void);
