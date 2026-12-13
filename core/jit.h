// license:GPL-2.0+
// copyright-holders:Segher Boessenkool, Ryan Holtz, David Haywood, Team Europe
#ifndef JIT_H
#define JIT_H
#include <stdint.h>

typedef struct {
	uint32_t *code_host;      /* where the compiler writes code */
	uint32_t code_target;     /* address the code runs at */
	uint32_t code_size;
	uint32_t h_read, h_write; /* helper entry points (target addresses) */
	uint32_t h_read3;         /* like h_read but returns the value in r3 */
	uint32_t h_readn[10];     /* optional: like h_read3 but value in rN (N = 4..9); 0 = use a generated stub */
	uint32_t h_link;          /* jit_link_c (or a stand-in for testing) */
	uint32_t *thunk_host;     /* optional fast memory for the shared slow-path thunks (0 = in the code buffer) */
	uint32_t thunk_target, thunk_size;
	uint32_t htab_target;     /* address of the block hash as seen by generated code */
	int chain;
	void (*sync_code)(void *p, uint32_t len);
	void (*run_block)(uint32_t code);
} jit_cfg_t;

typedef struct {
	uint32_t blocks, guest_ops, code_bytes, cold_bytes, flushes, errors, idle_loops;
	uint32_t interp_ops, block_runs, links, irq_spin;
} jit_stats_t;

extern jit_cfg_t jit_cfg;
extern jit_stats_t jit_stats;
extern int jit_disabled;
void jit_init(void);
void jit_flush(void);
uint32_t jit_lookup(uint32_t lpc);
void jit_interp_hist(uint32_t lpc);
uint32_t jit_link_c(uint32_t site, uint32_t lpc);
void *jit_htab_host(void);
uint32_t jit_htab_size(void);

#endif
