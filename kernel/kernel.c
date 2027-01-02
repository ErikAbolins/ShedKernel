/*
 * kernel.c - Kernel entry point and core subsystems
 *
 * Covers: GDT, IDT, paging, PIT, TSS, syscall dispatch,
 *         userspace jumps, and kernel_main.
 */

#include "kbd_driver.h"
#include "mm.h"
#include "time.h"
#include "kprintf.h"
#include "Shell.h"
#include "easyfs.h"
#include "ed.h"
#include "vga13.h"
#include "atapio.h"
#include "proc.h"


/* Forward-declare port I/O so serial helpers can use them */
extern char read_port(unsigned short port);
extern void write_port(unsigned short port, unsigned char data);


void jump_to_terminal(void);

/* =========================================================
 * Serial debug (COM1) — works regardless of display mode
 * ========================================================= */

static void serial_write(char c)
{
    while (!(read_port(0x3F8 + 5) & 0x20));
    write_port(0x3F8, (unsigned char)c);
}

static void serial_print(const char *s)
{
    while (*s) {
        if (*s == '\n') serial_write('\r');
        serial_write(*s++);
    }
}

static void serial_hex(unsigned int val)
{
    const char *hex = "0123456789ABCDEF";
    serial_print("0x");
    for (int i = 28; i >= 0; i -= 4)
        serial_write(hex[(val >> i) & 0xF]);
}

void exception_handler_main(u32 vec, u32 err, u32 eip, u32 cs, u32 eflags)
{
	serial_print("\n*** EXCEPTION vec="); serial_hex(vec);
	serial_print(" err="); serial_hex(err);
	serial_print(" eip="); serial_hex(eip);
	serial_print(" cs=");  serial_hex(cs);

	if(vec == 14)
	{
		u32 cr2;
		asm volatile("mov %%cr2, %0" : "=r"(cr2));
		serial_print(" cr2="); serial_hex(cr2);
	}
	if ((cs & 3) == 3)
	{
		serial_print("\nuser program crashed");
		current->state = PROC_DEAD;
		asm volatile("sti");
		yield();
		while(1);
	}
	serial_print("\n");
	while (1) asm volatile("cli; hlt");
}


/* =========================================================
 * Multiboot info struct (partial — only fields we need)
 * ========================================================= */

typedef struct {
    u32 flags;
    u32 mem_lower;
    u32 mem_upper;
    u32 boot_device;
    u32 cmdline;
    u32 mods_count;
    u32 mods_addr;
    u32 syms[4];
    u32 mmap_length;
    u32 mmap_addr;
    u32 drives_length;
    u32 drives_addr;
    u32 config_table;
    u32 boot_loader_name;
    u32 apm_table;
    u32 vbe_control_info;
    u32 vbe_mode_info;
    u16 vbe_mode;
    u16 vbe_interface_seg;
    u16 vbe_interface_off;
    u16 vbe_interface_len;
    u64 framebuffer_addr;   /* physical address of framebuffer */
    u32 framebuffer_pitch;  /* bytes per row */
    u32 framebuffer_width;
    u32 framebuffer_height;
    u8  framebuffer_bpp;
    u8  framebuffer_type;
} __attribute__((packed)) multiboot_info_t;

/* Framebuffer info — filled in by kernel_main, used by vga13 driver */
uint32_t fb_phys_addr  = 0;
uint32_t fb_pitch      = 0;
uint32_t fb_width      = 0;
uint32_t fb_height     = 0;
uint8_t  fb_bpp        = 0;

/* =========================================================
 * Constants
 * ========================================================= */

#define IDT_SIZE                256
#define GDT_SIZE                8
#define INTERRUPT_GATE          0x8e
#define KERNEL_CODE_SEGMENT_OFFSET  0x08
#define GDTBASE                 0x00000800

#define PIT_FREQ                1193180
#define HZ                      100

/* Paging flags */
#define PAGE_PRESENT    (1 << 0)
#define PAGE_WRITE      (1 << 1)
#define PAGE_USER       (1 << 2)

#define TITLE_H 16

#define TABLES_PER_PROC 4
#define APP_CODE    0x40000000
#define APP_STACK   0x41000000
#define APP_SURFACE 0x42000000

#define SLOT_BASE(s) (0x60000000 + (s) * 0x400000)
#define SLOT_CODE(s) SLOT_BASE(s)
#define SLOT_STACK(s) (SLOT_BASE(s) + 0xC000)
#define SLOT_SURFACE(s) (SLOT_BASE(s) + 0xD000)
#define EDITOR_CODE_PAGES 12
#define WINDOW_SURFACE_PAGES 300

/* =========================================================
 * Type aliases
 * ========================================================= */

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;



/* =========================================================
 * Externals
 * ========================================================= */

