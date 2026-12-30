#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "compat.h"

#include "cmds.h"
#include "dtoa.h"
#include "mmdb_enc.h"

command *const all_commands[] = {&cmd_completion, &cmd_diff, &cmd_export, &cmd_import, &cmd_inspect,
				 &cmd_metadata,	  &cmd_read, &cmd_shrink, &cmd_stats,  &cmd_verify};
const int ncommands = (int)(sizeof all_commands / sizeof all_commands[0]);

void missing_flag(command *c, const char *msg)
{
	printf("Error: %s\n", msg);
	command_help(c, stdout);
	fflush(stdout);
	exit(1);
}

const dnode *extract_field(const dnode *v, const char *path)
{
	const char *p = path;
	for (;;) {
		const char *dot = strchr(p, '.');
		size_t n = dot ? (size_t)(dot - p) : strlen(p);
		if (v->kind != T_MAP)
			return NULL;
		const dnode *next = NULL;
		for (uint32_t i = 0; i < v->n; i++) {
			const dnode *k = &v->items[2 * i];
			if (k->n == n && memcmp(k->s, p, n) == 0) {
				next = &v->items[2 * i + 1];
				break;
			}
		}
		if (!next)
			return NULL;
		v = next;
		if (!dot)
			return v;
		p = dot + 1;
	}
}

/* strconv.FormatFloat(f, 'g', -1, bits), which fmt's %v uses. */
static void go_float_g(double f, int bits, buf_t *out)
{
	if (bits == 32)
		f = (double)(float)f;
	if (isnan(f)) {
		buf_append(out, "NaN", 3);
		return;
	}
	if (isinf(f)) {
		buf_append(out, f > 0 ? "+Inf" : "-Inf", 4);
		return;
	}
	if (f == 0) {
		buf_append(out, signbit(f) ? "-0" : "0", signbit(f) ? 2 : 1);
		return;
	}
	char tmp[64];
	char *p = tmp;
	if (signbit(f)) {
		*p++ = '-';
		f = -f;
	}
	uint64_t sig;
	int32_t exp10;
	dtoa_shortest(f, bits, &sig, &exp10);
	char rev[24];
	int nd = 0;
	do {
		rev[nd++] = (char)('0' + (sig % 10));
		sig /= 10;
	} while (sig);
	char digits[24];
	for (int i = 0; i < nd; i++)
		digits[i] = rev[nd - 1 - i];
	int32_t exp = exp10 + nd - 1;
	/* shortest 'g' switches to %e below 1e-4 and from 1e6 on */
	if (exp < -4 || exp >= 6) {
		*p++ = digits[0];
		if (nd > 1) {
			*p++ = '.';
			memcpy(p, digits + 1, (size_t)(nd - 1));
			p += nd - 1;
		}
		*p++ = 'e';
		int32_t ae;
		if (exp < 0) {
			*p++ = '-';
			ae = -exp;
		} else {
			*p++ = '+';
			ae = exp;
		}
		if (ae >= 100) {
			*p++ = (char)('0' + ae / 100);
			*p++ = (char)('0' + (ae / 10) % 10);
			*p++ = (char)('0' + ae % 10);
		} else {
			*p++ = (char)('0' + ae / 10);
			*p++ = (char)('0' + ae % 10);
		}
	} else if (exp < 0) {
		*p++ = '0';
		*p++ = '.';
		for (int32_t i = 0; i < -exp - 1; i++)
			*p++ = '0';
		memcpy(p, digits, (size_t)nd);
		p += nd;
	} else if (exp + 1 >= nd) {
		memcpy(p, digits, (size_t)nd);
		p += nd;
		for (int32_t i = 0; i < exp + 1 - nd; i++)
			*p++ = '0';
	} else {
		int32_t ipart = exp + 1;
		memcpy(p, digits, (size_t)ipart);
		p += ipart;
		*p++ = '.';
		memcpy(p, digits + ipart, (size_t)(nd - ipart));
		p += nd - ipart;
	}
	buf_append(out, tmp, (size_t)(p - tmp));
}

