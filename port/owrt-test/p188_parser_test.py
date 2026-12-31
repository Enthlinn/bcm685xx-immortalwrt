#!/usr/bin/env python3
"""Host-side parser regression for DP3b p188 arl_add_extra / arl_del_mac.

Extracts the real parsing functions (parse_dec, parse_mac_tok, csv_summary,
parse_extra, parse_del) out of port/xrdp/xrdp_m3_probe_main.c, wraps them in a
minimal userspace stub with Linux-kernel-like pr_err/scnprintf and asserts the
expected accept/reject results. No kernel tree or board needed.
"""
import os, subprocess, sys, tempfile, textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(ROOT, "port/xrdp/xrdp_m3_probe_main.c")
start_marker = "static int xrdp_m3_arl_parse_dec("
end_marker = "static int xrdp_m3_arl_parse_params("

text = open(SRC, encoding="utf-8").read()
start = text.index(start_marker)
end = text.index(end_marker, start)
funcs = text[start:end]

stub = r'''
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define pr_err(fmt, ...) do { printf("pr_err: " fmt, ##__VA_ARGS__); } while (0)

static int scnprintf(char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	int n;
	va_start(ap, fmt);
	n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n;
}

struct xrdp_m3_arl_static_req { u8 mac[6]; u16 vid; u8 vport; u8 sa_action; u8 da_action; };
struct xrdp_m3_arl_del_req { u8 mac[6]; u16 vid; };
#define M3_ARL_EXTRA_MAX 16
#define M3_ARL_DEL_MAX 16
static struct xrdp_m3_arl_static_req g_arl_extra[M3_ARL_EXTRA_MAX];
static unsigned int g_arl_extra_cnt;
static struct xrdp_m3_arl_del_req g_arl_del[M3_ARL_DEL_MAX];
static unsigned int g_arl_del_cnt;
static char g_arl_extra_summary[128];
static char g_arl_del_summary[128];
static int arl_add_vid = 7;
static int arl_add_vport = 3;
static int arl_add_sa_action = 1;
static int arl_add_da_action = 2;
static int failures;
static int tcase;
static int xrdp_m3_arl_parse_extra(const char *csv);
static int xrdp_m3_arl_parse_del(const char *csv);

#define CHECK(cond, name) do { \
	if (!(cond)) { printf("FAIL[%d] %s (%s:%d)\n", tcase, name, __FILE__, __LINE__); failures++; } \
	else { printf("PASS[%d] %s\n", tcase, name); } \
} while (0)
#define CHECK_MAC(arr, a, b, c, d, e, f) \
	((arr)[0] == (a) && (arr)[1] == (b) && (arr)[2] == (c) && \
	 (arr)[3] == (d) && (arr)[4] == (e) && (arr)[5] == (f))

static int run_extra(const char *csv, const char *name)
{
	int rc;
	tcase++;
	printf("--- extra case %d: %s\n", tcase, name);
	rc = xrdp_m3_arl_parse_extra(csv);
	return rc;
}
static int run_del(const char *csv, const char *name)
{
	int rc;
	tcase++;
	printf("--- del case %d: %s\n", tcase, name);
	rc = xrdp_m3_arl_parse_del(csv);
	return rc;
}

int main(void)
{
	int rc, i;
	char csv17[1024];
	size_t pos;
	/* reset defaults: actual module defaults are checked in the driver; for
	 * fallback assertions use non-zero sentinels */
	arl_add_vid = 7; arl_add_vport = 3; arl_add_sa_action = 1; arl_add_da_action = 2;

	/* --- required B CSV: two full entries --- */
	rc = run_extra("00:e0:1a:5c:24:a6:0:2:0:0;aa:bb:cc:dd:ee:02:0:2:0:0", "B two full entries");
	CHECK(rc == 0 && g_arl_extra_cnt == 2, "rc=0 cnt=2");
	CHECK(CHECK_MAC(g_arl_extra[0].mac, 0x00,0xe0,0x1a,0x5c,0x24,0xa6) &&
	      g_arl_extra[0].vid == 0 && g_arl_extra[0].vport == 2 &&
	      g_arl_extra[0].sa_action == 0 && g_arl_extra[0].da_action == 0, "entry1 full fields");
	CHECK(CHECK_MAC(g_arl_extra[1].mac, 0xaa,0xbb,0xcc,0xdd,0xee,0x02) &&
	      g_arl_extra[1].vid == 0 && g_arl_extra[1].vport == 2 &&
	      g_arl_extra[1].sa_action == 0 && g_arl_extra[1].da_action == 0, "entry2 full fields");

	/* --- required B CSV: multicast full entry --- */
	rc = run_extra("01:00:5e:7f:ff:fa:0:2:0:0", "B multicast");
	CHECK(rc == 0 && g_arl_extra_cnt == 1 &&
	      CHECK_MAC(g_arl_extra[0].mac, 0x01,0x00,0x5e,0x7f,0xff,0xfa) &&
	      g_arl_extra[0].vid == 0 && g_arl_extra[0].vport == 2 &&
	      g_arl_extra[0].sa_action == 0 && g_arl_extra[0].da_action == 0, "mcast parsed");

	/* --- required D CSV: bare MAC -> all defaults --- */
	rc = run_extra("aa:bb:cc:dd:ee:ff", "D bare mac defaults");
	CHECK(rc == 0 && g_arl_extra_cnt == 1 &&
	      CHECK_MAC(g_arl_extra[0].mac, 0xaa,0xbb,0xcc,0xdd,0xee,0xff) &&
	      g_arl_extra[0].vid == 7 && g_arl_extra[0].vport == 3 &&
	      g_arl_extra[0].sa_action == 1 && g_arl_extra[0].da_action == 2, "fallback defaults");

	/* --- mac:vid only; remaining fields fall back --- */
	rc = run_extra("aa:bb:cc:dd:ee:ff:0", "mac:vid");
	CHECK(rc == 0 && g_arl_extra_cnt == 1 && g_arl_extra[0].vid == 0 &&
	      g_arl_extra[0].vport == 3 && g_arl_extra[0].sa_action == 1 &&
	      g_arl_extra[0].da_action == 2, "vid override, rest default");

	/* --- boundaries: 4095 / 63 / 2 / 2 --- */
	rc = run_extra("AA:BB:CC:DD:EE:01:4095:63:2:2", "max bounds uppercase");
	CHECK(rc == 0 && g_arl_extra_cnt == 1 &&
	      CHECK_MAC(g_arl_extra[0].mac, 0xaa,0xbb,0xcc,0xdd,0xee,0x01) &&
	      g_arl_extra[0].vid == 4095 && g_arl_extra[0].vport == 63 &&
	      g_arl_extra[0].sa_action == 2 && g_arl_extra[0].da_action == 2, "upper bounds");

	/* --- disabled empty string --- */
	rc = run_extra("", "empty csv disabled");
	CHECK(rc == 0 && g_arl_extra_cnt == 0, "empty ok cnt=0");
	rc = run_extra(NULL, "NULL csv disabled");
	CHECK(rc == 0 && g_arl_extra_cnt == 0, "NULL ok cnt=0");

	/* --- 16 entries accepted, 17 rejected --- */
	pos = 0;
	for (i = 0; i < 16; i++)
		pos += (size_t)snprintf(csv17 + pos, sizeof(csv17) - pos,
			 "%s%02x:00:00:00:00:01:0:2:0:0", i ? ";" : "", i);
	rc = run_extra(csv17, "16 entries max");
	CHECK(rc == 0 && g_arl_extra_cnt == 16, "16 entries ok");
	strcat(csv17, ";ff:00:00:00:00:02:0:2:0:0");
	rc = run_extra(csv17, "17 entries over max");
	CHECK(rc == -EINVAL && g_arl_extra_cnt == 0, "17 entries EINVAL");

	/* --- malformed extras --- */
	CHECK(run_extra(";", "semicolon only") == -EINVAL, "semicolon EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff;", "trailing semicolon") == -EINVAL, "trailing ; EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff;;aa:bb:cc:dd:ee:01", "empty middle entry") == -EINVAL, "empty middle EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff:0:2:0:0:0", "five optional fields") == -EINVAL, "too many optional fields EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff:4096", "vid 4096") == -EINVAL, "vid > 4095 EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff:0:64", "vport 64") == -EINVAL, "vport > 63 EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff:0:2:3", "sa 3") == -EINVAL, "sa > 2 EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff:0:2:0:3", "da 3") == -EINVAL, "da > 2 EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ffx", "trailing junk no colon") == -EINVAL, "junk separator EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:f", "short mac") == -EINVAL, "short mac EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:fg", "bad hex mac") == -EINVAL, "bad hex EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff:", "trailing colon") == -EINVAL, "empty vid EINVAL");
	CHECK(run_extra("aa:bb:cc:dd:ee:ff::2", "empty vid colon") == -EINVAL, "empty vid field EINVAL");

	/* --- arl_del_mac --- */
	rc = run_del("aa:bb:cc:dd:ee:ff", "D del bare mac");
	CHECK(rc == 0 && g_arl_del_cnt == 1 &&
	      CHECK_MAC(g_arl_del[0].mac, 0xaa,0xbb,0xcc,0xdd,0xee,0xff) &&
	      g_arl_del[0].vid == 7, "del bare mac default vid");
	rc = run_del("aa:bb:cc:dd:ee:ff:0", "D del mac:vid");
	CHECK(rc == 0 && g_arl_del_cnt == 1 && g_arl_del[0].vid == 0, "del vid 0");
	rc = run_del("aa:bb:cc:dd:ee:ff;00:e0:1a:5c:24:a6:5", "del two entries");
	CHECK(rc == 0 && g_arl_del_cnt == 2 &&
	      CHECK_MAC(g_arl_del[1].mac, 0x00,0xe0,0x1a,0x5c,0x24,0xa6) &&
	      g_arl_del[1].vid == 5, "del two entries ok");
	rc = run_del("aa:bb:cc:dd:ee:ff:4095", "del vid max");
	CHECK(rc == 0 && g_arl_del[0].vid == 4095, "del vid 4095 ok");
	CHECK(run_del("", "del empty disabled") == 0 && g_arl_del_cnt == 0, "del empty ok");
	CHECK(run_del(";", "del semicolon") == -EINVAL, "del semicolon EINVAL");
	CHECK(run_del("aa:bb:cc:dd:ee:ff;", "del trailing semicolon") == -EINVAL, "del trailing ; EINVAL");
	CHECK(run_del("aa:bb:cc:dd:ee:ff:0:2", "del extra field") == -EINVAL, "del too many fields EINVAL");
	CHECK(run_del("aa:bb:cc:dd:ee:ff:4096", "del vid 4096") == -EINVAL, "del vid > 4095 EINVAL");
	CHECK(run_del("aa:bb:cc:dd:ee:ffx", "del trailing junk") == -EINVAL, "del junk separator EINVAL");
	CHECK(run_del("aa:bb:cc:dd:ee:f", "del short mac") == -EINVAL, "del short mac EINVAL");
	CHECK(run_del("aa:bb:cc:dd:ee:fg", "del bad hex") == -EINVAL, "del bad hex EINVAL");
	CHECK(run_del("aa:bb:cc:dd:ee:ff:", "del trailing colon") == -EINVAL, "del empty vid EINVAL");
	pos = 0;
	for (i = 0; i < 16; i++)
		pos += (size_t)snprintf(csv17 + pos, sizeof(csv17) - pos,
			 "%s%02x:00:00:00:00:01", i ? ";" : "", i);
	CHECK(run_del(csv17, "del 16 entries") == 0 && g_arl_del_cnt == 16, "del 16 entries ok");
	strcat(csv17, ";ff:00:00:00:00:02");
	CHECK(run_del(csv17, "del 17 entries") == -EINVAL, "del 17 entries EINVAL");

	printf("SUMMARY failures=%d cases=%d\n", failures, tcase);
	return failures ? 1 : 0;
}
'''

with tempfile.TemporaryDirectory() as td:
    cfile = os.path.join(td, "parser_test.c")
    exe = os.path.join(td, "parser_test")
    with open(cfile, "w", encoding="utf-8") as f:
        f.write(stub + "\n" + funcs + "\n")
    subprocess.run(["gcc", "-O0", "-Wall", "-Wextra", "-Wno-unused-function",
                    "-o", exe, cfile], check=True)
    r = subprocess.run([exe], text=True, capture_output=True)
    sys.stdout.write(r.stdout)
    if r.stderr:
        sys.stderr.write(r.stderr)
    sys.exit(r.returncode)