/* read_port / write_port already declared above */
extern void  load_idt(unsigned long *idt_ptr);
extern void  kbd_handler(void);
extern void  timer_handler(void);
extern void  mouse_handler(void);
extern u32   kernel_end;

extern char _binary_user_flat_start[];
extern char _binary_user_flat_end[];
extern char _binary_user_shell_flat_start[];
extern char _binary_user_shell_flat_end[];
extern char _binary_user_editor_flat_start[];
extern char _binary_user_editor_flat_end[];
extern char _binary_user_terminal_flat_start[];
extern char _binary_user_terminal_flat_end[];

extern char        *vidptr;
extern unsigned int current_loc;


/* =========================================================
 * Globals
 * ========================================================= */

u32 kernel_esp_save      = 0;
u32 exit_requested       = 0;
volatile uint32_t jiffies = 0;

/* Physical page tables - placed at fixed addresses */
u32 *page_directory     = (u32*)0x9C000;
u32 *page_table_kernel  = (u32*)0x9D000;
u32 *page_table_kernel2 = (u32*)0x9E000;


/* =========================================================
 * Structs
 * ========================================================= */

typedef struct {
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
} registers_t;

/* Task State Segment */
struct tss {
    u32 prev_tss;
    u32 esp0;
    u32 ss0;
    u32 esp1;
    u32 ss1;
    u32 esp2;
    u32 ss2;
    u32 cr3;
    u32 eip;
    u32 eflags;
    u32 eax, ecx, edx, ebx;
    u32 esp, ebp, esi, edi;
    u32 es, cs, ss, ds, fs, gs;
    u32 ldt;
    u16 trap;
    u16 io_map;
} __attribute__((packed));

struct tss default_tss;

void tss_set_kstack(u32 top)
{
	default_tss.esp0 = top;
}

/* Interrupt Descriptor Table entry */
struct IDT_entry {
    u16 offset_lowerbits;
    u16 selector;
    u8  zero;
    u8  type_attr;
    u16 offset_higherbits;
};

struct IDT_entry IDT[IDT_SIZE];

/* Global Descriptor Table entry */
struct GDT_entry {
    u16 lim0_15;
    u16 base0_15;
    u8  base16_23;
    u8  acces;
    u8  lim16_19 : 4;
    u8  other    : 4;
    u8  base24_31;
} __attribute__((packed));

struct GDT_entry kgdt[GDT_SIZE];

struct {
    u16 limite;
    u32 base;
} __attribute__((packed)) kgdtr;

/* =========================================================
 * Variables
 * ========================================================= */

volatile int mouse_x = 320, mouse_y = 240;
volatile u8  mouse_buttons = 0;
static u8  mouse_packet[3];
static int mouse_cycle = 0;
volatile int need_redraw = 0;
static volatile int composing = 0;
static pcb_t *drag = 0;
static int drag_dx, drag_dy;
static pcb_t *tb;
static u32 table_pool [MAX_PROCS][TABLES_PER_PROC];
/* =========================================================
 * Utility
 * ========================================================= */

void *memcpy(void *dest, const void *src, unsigned int n)
{
    char *d = dest;
    const char *s = src;
    while (n--)
        *d++ = *s++;
    return dest;
}


static void reserve_table_pool(void)
{
    for (int s = 0; s < MAX_PROCS; s++)
        for (int t = 0; t < TABLES_PER_PROC; t++) {
            u32 f = alloc_page_frame();
            if (!f || f >= 0x800000) {
                serial_print("table pool: no low memory\n");
                while (1) asm volatile("cli; hlt");
            }
            table_pool[s][t] = f;
        }
}


static u32 *make_address_space(int slot)
{
	u32 *dir = (u32 *)table_pool[slot][0];
    for (int i = 0; i < 1024; i++) dir[i] = page_directory[i];

    u32 regions[3] = { APP_CODE, APP_STACK, APP_SURFACE };
    for (int r = 0; r < 3; r++)
	{
		u32 *t = (u32 *)table_pool[slot][r + 1];
        for (int i = 0; i < 1024; i++) t[i] = 0;
        dir[regions[r] >> 22] = (u32)t | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    }
	return dir;
}


static void alias_pages(u32 *dir, u32 to, u32 from, int pages)
{
    for (int i = 0; i < pages; i++) {
        u32 f = from + i * 0x1000;
        u32 t = to   + i * 0x1000;

        u32 *src = (u32 *)(page_directory[f >> 22] & ~0xFFF);
        u32 *dst = (u32 *)(dir[t >> 22] & ~0xFFF);

        dst[(t >> 12) & 0x3FF] =
            src[(f >> 12) & 0x3FF];
    }
}
/* =========================================================
 * Paging
 * ========================================================= */

