#include "hashtab.h"

#include <stdlib.h>
#include <string.h>

#include "common.h"

#define MIN_CAP 1024

static inline size_t slot_of(uint64_t h, size_t cap) { return (size_t)(((u128)h * cap) >> 64); }
static inline size_t next_slot(size_t i, size_t cap) { return i + 1 == cap ? 0 : i + 1; }

static inline void load_key16(const uint8_t *k, uint64_t *k0, uint64_t *k1)
{
	memcpy(k0, k, 8);
	memcpy(k1, k + 8, 8);
}

static inline uint64_t mix64(uint64_t x)
{
	x += 0x9e3779b97f4a7c15ULL;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return x ^ (x >> 31);
}

static size_t grown(size_t cap) { return cap < MIN_CAP ? MIN_CAP : cap + cap / 2; }

/* ---- ht16 ---- */

static void ht16_alloc(ht16 *t, size_t cap)
{
	t->cap = cap;
	t->slots = xcalloc(cap, sizeof *t->slots);
}

void ht16_init(ht16 *t) { memset(t, 0, sizeof *t); }

void ht16_free(ht16 *t)
{
	free(t->slots);
	memset(t, 0, sizeof *t);
}

static inline size_t ht16_find(const ht16 *t, uint64_t k0, uint64_t k1, bool *found)
{
	size_t cap = t->cap;
	size_t i = slot_of(k0, cap);
	const ht16_slot *slots = t->slots;
	for (;;) {
		uint64_t s0, s1;
		load_key16(slots[i].key, &s0, &s1);
		if ((s0 | s1) == 0) {
			*found = false;
			return i;
		}
		if (s0 == k0 && s1 == k1) {
			*found = true;
			return i;
		}
		i = next_slot(i, cap);
	}
}

static void ht16_rehash_to(ht16 *t, size_t cap)
{
	ht16 old = *t;
	ht16_alloc(t, cap);
	t->has_zero = old.has_zero;
	t->zero_val = old.zero_val;
	t->len = old.has_zero ? 1 : 0;
	ht16_slot *slots = t->slots;
	for (size_t i = 0; i < old.cap; i++) {
		uint64_t k0, k1;
		load_key16(old.slots[i].key, &k0, &k1);
		if ((k0 | k1) == 0)
			continue;
		size_t j = slot_of(k0, cap);
		for (;;) {
			uint64_t s0, s1;
			load_key16(slots[j].key, &s0, &s1);
			if ((s0 | s1) == 0)
				break;
			j = next_slot(j, cap);
		}
		slots[j] = old.slots[i];
		t->len++;
	}
	free(old.slots);
}

bool ht16_get(const ht16 *t, const uint8_t key[16], uint32_t *val)
{
	uint64_t k0, k1;
	load_key16(key, &k0, &k1);
	if ((k0 | k1) == 0) {
		if (t->has_zero)
			*val = t->zero_val;
		return t->has_zero;
	}
	if (!t->cap)
		return false;
	bool found;
	size_t i = ht16_find(t, k0, k1, &found);
	if (found)
		*val = t->slots[i].val;
	return found;
}

bool ht16_get_or_put(ht16 *t, const uint8_t key[16], uint32_t val, uint32_t *out)
{
	uint64_t k0, k1;
	load_key16(key, &k0, &k1);
	if ((k0 | k1) == 0) {
		if (t->has_zero) {
			*out = t->zero_val;
			return true;
		}
		t->has_zero = true;
		t->zero_val = val;
		t->len++;
		*out = val;
		return false;
	}
	if (!t->cap)
		ht16_alloc(t, MIN_CAP);
	bool found;
	size_t i = ht16_find(t, k0, k1, &found);
	if (found) {
		*out = t->slots[i].val;
		return true;
	}
	memcpy(t->slots[i].key, key, 16);
	t->slots[i].val = val;
	t->len++;
	*out = val;
	size_t used = t->len - (size_t)t->has_zero;
	if (used * 4 > t->cap * 3)
		ht16_rehash_to(t, grown(t->cap));
	return false;
}

void ht16_reserve(ht16 *t, size_t n)
{
	size_t cap = n + n / 3 + 1;
	if (cap > t->cap)
		ht16_rehash_to(t, cap < MIN_CAP ? MIN_CAP : cap);
}

/* ---- ht64 ---- */

static void ht64_alloc(ht64 *t, size_t cap)
{
	t->cap = cap;
	t->keys = xcalloc(cap, sizeof *t->keys);
	t->vals = xmalloc(cap * sizeof *t->vals);
}

void ht64_init(ht64 *t) { memset(t, 0, sizeof *t); }

void ht64_free(ht64 *t)
{
	free(t->keys);
	free(t->vals);
	memset(t, 0, sizeof *t);
}

static inline size_t ht64_find(const ht64 *t, uint64_t key, bool *found)
{
	size_t cap = t->cap;
	size_t i = slot_of(mix64(key), cap);
	const uint64_t *keys = t->keys;
	for (;;) {
		uint64_t k = keys[i];
		if (k == 0) {
			*found = false;
			return i;
		}
		if (k == key) {
			*found = true;
			return i;
		}
		i = next_slot(i, cap);
	}
}

static void ht64_rehash_to(ht64 *t, size_t cap)
{
	ht64 old = *t;
	ht64_alloc(t, cap);
	t->has_zero = old.has_zero;
	t->zero_val = old.zero_val;
	t->len = old.has_zero ? 1 : 0;
	uint64_t *keys = t->keys;
	uint32_t *vals = t->vals;
	for (size_t i = 0; i < old.cap; i++) {
		uint64_t k = old.keys[i];
		if (k == 0)
			continue;
		size_t j = slot_of(mix64(k), cap);
		while (keys[j] != 0)
			j = next_slot(j, cap);
		keys[j] = k;
		vals[j] = old.vals[i];
		t->len++;
	}
	free(old.keys);
	free(old.vals);
}

static void ht64_rehash(ht64 *t) { ht64_rehash_to(t, grown(t->cap)); }

void ht64_reserve(ht64 *t, size_t n)
{
	size_t cap = n + n / 3 + 1;
	if (cap > t->cap)
		ht64_rehash_to(t, cap < MIN_CAP ? MIN_CAP : cap);
}

bool ht64_get(const ht64 *t, uint64_t key, uint32_t *val)
{
	if (key == 0) {
		if (t->has_zero)
			*val = t->zero_val;
		return t->has_zero;
	}
	if (!t->cap)
		return false;
	bool found;
	size_t i = ht64_find(t, key, &found);
	if (found)
		*val = t->vals[i];
	return found;
}

bool ht64_get_or_put(ht64 *t, uint64_t key, uint32_t val, uint32_t *out)
{
	if (key == 0) {
		if (t->has_zero) {
			*out = t->zero_val;
			return true;
		}
		t->has_zero = true;
		t->zero_val = val;
		t->len++;
		*out = val;
		return false;
	}
	if (!t->cap)
		ht64_alloc(t, MIN_CAP);
	bool found;
	size_t i = ht64_find(t, key, &found);
	if (found) {
		*out = t->vals[i];
		return true;
	}
	t->keys[i] = key;
	t->vals[i] = val;
	t->len++;
	*out = val;
	size_t used = t->len - (size_t)t->has_zero;
	if (used * 4 > t->cap * 3)
		ht64_rehash(t);
	return false;
}
