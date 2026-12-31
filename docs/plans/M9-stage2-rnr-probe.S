/*
 * BCM6858 RNR Core0 Stage-2 minimal probe (m9l: ITR dma_wr fixed).
 *
 * Fixes vs m9j:
 *   - dma_wr target must be an even/odd register pair {r13:r12} with the
 *     32-bit UBUS address in r12 (even) and r13 = 0 (high half).
 *     m9j used r13 as the low register, leaving the high half in r14.
 *   - Three ITR source words are copied so that bit0 is set regardless of
 *     the RNR->UBUS byte order (see docs/plans/M9-stage2b-research-notes.md
 *     section 2.2):
 *       0x0108 = 0x00000001 (BE bytes 00 00 00 01) -> bit0 if BE (swapped)
 *       0x010c = 0x00000002 (BE bytes 00 00 00 02) -> bit1 if BE
 *       0x0110 = 0x01000000 (BE bytes 01 00 00 00) -> bit0 if raw LE
 *     ISR bits then distinguish the byte order:
 *       0x01000003 => BE/swapped (bit0 set by word 0x0108)
 *       0x03000001 => raw LE      (bit0 set by word 0x0110)
 *
 * Build (from repo root):
 *   python3 vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py \
 *     asm docs/plans/M9-stage2-rnr-probe.S -o /tmp/probe.h -f c --pad-words 64 \
 *     --symbol bcm6858_rnr_probe_fw
 */
.org 0x000
vec_boot:
	jmp	boot_main
	.nop	2

.org 0x003
vec_trap:
	jmp	vec_trap
	.nop	2

.org 0x006
boot_main:
	movi.hi.z r12, 0x5a5a
	movi.lo	r12, 0x1234
	st.w	r12, [0x0100]
	movi.hi.z r12, 0x0000
	movi.lo	r12, 0xbeef
	st.w	r12, [0x0104]
	movi		r12, 1
	st.w	r12, [0x0108]
	movi		r12, 2
	st.w	r12, [0x010c]
	movi.hi.z r12, 0x0100
	movi.lo	r12, 0x0000
	st.w	r12, [0x0110]
	nop
	nop
	nop
	/* dma_wr target 0x82d2a08c = UBUS_SLV.ITR in even/odd pair r12:r13 */
	movi.hi.z r12, 0x82d2
	movi.lo	r12, 0xa08c
	movi		r13, 0
	movi		r8, 0x0108
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
	movi		r8, 0x010c
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
	movi		r8, 0x0110
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
spin:
	jmp	spin
	.nop	2