void init_paging(void)
{
    for (int i = 0; i < 1024; i++) {
        page_directory[i]    = 0;
        page_table_kernel[i] = (i * 0x1000) | PAGE_PRESENT | PAGE_WRITE;
        page_table_kernel2[i] = (0x400000 + i * 0x1000) | PAGE_PRESENT | PAGE_WRITE;
    }

    page_directory[0] = (u32)page_table_kernel  | PAGE_PRESENT | PAGE_WRITE;
    page_directory[1] = (u32)page_table_kernel2 | PAGE_PRESENT | PAGE_WRITE;

    asm volatile(
        "mov %0, %%cr3\n"
        "mov %%cr0, %%eax\n"
        "or  $0x80000000, %%eax\n"
        "mov %%eax, %%cr0\n"
        : : "r"(page_directory) : "eax"
    );
}

int map_user_page(u32 virt, u32 phys)
{
    u32 dir_idx   = virt >> 22;
    u32 table_idx = (virt >> 12) & 0x3FF;

    if (!(page_directory[dir_idx] & PAGE_PRESENT)) {
        u32 new_table = alloc_page_frame();
		if(!new_table || new_table >= 0x800000) return -1;
        u32 *t = (u32*)new_table;
        for (int i = 0; i < 1024; i++) t[i] = 0;
        page_directory[dir_idx] = new_table | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    }

    u32 *table = (u32*)(page_directory[dir_idx] & ~0xFFF);
    table[table_idx] = phys | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;

    asm volatile("invlpg (%0)" : : "r"(virt) : "memory");

    return 0;
}



/* =========================================================
 * GDT
 * ========================================================= */

void init_gdt_descriptor(u32 base, u32 limite, u8 acces, u8 other, struct GDT_entry *entry)
{
    entry->lim0_15   = (limite & 0xffff);
    entry->base0_15  = (base   & 0xffff);
    entry->base16_23 = (base   & 0xff0000)   >> 16;
    entry->acces     = acces;
    entry->lim16_19  = (limite & 0xf0000)    >> 16;
    entry->other     = (other  & 0xf);
    entry->base24_31 = (base   & 0xff000000) >> 24;
}

void gdt_init(void)
{
    default_tss.io_map = sizeof(default_tss);
    default_tss.esp0   = 0x8FFFC;  /* kernel stack top — safe region below page tables */
    default_tss.ss0    = 0x10;

    /* Segment descriptors */
    init_gdt_descriptor(0x0,             0x0,     0x00, 0x00, &kgdt[0]); /* null        */
    init_gdt_descriptor(0x0,             0xFFFFF, 0x9B, 0x0D, &kgdt[1]); /* kernel code */
    init_gdt_descriptor(0x0,             0xFFFFF, 0x93, 0x0D, &kgdt[2]); /* kernel data */
    init_gdt_descriptor(0x0,             0xFFFFF, 0x93, 0x0D, &kgdt[3]); /* kernel stack */
    init_gdt_descriptor(0x0,             0xFFFFF, 0xFA, 0x0D, &kgdt[4]); /* user code   */
    init_gdt_descriptor(0x0,             0xFFFFF, 0xF3, 0x0D, &kgdt[5]); /* user data   */
    init_gdt_descriptor(0x0,             0xFFFFF, 0xF3, 0x0D, &kgdt[6]); /* user stack  */
    init_gdt_descriptor((u32)&default_tss, 0x67,  0x89, 0x00, &kgdt[7]); /* TSS         */

    kgdtr.limite = sizeof(kgdt) - 1;
    kgdtr.base   = GDTBASE;

    memcpy((void*)GDTBASE, (void*)kgdt, sizeof(kgdt));

    asm volatile("lgdt %0" : : "m"(kgdtr));

    /* Load segment registers */
    asm volatile(
        "movw $0x10, %ax\n"
        "movw %ax, %ds\n"
        "movw %ax, %es\n"
        "movw %ax, %fs\n"
        "movw %ax, %gs\n"
        "ljmp $0x08, $1f\n"
        "1:\n"
    );

    asm volatile("ltr %%ax" : : "a"(0x38)); /* load TSS */
}


/* =========================================================
 * IDT
 * ========================================================= */

