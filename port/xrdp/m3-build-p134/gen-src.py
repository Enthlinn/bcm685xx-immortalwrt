#!/usr/bin/env python3
"""Copy the M1 GPL XRDP closure (108 .c + needed GPL headers) into gen-src/.

Source files are copied verbatim (DUAL/GPL headers preserved) from
port/rdpa-core/{rdd,rdp_subsystem}. Proprietary headers are NOT copied;
data_path_init.h / data_path_init_basic.h are resolved at compile time from
vendor/broadcom-sdk/rdp/projects/PON_6858/target/rdp_subsystem (option A).
"""
import hashlib
import os
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
SRC = ROOT.parent / 'rdpa-core'
OUT = Path(os.environ.get('GEN_SRC_OUT', str(ROOT / 'gen-src')))
PROP_HEADERS = {'data_path_init.h', 'data_path_init_basic.h', 'drv_shell.h'}

RDD = ('rdd_ag_cpu_rx rdd_ag_ds_tm rdd_ag_processing rdd_ag_us_tm '
       'rdd_basic_scheduler rdd_bridge rdd_common rdd_complex_scheduler '
       'rdd_cpu_rx rdd_crc rdd_data_structures_auto rdd_ghost_reporting '
       'rdd_ic_common rdd_ingress_filter rdd_init rdd_ip_class rdd_iptv '
       'rdd_iptv_processing rdd_map_auto rdd_qos_mapper rdd_scheduling '
       'rdd_tcam_ic rdd_tunnels_parsing rdd_tuple_lkp').split()
RDP = ('data_path_init rdp_common rdp_cpu_ring rdp_platform fw_binary_auto '
       'runner_fw_0 runner_fw_1 runner_fw_2 runner_fw_3 runner_fw_4 '
       'predict_runner_fw_0 predict_runner_fw_1 predict_runner_fw_2 '
       'predict_runner_fw_3 predict_runner_fw_4 '
       'rdp_drv_bbh_rx rdp_drv_bbh_tx rdp_drv_bkpt rdp_drv_cnpl rdp_drv_cntr '
       'rdp_drv_dis_reor rdp_drv_fpm rdp_drv_hash rdp_drv_natc '
       'rdp_drv_proj_cntr rdp_drv_qm rdp_drv_rnr rdp_drv_sbpm rdp_drv_tcam '
       'XRDP_BBH_RX_AG XRDP_BBH_TX_AG XRDP_CNPL_AG XRDP_DMA_AG XRDP_DQM_AG '
       'XRDP_DSPTCHR_AG XRDP_FPM_AG XRDP_HASH_AG XRDP_NATC_AG '
       'XRDP_NATC_CFG_AG XRDP_NATC_CTRS_AG XRDP_NATC_DDR_CFG_AG '
       'XRDP_NATC_ENG_AG XRDP_NATC_INDIR_AG XRDP_NATC_KEY_MASK_AG '
       'XRDP_PSRAM_AG XRDP_QM_AG XRDP_RNR_CNTXT_AG XRDP_RNR_INST_AG '
       'XRDP_RNR_MEM_AG XRDP_RNR_PRED_AG XRDP_RNR_QUAD_AG XRDP_RNR_REGS_AG '
       'XRDP_SBPM_AG XRDP_TCAM_AG XRDP_UBUS_MSTR_AG XRDP_UBUS_SLV_AG '
       'XRDP_XLIF_RX_IF_AG XRDP_XLIF_TX_IF_AG '
       'xrdp_drv_bbh_rx_ag xrdp_drv_bbh_tx_ag xrdp_drv_cnpl_ag '
       'xrdp_drv_dma_ag xrdp_drv_dqm_ag xrdp_drv_dsptchr_ag '
       'xrdp_drv_fpm_ag xrdp_drv_hash_ag xrdp_drv_natc_ag '
       'xrdp_drv_natc_cfg_ag xrdp_drv_natc_ctrs_ag xrdp_drv_natc_ddr_cfg_ag '
       'xrdp_drv_natc_eng_ag xrdp_drv_natc_indir_ag '
       'xrdp_drv_natc_key_mask_ag xrdp_drv_psram_ag xrdp_drv_qm_ag xrdp_drv_rnr_quad_ag '
       'xrdp_drv_rnr_inst_ag xrdp_drv_rnr_regs_ag xrdp_drv_sbpm_ag xrdp_drv_tcam_ag '
       'xrdp_drv_ubus_mstr_ag xrdp_drv_ubus_slv_ag '
       'xrdp_drv_xlif_rx_if_ag xrdp_drv_xlif_tx_if_ag '
       'xrdp_drv_drivers_common_ag').split()

def die(msg):
    sys.exit('gen-src: ' + msg)

def lic_of(path):
    t = path.read_text(errors='replace')[:4000]
    if 'DUAL/GPL' in t:
        return 'DUAL/GPL'
    if 'GPL-2.0' in t or 'GNU General Public License' in t:
        return 'GPL'
    return 'NO-HEADER'

