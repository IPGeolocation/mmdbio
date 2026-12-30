/* Unit tests: address parsing and formatting, Go's number formatting, the
 * flag parser, field types, record templates' literals, lists and trimming,
 * the JSON writer, CSV/TSV cells and rows, the prefix a lookup reports, and
 * the random address stream. Prints failures and a "N passed, M failed"
 * line; exits 1 on any failure. */
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cmds.h"
#include "dtoa.h"
#include "flags.h"
#include "hashtab.h"
#include "jsonw.h"
#include "mmdb_enc.h"
#include "netaddr.h"
#include "rows.h"
#include "sha256.h"
#include "shrink.h"
#include "tabular.h"
#include "tmpl.h"
#include "utf8.h"

static int passed, failed;

#define CHECK(cond, ...)                                              \
	do {                                                          \
		if (cond) {                                           \
			passed++;                                     \
		} else {                                              \
			failed++;                                     \
			fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
			fprintf(stderr, __VA_ARGS__);                 \
			fputc('\n', stderr);                          \
		}                                                     \
	} while (0)

static const char *net_text(const char *s)
{
	static char out[200];
	u128 a, b;
	bool four;
	if (!parse_network(s, strlen(s), &a, &b, &four))
		return "invalid";
	char x[64], y[64];
	snprintf(out, sizeof out, "%s-%s%s", fmt_ip(a, four, x), fmt_ip(b, four, y), four ? " v4" : "");
	return out;
}