void idt_init(void)
{
    extern void syscall_handler(void);
	extern u32 isr_table[];

    unsigned long keyboard_address = (unsigned long)kbd_handler;
    IDT[0x21].offset_lowerbits  = keyboard_address & 0xffff;
    IDT[0x21].selector          = KERNEL_CODE_SEGMENT_OFFSET;
    IDT[0x21].zero              = 0;
    IDT[0x21].type_attr         = INTERRUPT_GATE;
    IDT[0x21].offset_higherbits = (keyboard_address & 0xffff0000) >> 16;

    unsigned long timer_address = (unsigned long)timer_handler;
    IDT[0x20].offset_lowerbits  = timer_address & 0xffff;
    IDT[0x20].selector          = KERNEL_CODE_SEGMENT_OFFSET;
    IDT[0x20].zero              = 0;
    IDT[0x20].type_attr         = INTERRUPT_GATE;
    IDT[0x20].offset_higherbits = (timer_address >> 16);

    IDT[0x80].offset_lowerbits  = ((u32)syscall_handler) & 0xffff;
    IDT[0x80].selector          = KERNEL_CODE_SEGMENT_OFFSET;
    IDT[0x80].zero              = 0;
    IDT[0x80].type_attr         = 0xEE;
    IDT[0x80].offset_higherbits = ((u32)syscall_handler >> 16);

    unsigned long mouse_address = (unsigned long)mouse_handler;
    IDT[0x2C].offset_lowerbits  = mouse_address & 0xffff;
    IDT[0x2C].selector          = KERNEL_CODE_SEGMENT_OFFSET;
    IDT[0x2C].zero              = 0;
    IDT[0x2C].type_attr         = INTERRUPT_GATE;
    IDT[0x2C].offset_higherbits = (mouse_address & 0xffff0000) >> 16;

	for (int i = 0; i < 32; i++)
	{
		u32 addr = isr_table[i];
		IDT[i].offset_lowerbits = addr & 0xffff;
		IDT[i].selector			= KERNEL_CODE_SEGMENT_OFFSET;
		IDT[i].zero				= 0;
		IDT[i].type_attr 		= INTERRUPT_GATE;
		IDT[i].offset_higherbits = (addr >> 16);
	}


    /* PIC initialisation (8259A) */
    write_port(0x20, 0x11);
    write_port(0xA0, 0x11);
    write_port(0x21, 0x20);
    write_port(0xA1, 0x28);
    write_port(0x21, 0x04);
    write_port(0xA1, 0x02);
    write_port(0x21, 0x01);
    write_port(0xA1, 0x01);
    write_port(0x21, 0xFC);
    write_port(0xA1, 0xFE);

    unsigned long idt_address = (unsigned long)IDT;
    unsigned long idt_ptr[2];
    idt_ptr[0] = (sizeof(struct IDT_entry) * IDT_SIZE) + ((idt_address & 0xffff) << 16);
    idt_ptr[1] = idt_address >> 16;

    load_idt(idt_ptr);
}


/* =========================================================
 * PIT (timer)
 * ========================================================= */

void pit_init(void)
{
    unsigned short divisor = PIT_FREQ / HZ;
    write_port(0x43, 0x36);
    write_port(0x40, divisor & 0xFF);
    write_port(0x40, divisor >> 8);
}

void timer_callback(u32 cs)
{
    jiffies++;
    write_port(0x20, 0x20); /* send EOI */

	if (need_redraw) compose();

	if ((cs & 3) == 3 && jiffies % 5 == 0) yield();
}

static pcb_t *window_at(int x, int y);

void mouse_callback(void) {
    u8 b = read_port(0x60);

    // first byte of a packet must have bit 3 set. If not, we're out of sync, so skip it
    if (mouse_cycle == 0 && !(b & 0x08)) {
        /* drop it */
    } else {
        mouse_packet[mouse_cycle++] = b;
        if (mouse_cycle == 3) {
            mouse_cycle = 0;
            u8 old_buttons = mouse_buttons;
            mouse_buttons = mouse_packet[0] & 0x07;
            mouse_x += (signed char)mouse_packet[1];
            mouse_y -= (signed char)mouse_packet[2];

			if (mouse_x > (int)fb_width  - 1) mouse_x = fb_width  - 1;
			if (mouse_y > (int)fb_height - 1) mouse_y = fb_height - 1;

            if (mouse_x < 0)   mouse_x = 0;
			if (mouse_y < 0)   mouse_y = 0;

            // Focus the window under the cursor on a left-button press.
            if ((mouse_buttons & 1) && !(old_buttons & 1)) {
                pcb_t *w = window_at(mouse_x, mouse_y);
                if (w) {
					foreground = w;
					if (w != terminal_proc && mouse_y < w->win_y && mouse_x >= w->win_x + w->win_w - 14 && mouse_x < w->win_x + w->win_w - 4)
					{
						w->state = PROC_DEAD;
					} else if (mouse_y < w->win_y) {
						drag = w;
						drag_dx = mouse_x - w->win_x;
						drag_dy = mouse_y - w->win_y;
					}
				}
            }
      if (!(mouse_buttons & 1)) drag = 0;   // let go

      if (drag) {
        drag->win_x = mouse_x - drag_dx;
        drag->win_y = mouse_y - drag_dy;
        if (drag->win_y < TITLE_H) drag->win_y = TITLE_H;  // don't lose the bar off the top
      }
			need_redraw = 1;

        }
    }

    write_port(0xA0, 0x20);
    write_port(0x20, 0x20);
}

