/*
 * BCM6858 RNR Core0 Stage-2 minimal BBH/QM injection probe (m9p: S2-6b).
 *
 * Host loads this image into RNR core0 INST and executes it from RNR MEM:
 *   0x1a0  started marker 0xa5a56b6b (host checks)
 *   0x1a4  value written to BBH_RX0+0x6c (RXDBGSEL, host preloads)
 *   0x1a8  value written to BBH_TX0+0xb4 (DBGSEL,   host preloads)
 *   0x1ac  done marker 0x22223333 (written LAST, host checks)
 *   0x1b0  dma_rd BBH_RX0+0x3c (ENABLE)        -> expect 0x00000003
 *   0x1b4  dma_rd BBH_TX0+0x2c (DDRTMBASEL)    -> expect 0x38000000
 *   0x1b8  dma_rd QM+0x30        (FPM_BASE_ADDR)-> expect 0x00380000
 *
 * RNR reads/writes XRDP registers over UBUS using the same 64-bit bus
 * addresses the host sees in the 0x82xxxxxx window.  m9m proved dma_rd
 * (flags=0x07) returns the logical register word and m9n proved dma_wr
 * (flags=0x00) transfers the logical word.  Only the two debug-select
 * registers are written; the host saves/restores them.  The dma_rd values
 * prove RNR->BBH_RX/BBH_TX/QM reads, and the host read-back proves the
 * RNR->BBH writes landed.
 *
 * Build (from repo root):
 *   python3 vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py \
 *     asm docs/plans/M9-stage2-rnr-inj.S -o /tmp/inj.h -f c --pad-words 64 \
 *     --symbol bcm6858_rnr_inj_fw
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
	/* started marker */
	movi.hi.z r12, 0xa5a5
	movi.lo	r12, 0x6b6b
	st.w	r12, [0x01a0]
	/* MEM[0x1a4]/MEM[0x1a8] are preloaded by the host (distinct values). */
	nop
	nop
	/* dma_rd BBH_RX0 ENABLE (0x82d0203c) -> MEM[0x1b0] */
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x203c
	movi		r13, 0
	movi		r8, 0x01b0
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	/* dma_rd BBH_TX0 DDRTMBASEL (0x82d0002c) -> MEM[0x1b4] */
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x002c
	movi		r13, 0
	movi		r8, 0x01b4
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	/* dma_rd QM FPM_BASE_ADDR (0x82100030) -> MEM[0x1b8] */
	movi.hi.z r12, 0x8210
	movi.lo	r12, 0x0030
	movi		r13, 0
	movi		r8, 0x01b8
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	/* dma_wr MEM[0x1a4] -> 0x82d0206c = BBH_RX0 + 0x6c */
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x206c
	movi		r13, 0
	movi		r8, 0x01a4
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
	/* dma_wr MEM[0x1a8] -> 0x82d000b4 = BBH_TX0 + 0xb4 */
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x00b4
	movi		r13, 0
	movi		r8, 0x01a8
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
	/* done marker (written LAST) */
	movi.hi.z r12, 0x2222
	movi.lo	r12, 0x3333
	st.w	r12, [0x01ac]
spin:
	jmp	spin
	.nop	2