static void test_networks(void)
{
	struct {
		const char *in, *want;
	} cases[] = {
		{"1.2.3.0/24", "1.2.3.0-1.2.3.255 v4"},
		{"1.2.3.77/24", "1.2.3.0-1.2.3.255 v4"}, /* host bits cleared, as net.ParseCIDR does */
		{" 8.8.8.8 ", "8.8.8.8-8.8.8.8 v4"},
		{"10.0.0.1 - 10.0.0.9", "10.0.0.1-10.0.0.9 v4"},
		{"2001:db8::/32", "2001:db8::-2001:db8:ffff:ffff:ffff:ffff:ffff:ffff"},
		{"::ffff:1.2.3.0/120", "1.2.3.0-1.2.3.255 v4"},
		{"::ffff:1.2.3.4", "1.2.3.4-1.2.3.4 v4"},
		{"16777216", "1.0.0.0-1.0.0.0 v4"},
		{"16777216-16777471", "1.0.0.0-1.0.0.255 v4"},
		{"4294967296", "::1:0:0-::1:0:0"},
		{"0.0.0.0/0", "0.0.0.0-255.255.255.255 v4"},
		{"::/0", "::-ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"},
		{"01.2.3.4", "invalid"},
		{"1.2.3.0/33", "invalid"},
		{"1.2.3", "invalid"},
		{"fe80::1%eth0", "invalid"},
		{"", "invalid"},
		{"1.2.3.4/", "invalid"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		const char *got = net_text(cases[i].in);
		CHECK(strcmp(got, cases[i].want) == 0, "parse_network(%s) = %s, want %s", cases[i].in, got, cases[i].want);
	}
	char n[80];
	CHECK(strcmp(fmt_net((u128)0x01020300, 120, n), "1.2.3.0/24") == 0, "fmt_net v4: %s", n);
	CHECK(strcmp(fmt_net((u128)0x20010db8 << 96, 32, n), "2001:db8::/32") == 0, "fmt_net v6: %s", n);
	CHECK(strcmp(fmt_net(0, 64, n), "::/64") == 0, "fmt_net above ::/96: %s", n);
}

typedef struct {
	char out[4096];
	size_t len;
} cidr_list;

static void collect(void *ctx, u128 ip, int bits)
{
	cidr_list *l = ctx;
	char n[80];
	l->len += (size_t)snprintf(l->out + l->len, sizeof l->out - l->len, "%s ", fmt_net(ip, bits, n));
}

static void test_cidrs(void)
{
	struct {
		const char *range, *want;
	} cases[] = {
		{"1.2.3.0-1.2.3.255", "1.2.3.0/24 "},
		{"1.2.3.1-1.2.3.6", "1.2.3.1/32 1.2.3.2/31 1.2.3.4/31 1.2.3.6/32 "},
		{"0.0.0.0-255.255.255.255", "0.0.0.0/0 "},
		{"::-ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", "::/0 "},
		{"10.0.0.255-10.0.1.0", "10.0.0.255/32 10.0.1.0/32 "},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		u128 a, b;
		bool four;
		parse_network(cases[i].range, strlen(cases[i].range), &a, &b, &four);
		cidr_list l = {0};
		range_cidrs(a, b, collect, &l);
		CHECK(strcmp(l.out, cases[i].want) == 0, "range_cidrs(%s) = %s", cases[i].range, l.out);
	}
}

static void test_numbers(void)
{
	struct {
		double f;
		const char *sprint, *json;
	} cases[] = {
		{37.4056, "37.4056", "37.4056"},
		{-122.0775, "-122.0775", "-122.0775"},
		{1e6, "1e+06", "1000000"},
		{123456, "123456", "123456"},
		{1234567.5, "1.2345675e+06", "1234567.5"},
		{0.0001, "0.0001", "0.0001"},
		{0.00001, "1e-05", "0.00001"},
		{1e-7, "1e-07", "1e-7"},
		{1e21, "1e+21", "1e+21"},
		{1e20, "1e+20", "100000000000000000000"},
		{0, "0", "0"},
		{-2.5, "-2.5", "-2.5"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		dnode d = {.kind = T_DOUBLE, .f = cases[i].f};
		buf_t s = {0}, j = {0};
		go_sprint(&d, &s);
		json_float(&j, cases[i].f, 64);
		CHECK(strcmp(buf_cstr(&s), cases[i].sprint) == 0, "fmt.Sprint(%g) = %s, want %s", cases[i].f, s.p,
		      cases[i].sprint);
		CHECK(strcmp(buf_cstr(&j), cases[i].json) == 0, "json(%g) = %s, want %s", cases[i].f, j.p, cases[i].json);
		buf_free(&s);
		buf_free(&j);
	}
	dnode f = {.kind = T_FLOAT, .f = (double)0.1f};
	buf_t s = {0};
	go_sprint(&f, &s);
	CHECK(strcmp(buf_cstr(&s), "0.1") == 0, "float32 0.1 = %s", s.p);
	buf_free(&s);

	/* Edge-case doubles: -0, NaN, +/-Inf, subnormals, extremes, thresholds */
	struct {
		double f;
		const char *sprint, *json;
	} edges[] = {
		{-0.0, "-0", "-0"},
		{NAN, "NaN", "null"},
		{INFINITY, "+Inf", "null"},
		{-INFINITY, "-Inf", "null"},
		{1e-6, "1e-06", "0.000001"},
		{1e-8, "1e-08", "1e-8"},
		{1e-9, "1e-09", "1e-9"},
		{1e-10, "1e-10", "1e-10"},
		{1e-100, "1e-100", "1e-100"},
		{1e100, "1e+100", "1e+100"},
		{DBL_TRUE_MIN, "5e-324", "5e-324"},
		{-DBL_TRUE_MIN, "-5e-324", "-5e-324"},
		{DBL_MIN, "2.2250738585072014e-308", "2.2250738585072014e-308"},
		{DBL_MAX, "1.7976931348623157e+308", "1.7976931348623157e+308"},
		{-DBL_MAX, "-1.7976931348623157e+308", "-1.7976931348623157e+308"},
		{nextafter(1e-6, 0.0), "9.999999999999997e-07", "9.999999999999997e-7"},
		{nextafter(1e21, 0.0), "9.999999999999999e+20", "999999999999999900000"},
	};
	for (size_t i = 0; i < sizeof edges / sizeof edges[0]; i++) {
		dnode d = {.kind = T_DOUBLE, .f = edges[i].f};
		buf_t sp = {0}, js = {0};
		go_sprint(&d, &sp);
		json_float(&js, edges[i].f, 64);
		CHECK(strcmp(buf_cstr(&sp), edges[i].sprint) == 0, "edge sprint[%zu] = %s, want %s", i, sp.p, edges[i].sprint);
		CHECK(strcmp(buf_cstr(&js), edges[i].json) == 0, "edge json[%zu] = %s, want %s", i, js.p, edges[i].json);
		buf_free(&sp);
		buf_free(&js);
	}

	/* Edge-case float32 values */
	struct {
		float f;
		const char *json;
	} f32_edges[] = {
		{0.0f, "0"},
		{-0.0f, "-0"},
		{0.1f, "0.1"},
		{1e-6f, "0.000001"},
		{1e-7f, "1e-7"},
		{1e20f, "100000000000000000000"},
		{1e21f, "1e+21"},
		{FLT_TRUE_MIN, "1e-45"},
		{FLT_MIN, "1.1754944e-38"},
		{FLT_MAX, "3.4028235e+38"},
		{-FLT_MAX, "-3.4028235e+38"},
	};
	for (size_t i = 0; i < sizeof f32_edges / sizeof f32_edges[0]; i++) {
		buf_t js = {0};
		json_float(&js, (double)f32_edges[i].f, 32);
		CHECK(strcmp(buf_cstr(&js), f32_edges[i].json) == 0, "f32 json[%zu] = %s, want %s", i, js.p,
		      f32_edges[i].json);
		buf_free(&js);
	}

	/* Deterministic PRNG round-trip + shortest-representation check (f64 & f32) */
	rng r;
	rng_seed(&r, 0xfeedfaceULL);
	bool f64_ok = true, f32_ok = true;
	buf_t jb = {0};
	for (int i = 0; i < 5000; i++) {
		uint64_t b64 = rng_next(&r);
		double v;
		memcpy(&v, &b64, 8);
		jb.len = 0;
		json_float(&jb, v, 64);
		const char *txt = buf_cstr(&jb);
		if (isnan(v) || isinf(v)) {
			if (strcmp(txt, "null") != 0)
				f64_ok = false;
		} else {
			char *end = NULL;
			double back = strtod(txt, &end);
			if (*end != 0 || back != v || (v == 0.0 && signbit(back) != signbit(v)))
				f64_ok = false;
			if (v != 0.0) {
				uint64_t sig;
				int32_t exp10;
				dtoa_shortest(fabs(v), 64, &sig, &exp10);
				if (sig >= 10) {
					char t1[64], t2[64];
					snprintf(t1, sizeof t1, "%llue%d", (unsigned long long)(sig / 10), (int)(exp10 + 1));
					snprintf(t2, sizeof t2, "%llue%d", (unsigned long long)(sig / 10 + 1), (int)(exp10 + 1));
					if (strtod(t1, NULL) == fabs(v) || strtod(t2, NULL) == fabs(v))
						f64_ok = false;
				}
			}
		}

		uint32_t b32 = (uint32_t)rng_next(&r);
		float vf;
		memcpy(&vf, &b32, 4);
		jb.len = 0;
		json_float(&jb, (double)vf, 32);
		txt = buf_cstr(&jb);
		if (isnan(vf) || isinf(vf)) {
			if (strcmp(txt, "null") != 0)
				f32_ok = false;
		} else {
			char *end = NULL;
			float back = strtof(txt, &end);
			if (*end != 0 || back != vf || (vf == 0.0f && signbit(back) != signbit(vf)))
				f32_ok = false;
			if (vf != 0.0f) {
				uint64_t sig;
				int32_t exp10;
				dtoa_shortest(fabs((double)vf), 32, &sig, &exp10);
				if (sig >= 10) {
					char t1[64], t2[64];
					snprintf(t1, sizeof t1, "%llue%d", (unsigned long long)(sig / 10), (int)(exp10 + 1));
					snprintf(t2, sizeof t2, "%llue%d", (unsigned long long)(sig / 10 + 1), (int)(exp10 + 1));
					if (strtof(t1, NULL) == fabsf(vf) || strtof(t2, NULL) == fabsf(vf))
						f32_ok = false;
				}
			}
		}
	}
	buf_free(&jb);
	CHECK(f64_ok, "5000 random f64 shortest round-trip");
	CHECK(f32_ok, "5000 random f32 shortest round-trip");
}

static void test_flags(void)
{
	flag fl[] = {
		{.name = "db", .type = F_STRING},
		{.name = "in", .shorthand = 'i', .type = F_STRING},
		{.name = "json", .type = F_BOOL},
		{.name = "aggregate", .type = F_BOOL, .def = "true"},
		{.name = "fields", .type = F_LIST},
		{.name = "where", .type = F_ARRAY},
		{.name = "family", .type = F_INT, .def = "0"},
	};
	command c = {.name = "t", .use = "t", .short_desc = "t", .flags = fl, .nflags = 7};
	char *argv[] = {"--db=x.mmdb", "-i", "in.csv", "--json", "--aggregate=false", "--fields", "a,b",
			"--fields=c",  "--where", "x=1,2", "--where", "y>3", "--family", "4", "pos", "--", "--db"};
	int n;
	int rc = flags_parse(&c, 17, argv, &n);
	CHECK(rc == 0, "parse rc %d", rc);
	CHECK(strcmp(flag_get(&c, "db")->str, "x.mmdb") == 0, "db");
	CHECK(strcmp(flag_get(&c, "in")->str, "in.csv") == 0, "shorthand");
	CHECK(flag_get(&c, "json")->b && !flag_get(&c, "aggregate")->b, "bools");
	strlist *f = &flag_get(&c, "fields")->list;
	CHECK(f->n == 3 && strcmp(f->v[2], "c") == 0, "list split and repeated: %zu", f->n);
	strlist *w = &flag_get(&c, "where")->list;
	CHECK(w->n == 2 && strcmp(w->v[0], "x=1,2") == 0, "array keeps commas");
	CHECK(flag_get(&c, "family")->i == 4, "int");
	CHECK(n == 2 && strcmp(argv[0], "pos") == 0 && strcmp(argv[1], "--db") == 0, "positional after --");
	char *bad[] = {"--nope"};
	fflush(stderr);
	CHECK(flags_parse(&c, 1, bad, &n) < 0, "unknown flag fails");
	char *help[] = {"-h"};
	CHECK(flags_parse(&c, 1, help, &n) == 1, "-h asks for help");
	char *missing[] = {"--db"};
	CHECK(flags_parse(&c, 1, missing, &n) < 0, "a string flag needs a value");
	char *fresh[] = {"--db", "y"};
	flags_parse(&c, 2, fresh, &n);
	CHECK(flag_get(&c, "aggregate")->b && !flag_get(&c, "fields")->set, "defaults come back on each parse");
	for (int i = 0; i < 7; i++)
		strlist_free(&fl[i].list);
}

static const char *conv(const char *s, vtype t)
{
	static char out[200];
	arena a;
	arena_init(&a);
	mval v;
	bool omit;
	char why[200];
	if (conv_text((const uint8_t *)s, strlen(s), t, ',', false, &a, &v, &omit, why, sizeof why) < 0) {
		snprintf(out, sizeof out, "error");
	} else if (omit) {
		snprintf(out, sizeof out, "omit");
	} else {
		switch (v.type) {
		case T_STRING:
			snprintf(out, sizeof out, "string:%.*s", (int)v.n, (const char *)v.s);
			break;
		case T_UINT16:
		case T_UINT32:
		case T_UINT64:
			snprintf(out, sizeof out, "u%d:%llu", v.type == T_UINT16 ? 16 : v.type == T_UINT32 ? 32 : 64,
				 (unsigned long long)v.u);
			break;
		case T_UINT128:
			snprintf(out, sizeof out, "u128:%llu:%llu", (unsigned long long)v.u_hi, (unsigned long long)v.u);
			break;
		case T_INT32:
			snprintf(out, sizeof out, "i32:%d", (int32_t)v.u);
			break;
		case T_DOUBLE:
			snprintf(out, sizeof out, "double:%g", v.f);
			break;
		case T_FLOAT:
			snprintf(out, sizeof out, "float:%g", v.f);
			break;
		case T_BOOL:
			snprintf(out, sizeof out, "bool:%d", (int)v.u);
			break;
		case T_ARRAY: {
			size_t k = (size_t)snprintf(out, sizeof out, "array:");
			for (uint32_t i = 0; i < v.n; i++)
				k += (size_t)snprintf(out + k, sizeof out - k, "%s%.*s", i ? "|" : "", (int)v.items[i].n,
						      (const char *)v.items[i].s);
			break;
		}
		default:
			snprintf(out, sizeof out, "type %d", v.type);
		}
	}
	arena_free(&a);
	return out;
}

static void test_types(void)
{
	struct {
		const char *in;
		vtype t;
		const char *want;
	} cases[] = {
		{"abc", VT_NONE, "string:abc"},
		{"", VT_STRING, "string:"},
		{"65535", VT_UINT16, "u16:65535"},
		{"65536", VT_UINT16, "error"},
		{" 42 ", VT_UINT32, "u32:42"},
		{"-1", VT_UINT32, "error"},
		{"", VT_UINT32, "omit"},
		{"18446744073709551615", VT_UINT64, "u64:18446744073709551615"},
		{"18446744073709551616", VT_UINT128, "u128:1:0"},
		{"-2147483648", VT_INT32, "i32:-2147483648"},
		{"2147483648", VT_INT32, "error"},
		{"1.5e3", VT_DOUBLE, "double:1500"},
		{"x", VT_DOUBLE, "error"},
		{"0.25", VT_FLOAT, "float:0.25"},
		{"Yes", VT_BOOL, "bool:1"},
		{"0", VT_BOOL, "bool:0"},
		{"maybe", VT_BOOL, "error"},
		{"[a, 'b', \"c\",]", VT_ARRAY, "array:a|b|c"},
		{"", VT_ARRAY, "array:"},
		{"12", VT_AUTO, "u32:12"},
		{"-7", VT_AUTO, "i32:-7"},
		{"007", VT_AUTO, "string:007"},
		{"3.25", VT_AUTO, "double:3.25"},
		{"TRUE", VT_AUTO, "bool:1"},
		{"1.2.3.4", VT_AUTO, "string:1.2.3.4"},
		{"4294967296", VT_AUTO, "u64:4294967296"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		const char *got = conv(cases[i].in, cases[i].t);
		CHECK(strcmp(got, cases[i].want) == 0, "conv(\"%s\", %s) = %s, want %s", cases[i].in, vtype_name(cases[i].t),
		      got, cases[i].want);
	}
}

/* a value as compact text: strings bare, maps {k=v,...}, arrays [a|b] */
static void show(buf_t *b, const mval *v)
{
	switch (v->type) {
	case T_STRING:
		buf_printf(b, "%.*s", (int)v->n, (const char *)v->s);
		break;
	case T_UINT16:
	case T_UINT32:
	case T_UINT64:
		buf_printf(b, "u:%llu", (unsigned long long)v->u);
		break;
	case T_INT32:
		buf_printf(b, "i:%d", (int32_t)v->u);
		break;
	case T_DOUBLE:
		buf_printf(b, "d:%g", v->f);
		break;
	case T_BOOL:
		buf_printf(b, "b:%d", (int)v->u);
		break;
	case T_ARRAY:
		buf_printf(b, "[");
		for (uint32_t i = 0; i < v->n; i++) {
			if (i)
				buf_printf(b, "|");
			show(b, &v->items[i]);
		}
		buf_printf(b, "]");
		break;
	case T_MAP:
		buf_printf(b, "{");
		for (uint32_t i = 0; i < v->n; i++) {
			buf_printf(b, "%s%.*s=", i ? "," : "", (int)v->items[2 * i].n, (const char *)v->items[2 * i].s);
			show(b, &v->items[2 * i + 1]);
		}
		buf_printf(b, "}");
		break;
	default:
		buf_printf(b, "type %d", v->type);
	}
}

static void test_template_values(void)
{
	struct {
		const char *in, *want;
	} lits[] = {
		{"['1.2.3.0/24', \"2001:db8::/32\"]", "[1.2.3.0/24|2001:db8::/32]"},
		{"[]", "[]"},
		{" [1, -2, 2.5, True, False, None,] ", "[u:1|i:-2|d:2.5|b:1|b:0|]"},
		{"({'b': 'x', 'a': 'y'},)", "[{a=y,b=x}]"},
		{"{'k': 1, 'k': 2}", "{k=u:2}"},
		{"{'as': 'AS1', 'name': 'Caf\\xe9 \\u00e9\\n'}", "{as=AS1,name=Caf\xc3\xa9 \xc3\xa9\n}"},
		{"[u'py2', 10L]", "[py2|u:10]"},
		{"{\"json\": [true, null]}", "{json=[b:1|]}"},
		{"{'perl' => 'hash'}", "{perl=hash}"},
		{"'it''s'", "error"},
		{"['a'", "error"},
		{"[1 2]", "error"},
		{"{1: }", "error"},
		{"abc", "error"},
		{"['a'] x", "error"},
	};
	for (size_t i = 0; i < sizeof lits / sizeof lits[0]; i++) {
		arena a;
		arena_init(&a);
		mval v;
		char why[200];
		buf_t b = {0};
		if (tmpl_parse_literal((const uint8_t *)lits[i].in, strlen(lits[i].in), &a, &v, why, sizeof why) < 0)
			buf_printf(&b, "error");
		else
			show(&b, &v);
		CHECK(strcmp(buf_cstr(&b), lits[i].want) == 0, "literal %s = %s, want %s", lits[i].in, b.p, lits[i].want);
		buf_free(&b);
		arena_free(&a);
	}
	struct {
		const char *in, *want;
	} lists[] = {
		{"[A,B,C]", "[A|B|C]"},
		{" [ A , 'B' ,\"C\" ] ", "[A|B|C]"},
		{"[\"a,b\",c]", "[a|b|c]"}, /* Perl splits inside quotes too */
		{"[A,,B]", "[A||B]"},
		{"[A,B,,]", "[A|B]"},
		{"[\"\"]", "[]"},
		{"[]", "[]"},
		{"", "[]"},
		{"A", "[A]"},
		{"[A", "[A]"},
		{"'x\"", "[x]"},
	};
	for (size_t i = 0; i < sizeof lists / sizeof lists[0]; i++) {
		arena a;
		arena_init(&a);
		mval v;
		buf_t b = {0};
		tmpl_parse_list((const uint8_t *)lists[i].in, strlen(lists[i].in), &a, &v);
		show(&b, &v);
		/* an empty item shows as nothing between bars; [""] is one empty item */
		const char *want = strcmp(lists[i].in, "[\"\"]") == 0 ? "[]" : lists[i].want;
		CHECK(strcmp(buf_cstr(&b), want) == 0 && (strcmp(lists[i].in, "[\"\"]") != 0 || v.n == 1),
		      "list %s = %s (%u items), want %s", lists[i].in, b.p, v.n, want);
		buf_free(&b);
		arena_free(&a);
	}
	struct {
		const char *in, *want;
	} trims[] = {
		{"  a b \t", "a b"},
		{"\xC2\xA0x\xE3\x80\x80", "x"},
		{"\xE2\x80\x83 \r\n", ""},
		{"\xC3\xA9 ", "\xC3\xA9"},
		{"\xC2\x85y\xC2\x85", "y"},
		{"\xC2\xADz", "\xC2\xADz"}, /* a soft hyphen is not white space */
	};
	for (size_t i = 0; i < sizeof trims / sizeof trims[0]; i++) {
		const uint8_t *s = (const uint8_t *)trims[i].in;
		size_t n = strlen(trims[i].in);
		tmpl_trim(&s, &n);
		CHECK(n == strlen(trims[i].want) && memcmp(s, trims[i].want, n) == 0, "trim case %zu = \"%.*s\"", i, (int)n,
		      (const char *)s);
	}
}

static void test_json_writer(void)
{
	dnode leaf = {.kind = T_STRING, .s = (const uint8_t *)"<a&b>", .n = 5};
	dnode num = {.kind = T_UINT32, .u = 7};
	dnode empty_map = {.kind = T_MAP, .n = 0}, empty_arr = {.kind = T_ARRAY, .n = 0};
	dnode arr_items[2] = {num, leaf};
	dnode arr = {.kind = T_ARRAY, .n = 2, .items = arr_items};
	dnode items[8] = {
		{.kind = T_STRING, .s = (const uint8_t *)"z", .n = 1}, arr,
		{.kind = T_STRING, .s = (const uint8_t *)"a", .n = 1}, empty_map,
		{.kind = T_STRING, .s = (const uint8_t *)"m", .n = 1}, empty_arr,
		{.kind = T_STRING, .s = (const uint8_t *)"\xff", .n = 1}, num,
	};
	dnode m = {.kind = T_MAP, .n = 4, .items = items};
	buf_t out = {0};
	jw_value(&out, &m, "", 0);
	const char *want = "{\n  \"a\": {},\n  \"m\": [],\n  \"z\": [\n    7,\n    \"\\u003ca\\u0026b\\u003e\"\n  ],\n"
			   "  \"\\ufffd\": 7\n}";
	CHECK(strcmp(buf_cstr(&out), want) == 0, "MarshalIndent:\n%s", out.p);
	buf_free(&out);
}

static const char *csv_row(char delim, const char *a, const char *b)
{
	static buf_t out;
	out.len = 0;
	const char *cells[2] = {a, b};
	size_t lens[2] = {strlen(a), strlen(b)};
	row_append(&out, delim, cells, lens, 2);
	return buf_cstr(&out);
}

static const char *cell(dnode v)
{
	static buf_t out;
	out.len = 0;
	cell_text(&v, &out);
	return buf_cstr(&out);
}

static void test_tabular(void)
{
	CHECK(strcmp(csv_row(',', "a", "b"), "a,b\n") == 0, "plain");
	CHECK(strcmp(csv_row(',', "a,b", "c"), "\"a,b\",c\n") == 0, "comma");
	CHECK(strcmp(csv_row(',', "say \"hi\"", ""), "\"say \"\"hi\"\"\",\n") == 0, "quotes: %s", csv_row(',', "say \"hi\"", ""));
	CHECK(strcmp(csv_row(',', "two\nlines", " lead"), "\"two\nlines\",\" lead\"\n") == 0, "newline, leading space");
	CHECK(strcmp(csv_row('\t', "a,b", "c\td"), "a,b\t\"c\td\"\n") == 0, "tsv: %s", csv_row('\t', "a,b", "c\td"));
	CHECK(strcmp(cell((dnode){.kind = T_STRING, .s = (const uint8_t *)"x y", .n = 3}), "x y") == 0, "string");
	CHECK(strcmp(cell((dnode){.kind = T_UINT64, .u = 18446744073709551615ull}), "18446744073709551615") == 0, "uint64");
	CHECK(strcmp(cell((dnode){.kind = T_INT32, .u = (uint64_t)(int64_t)-5}), "-5") == 0, "int32");
	CHECK(strcmp(cell((dnode){.kind = T_DOUBLE, .f = 38.00881}), "38.00881") == 0, "double");
	CHECK(strcmp(cell((dnode){.kind = T_DOUBLE, .f = 0.0000001}), "1e-7") == 0, "small double: %s",
	      cell((dnode){.kind = T_DOUBLE, .f = 0.0000001}));
	CHECK(strcmp(cell((dnode){.kind = T_BOOL, .u = 1}), "true") == 0, "bool");
	CHECK(strcmp(cell((dnode){.kind = T_BYTES, .s = (const uint8_t *)"hi!", .n = 3}), "aGkh") == 0, "bytes: %s",
	      cell((dnode){.kind = T_BYTES, .s = (const uint8_t *)"hi!", .n = 3}));
	dnode items[4] = {{.kind = T_STRING, .s = (const uint8_t *)"b", .n = 1}, {.kind = T_UINT16, .u = 2},
			  {.kind = T_STRING, .s = (const uint8_t *)"a", .n = 1}, {.kind = T_BOOL, .u = 0}};
	CHECK(strcmp(cell((dnode){.kind = T_MAP, .n = 2, .items = items}), "{\"a\":false,\"b\":2}") == 0, "map");
	out_format f;
	CHECK(out_format_from_path("x.CSV", &f) && f == OUT_CSV, "csv by name");
	CHECK(out_format_from_path("dir/x.ndjson", &f) && f == OUT_JSONL, "ndjson by name");
	CHECK(!out_format_from_path("x.txt", &f), "txt has no format");
	CHECK(out_format_parse("json-compact", &f) && f == OUT_JSONL, "json-compact is jsonl");
	columns c;
	columns_init(&c, true);
	dnode inner[2] = {{.kind = T_STRING, .s = (const uint8_t *)"city", .n = 4}, {.kind = T_STRING}};
	dnode outer[4] = {{.kind = T_STRING, .s = (const uint8_t *)"loc", .n = 3}, {.kind = T_MAP, .n = 1, .items = inner},
			  {.kind = T_STRING, .s = (const uint8_t *)"asn", .n = 3}, {.kind = T_UINT32, .u = 1}};
	dnode rec = {.kind = T_MAP, .n = 2, .items = outer};
	columns_add_record(&c, &rec);
	columns_add_record(&c, &rec);
	columns_sort(&c);
	CHECK(c.n == 2 && strcmp(c.names[0], "asn") == 0 && strcmp(c.names[1], "loc.city") == 0, "flattened columns");
	columns_free(&c);
}

static void test_rng(void)
{
	rng a, b;
	rng_seed(&a, 1);
	rng_seed(&b, 1);
	bool same = true;
	uint64_t x = 0;
	for (int i = 0; i < 1000; i++) {
		uint64_t v = rng_next(&a);
		same = same && v == rng_next(&b);
		x ^= v;
	}
	CHECK(same && x != 0, "the same seed gives the same stream");
	rng_seed(&b, 2);
	CHECK(rng_next(&a) != rng_next(&b), "another seed, another stream");
}

static void test_json_string(void)
{
	struct {
		const char *in;
		size_t len;
		const char *want;
	} cases[] = {
		{"", 0, "\"\""},
		{"plain ASCII 123!", 16, "\"plain ASCII 123!\""},
		{"a\"b\\c\n\r\t\b\f", 10, "\"a\\\"b\\\\c\\n\\r\\t\\b\\f\""},
		{"<tag>&\x01\x1f\x7f", 9, "\"\\u003ctag\\u003e\\u0026\\u0001\\u001f\x7f\""},
		{"caf\xc3\xa9", 5, "\"caf\xc3\xa9\""},
		{"a\xe2\x80\xa8\xe2\x80\xa9z", 8, "\"a\\u2028\\u2029z\""},
		{"bad\xff" "byte", 8, "\"bad\\ufffdbyte\""},
	};
	buf_t out = {0};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		out.len = 0;
		json_string(&out, (const uint8_t *)cases[i].in, cases[i].len);
		CHECK(strcmp(buf_cstr(&out), cases[i].want) == 0, "json_string[%zu] = %s, want %s", i, out.p,
		      cases[i].want);
	}
	buf_free(&out);
}

static void test_map_sort(void)
{
	/* Sizes below, at, and above DNODE_SORT_STACK (32) */
	static const uint32_t sizes[] = {0, 1, 5, 32, 33, 64};
	for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
		uint32_t n = sizes[si];
		char keys[64][16];
		dnode items[128];
		memset(items, 0, sizeof items);
		/* Insert in reverse order to exercise every swap path */
		for (uint32_t i = 0; i < n; i++) {
			uint32_t k = n - 1 - i;
			snprintf(keys[i], sizeof keys[i], "k%02u", (unsigned)k);
			items[2 * i] = (dnode){.kind = T_STRING, .s = (const uint8_t *)keys[i], .n = 3};
			items[2 * i + 1] = (dnode){.kind = T_UINT32, .u = k};
		}
		dnode m = {.kind = T_MAP, .n = n, .items = items};
		uint32_t stack[DNODE_SORT_STACK];
		uint32_t *idx = dnode_sort_pairs(&m, stack, DNODE_SORT_STACK);
		bool used_stack = (idx == stack);
		CHECK(used_stack == (n <= DNODE_SORT_STACK), "map sort[%u] stack usage", n);
		bool sorted = true;
		for (uint32_t i = 0; i < n; i++) {
			if (items[2 * idx[i] + 1].u != i)
				sorted = false;
		}
		CHECK(sorted, "map sort[%u] order", n);
		if (idx != stack)
			free(idx);

		buf_t js = {0}, jr = {0};
		dnode_json(&m, &js);
		size_t at = 0;
		json_row(&jr, &m, "range", "1.2.3.0/24", NULL, false, &at);
		if (n == 0) {
			CHECK(strcmp(buf_cstr(&js), "{}") == 0, "empty map json");
			CHECK(strcmp(buf_cstr(&jr), "{\"range\":\"1.2.3.0/24\"}") == 0, "empty json_row");
		} else {
			CHECK(strncmp(buf_cstr(&js), "{\"k00\":0", 8) == 0, "map json[%u] starts sorted: %.16s", n, js.p);
			CHECK(strstr(buf_cstr(&jr), "\"range\":\"1.2.3.0/24\"") != NULL &&
				      strncmp(buf_cstr(&jr), "{\"k00\":0", 8) == 0,
			      "json_row[%u] sorted: %.24s", n, jr.p);
		}
		buf_free(&js);
		buf_free(&jr);
	}
}

static void test_hashtab(void)
{
	/* ht64: zero key inserted first, then non-zero keys triggering alloc, reserve, and rehash */
	ht64 t64;
	ht64_init(&t64);
	uint32_t out = 0;
	CHECK(!ht64_get(&t64, 0, &out), "ht64 empty get(0)");
	CHECK(!ht64_get_or_put(&t64, 0, 42, &out) && out == 42 && t64.len == 1, "ht64 insert 0 first");
	CHECK(ht64_get_or_put(&t64, 0, 99, &out) && out == 42 && t64.len == 1, "ht64 dup 0 keeps old val");
	bool ok64 = true;
	for (uint64_t i = 1; i <= 4000; i++) {
		if (ht64_get_or_put(&t64, i * 17, (uint32_t)i, &out) || out != (uint32_t)i)
			ok64 = false;
	}
	ht64_reserve(&t64, 6000);
	if (!ht64_get(&t64, 0, &out) || out != 42)
		ok64 = false;
	for (uint64_t i = 1; i <= 4000; i++) {
		if (!ht64_get(&t64, i * 17, &out) || out != (uint32_t)i)
			ok64 = false;
	}
	CHECK(ok64 && t64.len == 4001, "ht64 zero + 4000 keys across rehashes");
	ht64_free(&t64);

	/* ht16: all-zero key inserted first, then 4000 keys across rehashes */
	ht16 t16;
	ht16_init(&t16);
	uint8_t zero[16] = {0};
	CHECK(!ht16_get(&t16, zero, &out), "ht16 empty get(zero)");
	CHECK(!ht16_get_or_put(&t16, zero, 77, &out) && out == 77 && t16.len == 1, "ht16 insert zero first");
	CHECK(ht16_get_or_put(&t16, zero, 88, &out) && out == 77 && t16.len == 1, "ht16 dup zero keeps old val");
	bool ok16 = true;
	for (uint32_t i = 1; i <= 4000; i++) {
		uint8_t k[16];
		sha256_16((const uint8_t *)&i, sizeof i, k);
		if (ht16_get_or_put(&t16, k, i, &out) || out != i)
			ok16 = false;
	}
	ht16_reserve(&t16, 6000);
	if (!ht16_get(&t16, zero, &out) || out != 77)
		ok16 = false;
	for (uint32_t i = 1; i <= 4000; i++) {
		uint8_t k[16];
		sha256_16((const uint8_t *)&i, sizeof i, k);
		if (!ht16_get(&t16, k, &out) || out != i)
			ok16 = false;
	}
	CHECK(ok16 && t16.len == 4001, "ht16 zero + 4000 keys across rehashes");
	ht16_free(&t16);
}

static void test_sha256_and_utf8(void)
{
	uint8_t msg[1024];
	for (size_t i = 0; i < sizeof msg; i++)
		msg[i] = (uint8_t)(i * 73 + 19);
	static const size_t lens[] = {0, 1, 55, 56, 63, 64, 65, 119, 128, 300, 1024};
	bool sha_ok = true;
	for (size_t i = 0; i < sizeof lens / sizeof lens[0]; i++) {
		uint8_t a[32], b[32];
		sha256_force_portable(false);
		sha256(msg, lens[i], a);
		sha256_force_portable(true);
		sha256(msg, lens[i], b);
		if (memcmp(a, b, 32) != 0)
			sha_ok = false;
	}
	sha256_force_portable(false);
	CHECK(sha_ok, "sha256 accelerated matches portable");

	/* UTF-8 SWAR boundary tests across all alignments 0..16 */
	bool utf_ok = true;
	for (size_t pad = 0; pad <= 16; pad++) {
		uint8_t buf[40];
		memset(buf, 'a', sizeof buf);
		if (!utf8_valid(buf, pad + 16))
			utf_ok = false;
		buf[pad] = 0xC3;
		buf[pad + 1] = 0xA9; /* U+00E9 */
		if (!utf8_valid(buf, pad + 16))
			utf_ok = false;
		buf[pad] = 0xFF; /* invalid byte */
		if (utf8_valid(buf, pad + 16))
			utf_ok = false;
	}
	CHECK(utf_ok, "utf8_valid across 8-byte SWAR boundaries");
}

static void test_ds_dedup(void)
{
	/* Verify datasec fast-paths for 0, 1, 2, 28, 29, 64-byte strings and maps */
	for (int dedup_rec = 0; dedup_rec <= 1; dedup_rec++) {
		datasec d;
		ds_init(&d, true);
		d.dedup_records = dedup_rec != 0;
		char s28[29], s29[30], s64[65];
		memset(s28, 'a', 28); s28[28] = 0;
		memset(s29, 'b', 29); s29[29] = 0;
		memset(s64, 'c', 64); s64[64] = 0;
		mval items[12] = {
			{.type = T_STRING, .s = (const uint8_t *)"a", .n = 1},
			{.type = T_STRING, .s = (const uint8_t *)"", .n = 0},
			{.type = T_STRING, .s = (const uint8_t *)"b", .n = 1},
			{.type = T_STRING, .s = (const uint8_t *)"x", .n = 1},
			{.type = T_STRING, .s = (const uint8_t *)"cc", .n = 2},
			{.type = T_STRING, .s = (const uint8_t *)"US", .n = 2},
			{.type = T_STRING, .s = (const uint8_t *)"s28", .n = 3},
			{.type = T_STRING, .s = (const uint8_t *)s28, .n = 28},
			{.type = T_STRING, .s = (const uint8_t *)"s29", .n = 3},
			{.type = T_STRING, .s = (const uint8_t *)s29, .n = 29},
			{.type = T_STRING, .s = (const uint8_t *)"s64", .n = 3},
			{.type = T_STRING, .s = (const uint8_t *)s64, .n = 64},
		};
		mval rec = {.type = T_MAP, .n = 6, .items = items};
		uint32_t off1 = 0, off2 = 0;
		CHECK(ds_record(&d, &rec, &off1) == 0 && ds_record(&d, &rec, &off2) == 0, "ds_record[%d]", dedup_rec);
		if (dedup_rec)
			CHECK(off1 == off2, "ds_record dedup reuses offset");
		mdec dec = {.buf = d.buf.p, .len = d.buf.len};
		arena a;
		arena_init(&a);
		dnode *v1 = NULL, *v2 = NULL;
		uint64_t next;
		CHECK(mdec_value(&dec, off1, &a, &v1, &next) == 0 && mdec_value(&dec, off2, &a, &v2, &next) == 0,
		      "ds_record decode[%d]", dedup_rec);
		buf_t j1 = {0}, j2 = {0};
		dnode_json(v1, &j1);
		dnode_json(v2, &j2);
		CHECK(strcmp(buf_cstr(&j1), buf_cstr(&j2)) == 0, "ds_record roundtrip equal[%d]", dedup_rec);
		buf_free(&j1);
		buf_free(&j2);
		arena_free(&a);
		ds_free(&d);
	}
}

int main(void)
{
	test_networks();
	test_cidrs();
	test_numbers();
	test_json_string();
	test_map_sort();
	test_hashtab();
	test_sha256_and_utf8();
	test_ds_dedup();
	test_flags();
	test_types();
	test_template_values();
	test_json_writer();
	test_tabular();
	test_rng();
	printf("%d passed, %d failed\n", passed, failed);
	return failed ? 1 : 0;
}