uint32_t uptime(void)
{
    return jiffies / HZ;
}




/* =========================================================
 * Compositor
 * ======================================================== */

static const char cursor_bmp[16][12] = {
    "X..........",
    "XX.........",
    "XWX........",
    "XWWX.......",
    "XWWWX......",
    "XWWWWX.....",
    "XWWWWWX....",
    "XWWWWWWX...",
    "XWWWWWWWX..",
    "XWWWWWXXXXX",
    "XWWXWWX....",
    "XWX.XWWX...",
    "XX..XWWX...",
    "X....XWWX..",
    ".....XWWX..",
    "......XX..."
};

static void draw_cursor_into(u32 *dst, int mx, int my)
{
    for (int row = 0; row < 16; row++)
        for (int col = 0; col < 11; col++) {
            char c = cursor_bmp[row][col];
            if (c == '.') continue;
            int x = mx + col, y = my + row;
            if (x < 0 || y < 0 || x >= 640 || y >= 480) continue;
            dst[y * 640 + x] = c == 'X' ? 0x000000 : 0xFFFFFF;
        }
}

static void draw_titlebar(u32 *dst, pcb_t *p)
{
	u32 colour = (p == foreground) ? 0xDDDDDD : 0x707070;

	for (int y = p->win_y - TITLE_H; y < p->win_y; y++) //title_h rows above the content
	{
		if (y < 0 || y >= 480) continue;
		for (int x = p->win_x; x < p->win_x + p->win_w; x++)
		{
			if (x < 0 || x >= 640) continue;
            dst[y * 640 + x] = colour;
		}
	}
	if (p != terminal_proc) {
		int bx = p->win_x + p->win_w - 14;
        int by = p->win_y - 14;
        for (int i = 2; i < 10; i++) {
			int y = by + i, x1 = bx + i, x2 = bx + 11 - i;
            if (y < 0 || y >= 480) continue;
			if (x1 >= 0 && x1 < 640) dst[y * 640 + x1] = 0x000000;
            if (x2 >= 0 && x2 < 640) dst[y * 640 + x2] = 0x000000;
		}
	}
}

static void draw_window(u32 *dst, pcb_t *p)
{
    u32 *src = p->surface;
    for (int y = 0; y < p->win_h; y++) {
        int dy = p->win_y + y;
        if (dy < 0 || dy >= 480) continue;
        for (int x = 0; x < p->win_w; x++) {
            int dx = p->win_x + x;
            if (dx < 0 || dx >= 640) continue;
            dst[dy * 640 + dx] = src[y * p->win_w + x];
        }
    }
	draw_titlebar(dst, p);
}

static int hits(pcb_t *p, int x, int y)
{
	if (p->state != PROC_READY && p->state != PROC_RUNNING) return 0;
	if (!p->surface) return 0;
    return x >= p->win_x && x < p->win_x + p->win_w && y >= p->win_y - TITLE_H && y < p->win_y + p->win_h;
}

static pcb_t *window_at(int x, int y)
{
	if (foreground && hits(foreground, x, y)) return foreground;

    for (int i = MAX_PROCS - 1; i >=0; i--)
        if (hits(&procs[i], x, y)) return &procs[i];

	return 0;
}


void compose(void)
{
	if (composing) return;
	composing = 1;
	need_redraw = 0;
    u32 *bb = (u32 *)0x90000000;
    for (int i = 0; i < 640 * 480; i++) bb[i] = 0x203050;   /* desktop */

    for (int i = 0; i < MAX_PROCS; i++)                     /* background windows */
        if ((procs[i].state == PROC_READY || procs[i].state == PROC_RUNNING)
            && procs[i].surface && &procs[i] != foreground)
            draw_window(bb, &procs[i]);

    if (foreground && foreground->surface)                  /* focused window on top */
        draw_window(bb, foreground);

    draw_cursor_into(bb, mouse_x, mouse_y);
    vga13_blit(bb, 640, 480);
	composing = 0;
}

/* =========================================================
 * Userspace entry points
 * ========================================================= */



void jump_to_terminal(void)
{
    jump_to_user(0x50000000, 0x51000FF0);
}

void jump_to_shell(void)
{
    jump_to_user(0xC0000000, 0xD0000FF0);
}