def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    if len(RDD) != 24 or len(RDP) != 85:
        die('object count drift: rdd=%d rdp=%d' % (len(RDD), len(RDP)))
    srcs = [('rdd', n) for n in RDD] + [('rdp_subsystem', n) for n in RDP]
    for d, n in srcs:
        p = SRC / d / (n + '.c')
        if not p.is_file():
            die('missing source %s' % p)
        if lic_of(p) == 'NO-HEADER':
            die('source lacks GPL header: %s' % p)

    hmap = {}
    for d in ('rdd', 'rdp_subsystem'):
        for h in sorted((SRC / d).glob('*.h')):
            hmap.setdefault(h.name, []).append(h)

    used = set()
    vendor_headers = set()
    stack = [SRC / d / (n + '.c') for d, n in srcs]
    while stack:
        p = stack.pop()
        t = p.read_text(errors='replace')
        t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
        t = re.sub(r'//[^\n]*', '', t)
        for m in re.finditer(r'#\s*include\s+"([^"]+)"', t):
            name = os.path.basename(m.group(1))
            if name in PROP_HEADERS:
                # Resolved from vendor via -I (never copied).
                vendor_headers.add(name)
                continue
            if name in hmap:
                cand = hmap[name]
                q = cand[0]
                for c in cand:
                    if c.parent == p.parent:
                        q = c
                if q not in used:
                    used.add(q)
                    stack.append(q)

    if any(h.name == 'drv_shell.h' for h in used):
        die('closure unexpectedly needs drv_shell.h')
    for h in used:
        if h.name in PROP_HEADERS:
            die('proprietary header entered closure: %s' % h)

    # Safety: only clean our own gen-src subdirectories.
    if OUT.exists():
        if ROOT.resolve() not in OUT.resolve().parents:
            die('unexpected gen-src path')
        shutil.rmtree(OUT)
    (OUT / 'rdd').mkdir(parents=True)
    (OUT / 'rdp_subsystem').mkdir(parents=True)

    manifest = ['# M1 gen-src manifest: 109 GPL .c + %d local GPL/generated headers' % len(used),
                '# Proprietary headers referenced via -I vendor target/rdp_subsystem: %s'
                % ', '.join(sorted(vendor_headers)),
                '# format: sha256  kind  src  gen-src-relative  license']
    for d, n in srcs:
        sp = SRC / d / (n + '.c')
        dp = OUT / d / (n + '.c')
        shutil.copy2(sp, dp)
        manifest.append('%s  src  %s  %s  %s' % (sha256(sp), sp.relative_to(ROOT.parent), dp.relative_to(OUT), lic_of(sp)))
    for hp in sorted(used):
        d = hp.parent.name
        dp = OUT / d / hp.name
        shutil.copy2(hp, dp)
        manifest.append('%s  hdr  %s  %s  %s' % (sha256(hp), hp.relative_to(ROOT.parent), dp.relative_to(OUT), lic_of(hp)))
    # M1 fix: drv_sbpm_thr_ug1_get is called by data_path_init.c outside
    # USE_BDMF_SHELL, but the vendor file defines it inside that ifdef.
    sbpm = OUT / 'rdp_subsystem' / 'rdp_drv_sbpm.c'
    t = sbpm.read_text()
    start = t.index('bdmf_error_t drv_sbpm_thr_ug1_get(sbpm_thr_ug *thr_ug)')
    end = t.index('\nstatic bdmf_error_t drv_sbpm_sp_rnr_get', start)
    fn = t[start:end].rstrip() + '\n\n'
    t = t[:start] + t[end + 1:]
    guard = t.index('#ifdef USE_BDMF_SHELL')
    t = t[:guard] + '/* M1 gen-src patch: moved before USE_BDMF_SHELL (called by data_path_init.c). */\n' + fn + t[guard:]
    sbpm.write_text(t)
    manifest.append('# patched  rdp_subsystem/rdp_drv_sbpm.c  move drv_sbpm_thr_ug1_get before USE_BDMF_SHELL')

    # M2 safety patches for data_path_init.c.  These change no hardware
    # semantics; they bound two vendor polling loops and fix the sleep unit
    # (bdmf_usleep(_us)=mdelay(_us) on Linux turns 200us into 200ms).
    dpi = OUT / 'rdp_subsystem' / 'data_path_init.c'
    t = dpi.read_text()
    repls = [
        ('#define xrdp_usleep(_a) bdmf_usleep(_a)',
         '/* M2: bdmf_usleep() is mdelay(us) on Linux; use a real microsecond sleep. */\n'
         '#define xrdp_usleep(_a) usleep_range((_a), (_a) + 100)'),
        ('\n#include "rdd.h"\n',
         '\n#include <linux/delay.h>\n#include "rdd.h"\n'),
        ('\n#include <linux/delay.h>\n#include "rdd.h"\n',
         '\n#include <linux/delay.h>\n#include "rdd.h"\n'
         '/* p114: read-only t13/t14 context dump just before block enable. */\n'
         'extern void xrdp_m3_pre_enable_hook(void);\n'
         '/* p134: hook right after rdp_block_enable returns (arms early RNR trace). */\n'
         'extern void xrdp_m3_post_enable_hook(int rc);\n'),
        ('    if (timeout == FPM_INIT_TIMEOUT)\n        rc = BDMF_ERR_INTERNAL;\n',
         '    if (!rc && reset_req)\n        rc = BDMF_ERR_INTERNAL; /* M2: bounded FPM poll timed out */\n'),
        ('static void rdp_block_enable(void)\n',
         'static int rdp_block_enable(void)\n'),
        ('    uint16_t base_addr = 0;\n\n    /* enable BBH_RX */\n'
         '    while ((rc == BDMF_ERR_OK) && (rdy == 0))\n'
         '    {\n'
         '        rc = ag_drv_sbpm_regs_init_free_list_get(&base_addr, &init_offset, &bsy, &rdy);\n'
         '        xrdp_usleep(FPM_POLL_SLEEP_TIME);\n'
         '    }\n',
         '    uint16_t base_addr = 0;\n'
         '    unsigned int sbpm_polls = 0; /* M2: bound SBPM ready poll */\n\n'
         '    /* enable BBH_RX */\n'
         '    while ((rc == BDMF_ERR_OK) && (rdy == 0) && (sbpm_polls++ < 5000))\n'
         '    {\n'
         '        rc = ag_drv_sbpm_regs_init_free_list_get(&base_addr, &init_offset, &bsy, &rdy);\n'
         '        xrdp_usleep(FPM_POLL_SLEEP_TIME);\n'
         '    }\n'
         '    if ((rc == BDMF_ERR_OK) && (rdy == 0))\n'
         '        rc = BDMF_ERR_INTERNAL; /* M2: SBPM free-list ready timeout */\n'),
        ('    if (rc)\n        BDMF_TRACE_ERR("Failed to enable rdp blocks\\n");\n}\n',
         '    if (rc)\n        BDMF_TRACE_ERR("Failed to enable rdp blocks\\n");\n    return rc;\n}\n'),
        ('    rc = rc ? rc : bbh_rx_init();\n'
         '    rc = rc ? rc : bbh_tx_init();\n'
         '    rc = rc ? rc : sbpm_init();\n'
         '    rc = rc ? rc : cnpl_init();\n'
         '    rc = rc ? rc : dma_sdma_init();\n'
         '    rc = rc ? rc : dispatcher_reorder_init();\n'
         '#ifndef _CFE_\n'
         '    rc = rc ? rc : natc_init();\n'
         '    rc = rc ? rc : rdp_hash_init();\n'
         '#endif\n',
         '    rc = rc ? rc : bbh_rx_init();\n'
         '    bdmf_print("bgw-rnr: init chain bbh_rx_init rc=%d\\n", (int)rc);\n'
         '    rc = rc ? rc : bbh_tx_init();\n'
         '    bdmf_print("bgw-rnr: init chain bbh_tx_init rc=%d\\n", (int)rc);\n'
         '    rc = rc ? rc : sbpm_init();\n'
         '    bdmf_print("bgw-rnr: init chain sbpm_init rc=%d\\n", (int)rc);\n'
         '    rc = rc ? rc : cnpl_init();\n'
         '    bdmf_print("bgw-rnr: init chain cnpl_init rc=%d\\n", (int)rc);\n'
         '    rc = rc ? rc : dma_sdma_init();\n'
         '    bdmf_print("bgw-rnr: init chain dma_sdma_init rc=%d\\n", (int)rc);\n'
         '    rc = rc ? rc : dispatcher_reorder_init();\n'
         '    bdmf_print("bgw-rnr: init chain dispatcher_reorder_init rc=%d\\n", (int)rc);\n'
         '#ifndef _CFE_\n'
         '    rc = rc ? rc : natc_init();\n'
         '    bdmf_print("bgw-rnr: init chain natc_init rc=%d\\n", (int)rc);\n'
         '    rc = rc ? rc : rdp_hash_init();\n'
         '    bdmf_print("bgw-rnr: init chain rdp_hash_init rc=%d\\n", (int)rc);\n'
         '#endif\n'),
        ('    rdp_block_enable();\n',
         '    xrdp_m3_pre_enable_hook();\n'
         '    rc = rdp_block_enable();\n'
         '    xrdp_m3_post_enable_hook((int)rc);\n'
         '    bdmf_print("bgw-rnr: init chain rdp_block_enable rc=%d\\n", (int)rc);\n'),
    ]
    for old, new in repls:
        if t.count(old) != 1:
            die('M2 patch anchor count %d: %r' % (t.count(old), old[:60]))
        t = t.replace(old, new, 1)
    dpi.write_text(t)
    manifest.append('# patched  rdp_subsystem/data_path_init.c  M2 bounded polls + usleep_range + progress prints')
    (OUT / 'MANIFEST.txt').write_text('\n'.join(manifest) + '\n')

    objs = 'XRDP_GPL_OBJS := ' + ' '.join('%s/%s.o' % (d, n) for d, n in srcs) + '\n'
    (OUT / 'objects.mk').write_text(objs)
    print('gen-src: 109 GPL .c + %d headers copied; vendor headers: %s'
          % (len(used), ', '.join(sorted(vendor_headers))))

if __name__ == '__main__':
    main()