void go_sprint(const dnode *v, buf_t *out)
{
	switch (v->kind) {
	case T_STRING:
		buf_append(out, v->s, v->n);
		break;
	case T_UINT16:
	case T_UINT32:
	case T_UINT64:
		buf_append_u64(out, v->u);
		break;
	case T_INT32:
		buf_append_i64(out, (int64_t)v->u);
		break;
	case T_UINT128:
		json_u128(out, v->u_hi, v->u);
		break;
	case T_BOOL:
		buf_append(out, v->u ? "true" : "false", v->u ? 4 : 5);
		break;
	case T_DOUBLE:
		go_float_g(v->f, 64, out);
		break;
	case T_FLOAT:
		go_float_g(v->f, 32, out);
		break;
	case T_BYTES:
		buf_push(out, '[');
		for (uint32_t i = 0; i < v->n; i++) {
			if (i)
				buf_push(out, ' ');
			buf_append_u64(out, v->s[i]);
		}
		buf_push(out, ']');
		break;
	case T_ARRAY:
		buf_push(out, '[');
		for (uint32_t i = 0; i < v->n; i++) {
			if (i)
				buf_push(out, ' ');
			go_sprint(&v->items[i], out);
		}
		buf_push(out, ']');
		break;
	case T_MAP: {
		uint32_t stack[DNODE_SORT_STACK];
		uint32_t *idx = dnode_sort_pairs(v, stack, DNODE_SORT_STACK);
		buf_append(out, "map[", 4);
		for (uint32_t i = 0; i < v->n; i++) {
			if (i)
				buf_push(out, ' ');
			go_sprint(&v->items[2 * idx[i]], out);
			buf_push(out, ':');
			go_sprint(&v->items[2 * idx[i] + 1], out);
		}
		buf_push(out, ']');
		if (idx != stack)
			free(idx);
		break;
	}
	}
}

const char *go_type_name(const dnode *v)
{
	switch (v->kind) {
	case T_STRING:
		return "string";
	case T_UINT16:
	case T_UINT32:
	case T_UINT64:
		return "uint64";
	case T_INT32:
		return "int";
	case T_UINT128:
		return "*big.Int";
	case T_BOOL:
		return "bool";
	case T_DOUBLE:
		return "float64";
	case T_FLOAT:
		return "float32";
	case T_BYTES:
		return "[]uint8";
	case T_ARRAY:
		return "[]interface {}";
	case T_MAP:
		return "map[string]interface {}";
	}
	return "unknown";
}

static int go_class(uint32_t kind)
{
	return kind == T_UINT16 || kind == T_UINT32 ? (int)T_UINT64 : (int)kind;
}

bool go_deep_equal(const dnode *a, const dnode *b)
{
	if (go_class(a->kind) != go_class(b->kind))
		return false;
	switch (a->kind) {
	case T_STRING:
	case T_BYTES:
		return a->n == b->n && (a->n == 0 || memcmp(a->s, b->s, a->n) == 0);
	case T_DOUBLE:
	case T_FLOAT:
		return a->f == b->f;
	case T_UINT128:
		return a->u == b->u && a->u_hi == b->u_hi;
	case T_ARRAY:
		if (a->n != b->n)
			return false;
		for (uint32_t i = 0; i < a->n; i++)
			if (!go_deep_equal(&a->items[i], &b->items[i]))
				return false;
		return true;
	case T_MAP:
		if (a->n != b->n)
			return false;
		for (uint32_t i = 0; i < a->n; i++) {
			const dnode *ka = &a->items[2 * i];
			bool found = false;
			for (uint32_t j = 0; j < b->n; j++) {
				const dnode *kb = &b->items[2 * j];
				if (ka->n == kb->n && memcmp(ka->s, kb->s, ka->n) == 0) {
					if (!go_deep_equal(&a->items[2 * i + 1], &b->items[2 * j + 1]))
						return false;
					found = true;
					break;
				}
			}
			if (!found)
				return false;
		}
		return true;
	default:
		return a->u == b->u;
	}
}

int write_file(const char *path, const uint8_t *p, size_t n)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) {
		err_set("open %s: %s", path, go_strerror(errno));
		return -1;
	}
	while (n) {
		ssize_t w = write(fd, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			err_set("write %s: %s", path, go_strerror(errno));
			close(fd);
			return -1;
		}
		p += w;
		n -= (size_t)w;
	}
	if (close(fd) < 0) {
		err_set("close %s: %s", path, go_strerror(errno));
		return -1;
	}
	return 0;
}