void jump_to_user(u32 entry, u32 user_stack)
{
	asm volatile("mov %%esp, %0" : "=r"(kernel_esp_save));
	asm volatile(
        "mov $0x2B, %%ax\n"
        "mov %%ax, %%ds\n"
        "mov %%ax, %%es\n"
        "mov %%ax, %%fs\n"
        "mov %%ax, %%gs\n"
		"push $0x33\n"
		"push %1\n"
		"pushf\n"
		"push $0x23\n"
		"push %0\n"
		"iret\n"
		: : "r"(entry), "r"(user_stack) : "eax"
	);
}

static void zero_region(u8 *ptr, int bytes)
{
    for (int i = 0; i < bytes; i++)
        ptr[i] = 0;
}

static pcb_t *spawn_app(const char *name)
{
	pcb_t *child = proc_create(APP_CODE, APP_STACK + 0xFF0);
    if (!child) return 0;

  	u32 b = SLOT_CODE(child->id);
    zero_region((u8*)b, 12 * 4096);
	if (fs_read_file((char*)name, (void*)b, 12 * 4096) <= 0) {
        child->state = PROC_DEAD;
        return 0;
    }

    u32 *dir = make_address_space(child->id);
	alias_pages(dir, APP_CODE,    b,                       EDITOR_CODE_PAGES);
	alias_pages(dir, APP_STACK,   SLOT_STACK(child->id),   1);
	alias_pages(dir, APP_SURFACE, SLOT_SURFACE(child->id), WINDOW_SURFACE_PAGES);
	child->cr3 = (u32)dir;
	child->surface = (u32 *)SLOT_SURFACE(child->id);
    child->win_x = 60 + child->id * 60;
    child->win_y = 60 + child->id * 40;
    child->win_w = 320;
    child->win_h = 240;
    foreground = child;
    return child;
}
/* =========================================================
 * Syscall dispatch
 * ========================================================= */

