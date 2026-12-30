/* Open-addressing hash tables with linear probing. Capacity grows by half
 * when the table is 75% full, so memory stays compact while keeping probe
 * chains short. Empty slots are marked by an all-zero key, with the zero key
 * itself tracked out of band, eliminating the separate occupancy bitmap. */
#ifndef HASHTAB_H
#define HASHTAB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint8_t key[16];
	uint32_t val;
} ht16_slot;

/* 16-byte keys that are already uniform (SHA-256 / SipHash-128) -> uint32. */
typedef struct {
	ht16_slot *slots;
	size_t cap, len;
	uint32_t zero_val;
	bool has_zero;
} ht16;

void ht16_init(ht16 *t);
void ht16_free(ht16 *t);
bool ht16_get(const ht16 *t, const uint8_t key[16], uint32_t *val);
/* Returns true and the existing value if key is present; otherwise inserts
 * val and returns false. */
bool ht16_get_or_put(ht16 *t, const uint8_t key[16], uint32_t val, uint32_t *out);
/* Room for n entries without growing, so a table of known size is
 * allocated once instead of holding old and new arrays while it grows. */
void ht16_reserve(ht16 *t, size_t n);

/* uint64 keys -> uint32. */
typedef struct {
	uint64_t *keys;
	uint32_t *vals;
	size_t cap, len;
	uint32_t zero_val;
	bool has_zero;
} ht64;

void ht64_init(ht64 *t);
void ht64_free(ht64 *t);
bool ht64_get(const ht64 *t, uint64_t key, uint32_t *val);
bool ht64_get_or_put(ht64 *t, uint64_t key, uint32_t val, uint32_t *out);
/* Room for n entries without growing (a table of known most size is then
 * never held twice while it grows). */
void ht64_reserve(ht64 *t, size_t n);

#endif
