/*
 * proc.c - Process control blocks and per-process kernel stacks
 */

#include "proc.h"
#include "vga13.h"

pcb_t         procs[MAX_PROCS];
unsigned char kstacks[MAX_PROCS][KSTACK_SIZE] __attribute__((aligned(16)));
pcb_t        *current = 0;
pcb_t *foreground = 0;
pcb_t *terminal_proc = 0;

void yield(void) {
	pcb_t *old = current;
	pcb_t *next = 0;

	for (int i = 0; i < MAX_PROCS; i++) {
		if (procs[i].state == PROC_DEAD && &procs[i] != old) {
    		if (foreground == &procs[i]) {
        		foreground = terminal_proc;
				if(terminal_proc->surface) compose();
    		}
    		procs[i].state = PROC_FREE;
		}
	}


	for (int n = 1; n < MAX_PROCS; n++) {
		int i = (old->id + n) % MAX_PROCS;
		if (procs[i].state == PROC_READY) {
			next = &procs[i];
			break;
		}
	}

	if (!next) return;

	if (old->state != PROC_DEAD) old->state = PROC_READY;
	next->state = PROC_RUNNING;
	current = next;

	tss_set_kstack(next->kstack_top);
	if (next->cr3 != old->cr3) asm volatile("mov %0, %%cr3" : : "r"(next->cr3));
	switch_to(&old->kesp, next->kesp);
}

static void proc_start(void) {
	jump_to_user(current->entry, current->user_stack);
}

pcb_t *proc_create(u32 entry, u32 user_stack) {
	for (int i = 0; i < MAX_PROCS; i++) {
		if (procs[i].state == PROC_FREE) {
			procs[i].id = i;
			procs[i].entry = entry;
			procs[i].user_stack = user_stack;
			procs[i].kstack_top = (u32)&kstacks[i][KSTACK_SIZE];
			procs[i].cr3 = (u32)page_directory;

			u32 *sp = (u32 *)procs[i].kstack_top;
			*--sp = 0;                  /* fake return address */
			*--sp = (u32)proc_start;    /* switch_to's ret target */
			*--sp = 0;                  /* ebp */
			*--sp = 0;                  /* ebx */
			*--sp = 0;                  /* esi */
			*--sp = 0;                  /* edi */
			*--sp = 0x202;

			procs[i].kesp = (u32)sp;
			procs[i].state = PROC_READY;

			return &procs[i];
		}
	}
	return 0;
}