u32 syscall_dispatch(u32 syscall_num, u32 arg1, u32 arg2, u32 arg3)
{
	if (current != foreground && (syscall_num == 14 || syscall_num == 15 || syscall_num == 16 || syscall_num == 18)) return 0;
    switch (syscall_num) {
        case 0:  current->state = PROC_DEAD; yield(); while(1) yield();                              return 0;
        case 1:  /*kprintf("%s", (char*)arg1);*/ serial_print((char*)arg1);                      return 0;
        case 2: {
			int c;
			while (current != foreground || (c = kbd_poll()) == -1)
				yield();
			return (u32)c;
		}
        case 3:  return (u32)malloc((size_t)arg1);
        case 4:  mem_free((void*)arg1);                           return 0;
        case 5:  fs_list_files();                                 return 0;
        case 6:  fs_create_file((char*)arg1);                     return 0;
        case 7:  fs_delete_file((char*)arg1);                     return 0;
        case 8:  return (u32)fs_read_file((char*)arg1, (char*)arg2, (u32)arg3);
        case 9:  return (u32)fs_write_file((char*)arg1, (char*)arg2, (u32)arg3);
        case 10:
            if (current_loc >= 2) {
                current_loc -= 2;
                vidptr[current_loc]     = ' ';
                vidptr[current_loc + 1] = 0x07;
            }
            return 0;
        case 11: clear_screen();                                  return 0;
        case 12: {
			#define PAGE_SIZE 0x1000

    		static u32 user_heap_ptr = 0xE0000000;
    		static u32 user_heap_mapped_end = 0xE0000000;

			u32 old = user_heap_ptr;

			if (arg1 > 0xFFFFFFFF - old) return -1;

			u32 new_ptr = old + arg1;

			if (new_ptr > 0xF0000000) return -1;

			u32 required_end = (new_ptr + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

			for(u32 addr = user_heap_mapped_end; addr < required_end; addr += PAGE_SIZE)
			{
				u32 frame = alloc_page_frame();
			    if (!frame) return -1;
			    if (map_user_page(addr, frame) < 0) return -1;
				user_heap_mapped_end = addr + PAGE_SIZE;
			}

			user_heap_ptr = new_ptr;
			user_heap_mapped_end = required_end;
			return old;
        }
		case 13: {
    		pcb_t *child = spawn_app("editor");
    		if (!child) return -1;
    		while (child->state != PROC_FREE) yield();
    		return 0;
		}
        case 14: kvga_write_char((int)arg1, (int)arg2, (char)(arg3 & 0xFF), (uint8_t)(arg3 >> 8)); return 0;
        case 15: kvga_set_cursor((int)arg1, (int)arg2);           return 0;
        case 16: kvga_clear_to_eol((int)arg1, (int)arg2);         return 0;
        case 17: return 0; /* fill_rect stub — reserved */
        case 18: vga13_put_pixel((int)arg1, (int)arg2, arg3);        return 0;
        case 19: return fs_list_to_buf((char*)arg1, (int)arg2);
        case 20: editorRun((const char*)arg1);                      return 0;
        case 21:
			if (current != foreground) return (u32)-1;
			return (u32)kbd_poll();
        case 22: return jiffies;
		case 23: return mouse_x | (mouse_y << 12) | (mouse_buttons << 24);
		case 24: yield(); 											return 0;
		case 25: {
            pcb_t *child = spawn_app((const char*)arg1);
    		return child ? child->id : -1;
		}
		case 26: compose(); return 0;
        default:
            kprintf("unknown syscall %d\n", syscall_num);
            return 0xFFFFFFFF;
    }
}

/* =========================================================
 * PS2
 * ========================================================= */
static void ps2_wait_write(void) { while (read_port(0x64) & 0x02); }
static void ps2_wait_read(void) { while (!(read_port(0x64) & 0x01)); }


static void mouse_write(u8 b) {
    ps2_wait_write(); write_port(0x64, 0xD4);
    ps2_wait_write(); write_port(0x60, b);
    ps2_wait_read(); read_port(0x60);
}

void mouse_init(void) {
    asm volatile("cli");
    ps2_wait_write(); write_port(0x64, 0xA8);

    ps2_wait_write(); write_port(0x64, 0x20);
    ps2_wait_read();
    u8 cfg = read_port(0x60);
    cfg = (cfg | 0x02) & ~0x20;
    ps2_wait_write(); write_port(0x64, 0x60);
    ps2_wait_write(); write_port(0x60, cfg);

    mouse_write(0xF6);
    mouse_write(0xF4);
    asm volatile("sti");
}

/* =========================================================
 * kernel_main
 * ========================================================= */

static void copy_binary(u8 *dst, char *start, char *end, u32 max)
{
	u32 len = end - start;

	if (len > max) {
		serial_print("binary too big for its page!\n");
		while (1) asm volatile("cli; hlt");
	}

	for (u32 i = 0; i < len; i++) dst[i] = start[i];
}



void kernel_main(uint32_t mb_magic, uint32_t mb_addr)
{
    serial_print("[1] kernel_main entered\n");

    /* Parse framebuffer info before anything else */
    multiboot_info_t *mb = (multiboot_info_t*)mb_addr;
    serial_print("[2] mb ptr set\n");

    if (mb && (mb->flags & (1 << 12))) {
        fb_phys_addr = (uint32_t)mb->framebuffer_addr;
        fb_pitch     = mb->framebuffer_pitch;
        fb_width     = mb->framebuffer_width;
        fb_height    = mb->framebuffer_height;
        fb_bpp       = mb->framebuffer_bpp;
        serial_print("[3] fb fields parsed\n");
    } else {
        serial_print("[3] no fb in multiboot (bit 12 not set)\n");
    }

    serial_print("[3] flags="); serial_hex(mb ? mb->flags : 0);
    serial_print(" fb_addr="); serial_hex(fb_phys_addr);
    serial_print(" w="); serial_hex(fb_width);
    serial_print(" h="); serial_hex(fb_height);
    serial_print(" pitch="); serial_hex(fb_pitch);
    serial_print(" bpp="); serial_hex(fb_bpp);
    serial_print("\n");

    clear_screen();
    serial_print("[4] clear_screen done\n");

    gdt_init();
    serial_print("[5] gdt_init done\n");

    paging_alloc_init();
	serial_print("kernel_end="); serial_hex((u32)&kernel_end); serial_print("\n");
    serial_print("[6] paging_alloc_init done\n");

	reserve_table_pool();
	serial_print("[6b] table pool reserved\n");

    init_paging();
    serial_print("[7] init_paging done\n");

	for (int s = 1; s < MAX_PROCS; s++) map_user_page(SLOT_BASE(s), alloc_page_frame());

    /* --- Init VGA 13H --- */
    if (fb_phys_addr) {
        serial_print("[8] mapping framebuffer...\n");
        uint32_t fb_size = fb_pitch * fb_height;
        serial_print("    fb_size="); serial_hex(fb_size); serial_print("\n");
        for (uint32_t off = 0; off < fb_size; off += 0x1000) {
            uint32_t addr    = fb_phys_addr + off;
            uint32_t dir_idx = addr >> 22;
            uint32_t tbl_idx = (addr >> 12) & 0x3FF;

            if (!(page_directory[dir_idx] & 1)) {
                u32 new_tbl = alloc_page_frame();
                u32 *t = (u32*)new_tbl;
                for (int i = 0; i < 1024; i++) t[i] = 0;
                page_directory[dir_idx] = new_tbl | 3;
            }
            u32 *tbl = (u32*)(page_directory[dir_idx] & ~0xFFF);
            tbl[tbl_idx] = addr | 3;
        }
        asm volatile("mov %%cr3, %%eax; mov %%eax, %%cr3" ::: "eax");
        serial_print("[9] fb mapped, calling vga13_init\n");
        vga13_init(fb_phys_addr, fb_pitch, fb_width, fb_height);
        serial_print("[10] vga13_init done\n");
    } else {
        serial_print("[8] fb_phys_addr=0, skipping fb map\n");
    }

    serial_print("[11] mapping user pages\n");

    /* --- Terminal binary @ 0x50000000 (8 code pages + 1 stack) --- */
    for (int p = 0; p < 8; p++)
        map_user_page(0x50000000 + p * 0x1000, alloc_page_frame());
    map_user_page(0x51000000, alloc_page_frame());
    zero_region((u8*)0x50000000, 8 * 4096);
    copy_binary((u8*)0x50000000, _binary_user_terminal_flat_start, _binary_user_terminal_flat_end, 8 * 4096);
    serial_print("[11b] terminal mapped\n");

    /* --- User test binary @ 0xA0000000 --- */
    map_user_page(0xA0000000, alloc_page_frame());
    map_user_page(0xB0000000, alloc_page_frame());
    copy_binary((u8*)0xA0000000, _binary_user_flat_start, _binary_user_flat_end, 4096);
    serial_print("[12] user binary mapped\n");

    /* --- Shared IPC page @ 0xF0000000 --- */
    map_user_page(0xF0000000, alloc_page_frame());
    zero_region((u8*)0xF0000000, 4096);
    serial_print("[13] IPC page mapped\n");

    /* --- Shell binary @ 0xC0000000 --- */
    for (int p = 0; p < 12; p++)
        map_user_page(0xC0000000 + p * 0x1000, alloc_page_frame());
    map_user_page(0xD0000000, alloc_page_frame());
    zero_region((u8*)0xC0000000, 12 * 4096);
    copy_binary((u8*)0xC0000000, _binary_user_shell_flat_start, _binary_user_shell_flat_end, 12 * 4096);
    serial_print("[15] shell mapped\n");

	map_user_page(0x52000000, alloc_page_frame());
	map_user_page(0xE0000000, alloc_page_frame());
	map_user_page(0x90000000, alloc_page_frame());
	for (int p = 1; p < 300; p++) {
    	map_user_page(0x52000000 + p * 0x1000, alloc_page_frame());
		map_user_page(0x90000000 + p * 0x1000, alloc_page_frame());
	}

	for (int s = 1; s < MAX_PROCS; s++)
	{
    for (int p = 0; p < EDITOR_CODE_PAGES; p++)
      map_user_page(SLOT_CODE(s) + p * 0x1000, alloc_page_frame());
    map_user_page(SLOT_STACK(s), alloc_page_frame());
    for (int p = 0; p < WINDOW_SURFACE_PAGES; p++)
      map_user_page(SLOT_SURFACE(s) + p * 0x1000, alloc_page_frame());
	}

    /* --- Hardware init --- */
	serial_print("next frame: "); serial_hex(alloc_page_frame()); serial_print("\n");
    idt_init();
    serial_print("[16] idt_init done\n");
    pit_init();
    serial_print("[17] pit_init done\n");
    write_port(0x21, read_port(0x21) & ~0x01);
    asm volatile("sti");
    serial_print("[18] interrupts enabled\n");
    kbd_init();
    kbd_enable();
    serial_print("[19] kbd init done\n");
    mouse_init();
    write_port(0x21, read_port(0x21) & ~0x04);   // master
    write_port(0xA1, read_port(0xA1) & ~0x10);   // slave
    serial_print("[19.5] mouse init done\n");

    /* --- Software init --- */
    init_dynamic_mem();
    serial_print("[20] heap init done\n");
    fs_init();
    fs_create_file("editor");
    uint32_t size = _binary_user_editor_flat_end - _binary_user_editor_flat_start;
	if (size > 12 * 4096)
	{
		serial_print("binary too big for its pages\n");
		while (1) asm volatile("cli; hlt");
	}
    fs_write_file("editor", _binary_user_editor_flat_start, size);
    serial_print("[21] fs init done\n");
    serial_print("[22] pre-clear: pitch=");
    serial_hex(fb_pitch);
    serial_print(" w=");
    serial_hex(fb_width);
    serial_print(" h=");
    serial_hex(fb_height);
    serial_print("\n");
    vga13_clear(0x00000000U);
    serial_print("[23] clear done, launching terminal\n");
	pcb_t *p = proc_create(0x50000000, 0x51000FF0);
	p->surface = (u32 *)0x52000000;
	p->win_x = 40;
	p->win_y = 40;
    p->win_w = 400;
    p->win_h = 240;
	current = p;
	terminal_proc = p;
	foreground = p;
	default_tss.esp0 = current->kstack_top;
    jump_to_terminal();

    while (1);
}
