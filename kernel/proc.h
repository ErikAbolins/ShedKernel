#ifndef PROC_H
#define PROC_H

#include "mm.h"   /* for u32 */

#define MAX_PROCS   8
#define KSTACK_SIZE 16384

typedef enum { PROC_FREE, PROC_READY, PROC_RUNNING, PROC_DEAD } proc_state_t;

/* Process control block */
typedef struct {
    int          id;
    proc_state_t state;
    u32          entry;
    u32          user_stack;
    u32          kstack_top;
    u32          kesp;
	u32			*surface;
	u32         cr3;
	int			win_x, win_y, win_w, win_h;
} pcb_t;

extern pcb_t         procs[MAX_PROCS];
extern unsigned char kstacks[MAX_PROCS][KSTACK_SIZE];
extern pcb_t        *current;
extern pcb_t *foreground;
extern pcb_t *terminal_proc;
extern u32 *page_directory;
void tss_set_kstack(u32 top);
void jump_to_user(u32 entry, u32 user_stack);
void yield(void);
pcb_t *proc_create(u32 entry, u32 user_stack);
void switch_to(u32 *old_kesp, u32 new_kesp);
void compose(void);


#endif /* PROC_H */