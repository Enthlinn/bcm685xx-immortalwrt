/*
 * BCM6858 RNR Core0 Stage-2 probe + minimal host<->RNR shared-memory
 * closed loop (m9m: ITR diagnostics -- dma_rd of UBUS_SLV/UBUS_MSTR/RNR_REGS,
 * three ITR write variants with 8B-aligned sources and different flags).
 *
 * RNR_MEM layout (all words big-endian; host reads/writes with be32 access):
 *   0x0100  magic1   0x5a5a1234 (written first, proves execution)
 *   0x0104  magic2   0x0000beef
 *   0x0108  itr_src_a 0x00000001 (for dma_wr flags=0x00 -> bit0 if UBUS swaps)
 *   0x0118  itr_src_b 0x01000000 (for dma_wr flags=0x00 -> bit0 if raw copy)
 *   0x0168  itr_src_c 0x00000002 (for dma_wr flags=0x17 -> bit1 if swaps, bit25 if raw)
 *   0x0120  operand A (host -> RNR, preset 0x11223344)
 *   0x0124  operand B (host -> RNR, preset 0x55667788)
 *   0x0128  packet_len  (host -> RNR, preset 0x00000040)
 *   0x012c  first_bn    (host -> RNR, preset 0x00001234)
 *   0x0130  sum = A + B (RNR -> host, expect 0x6688aacc)
 *   0x0134  done 0x11112222 (RNR -> host, written LAST)
 *   0x0138  xor = A ^ B (RNR -> host, expect 0x444444cc)
 *   0x0140  desc W0 = first_bn << 14   (expect 0x048d0000)
 *   0x0144  desc W1 = len << 2         (expect 0x00000100)
 *   0x0148  desc W2 = BIT(31) | 2<<25  (expect 0x84000000)
 *   0x014c  desc W3 = 0
 *   0x0150  heartbeat counter (incremented forever in the spin loop)
 *   0x0178  dma_rd result: UBUS_SLV VPB_MASK (0x82d2a008)
 *   0x017c  dma_rd result: UBUS_SLV VPB_BASE (0x82d2a004)
 *   0x0180  dma_rd result: UBUS_MSTR0 EN     (0x82d28000)
 *   0x0184  dma_rd result: RNR_REGS GLOBAL_CTRL (0x82d00000)
 *
 * Build (from repo root):
 *   python3 vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py \
 *     asm docs/plans/M9-stage2-rnr-hb.S -o /tmp/hb.h -f c --pad-words 128 \
 *     --symbol bcm6858_rnr_hb_fw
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
	/* --- execution flags --- */
	movi.hi.z r12, 0x5a5a
	movi.lo	r12, 0x1234
	st.w	r12, [0x0100]
	movi.hi.z r12, 0x0000
	movi.lo	r12, 0xbeef
	st.w	r12, [0x0104]
	/* --- ITR source words (8B aligned) for byte-order/flags probe --- */
	movi		r12, 1
	st.w	r12, [0x0108]
	movi.hi.z r12, 0x0100
	movi.lo	r12, 0x0000
	st.w	r12, [0x0118]
	movi		r12, 2
	st.w	r12, [0x0168]

	/* --- S2-6a: read host operands, compute sum/xor --- */
	ld.w	r14, [0x0120]
	ld.w	r15, [0x0124]
	add	r16, r14, r15
	xor	r17, r14, r15
	st.w	r16, [0x0130]
	st.w	r17, [0x0138]

	/* --- S2-6a: build a 16B big-endian RX ring descriptor --- */
	movi	r8, 0
	ld.w	r12, [0x012c]			/* first_bn */
	ins	r8, r12, 18, 0, 14		/* W0[31:14] = first_bn */
	st.w	r8, [0x0140]

	movi	r9, 0
	ld.w	r13, [0x0128]			/* packet_len */
	ins	r9, r13, 14, 0, 2		/* W1[15:2] = packet_len */
	st.w	r9, [0x0144]

	movi	r10, 0
	movi	r12, 1
	ins	r10, r12, 1, 0, 31		/* W2[31] = valid */
	movi	r12, 2
	ins	r10, r12, 5, 0, 25		/* W2[29:25] = src_port 2 (LAN1) */
	st.w	r10, [0x0148]
	st.w	r0, [0x014c]			/* W3 = 0 */

	/* --- m9m: dma_rd probes of XRDP/UBUS registers --- */
	movi.hi.z r12, 0x82d2
	movi.lo	r12, 0xa008			/* UBUS_SLV VPB_MASK */
	movi		r13, 0
	movi		r8, 0x0178
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	movi.hi.z r12, 0x82d2
	movi.lo	r12, 0xa004			/* UBUS_SLV VPB_BASE */
	movi		r13, 0
	movi		r8, 0x017c
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	movi.hi.z r12, 0x82d2
	movi.lo	r12, 0x8000			/* UBUS_MSTR0 EN */
	movi		r13, 0
	movi		r8, 0x0180
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x0000			/* RNR_REGS GLOBAL_CTRL */
	movi		r13, 0
	movi		r8, 0x0184
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop

	/* --- m9m: three ITR dma_wr variants --- */
	movi.hi.z r12, 0x82d2
	movi.lo	r12, 0xa08c			/* UBUS_SLV.ITR */
	movi		r13, 0
	movi		r8, 0x0108			/* flags=0x00, src 1 */
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
	movi		r8, 0x0118			/* flags=0x00, src 0x01000000 */
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
	movi		r8, 0x0168			/* flags=0x17, src 2 */
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x17
	nop
	nop

	/* --- done flag written LAST --- */
	movi.hi.z r12, 0x1111
	movi.lo	r12, 0x2222
	st.w	r12, [0x0134]

	/* --- m9q: RNR->BBH/QM register injection probe (S2-6b) ---
	 * started marker 0x1a0; host preloads 0x1a4/0x1a8 with the debug-select
	 * values to write; dma_rd results land in 0x1b0/0x1b4/0x1b8; done2 marker
	 * 0x22223333 is written last at 0x1ac.  All 64-bit addresses use the even
	 * register pair r12:r13 with r13=0 (m9n requirement).
	 */
	movi.hi.z r12, 0xa5a5
	movi.lo	r12, 0x6b6b
	st.w	r12, [0x01a0]
	nop
	nop
	/* dma_rd BBH_RX0.ENABLE (0x82d0203c) -> MEM[0x1b0] */
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x203c
	movi		r13, 0
	movi		r8, 0x01b0
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	/* dma_rd BBH_TX0.DDRTMBASEL (0x82d0002c) -> MEM[0x1b4] */
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x002c
	movi		r13, 0
	movi		r8, 0x01b4
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	/* dma_rd QM.FPM_BASE_ADDR (0x82100030) -> MEM[0x1b8] */
	movi.hi.z r12, 0x8210
	movi.lo	r12, 0x0030
	movi		r13, 0
	movi		r8, 0x01b8
	dma_rd.imm r8, r12, mode=1, len=4, flags=0x07
	nop
	nop
	/* dma_wr MEM[0x1a4] -> BBH_RX0.RXDBGSEL (0x82d0206c) */
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x206c
	movi		r13, 0
	movi		r8, 0x01a4
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
	/* dma_wr MEM[0x1a8] -> BBH_TX0.DBGSEL (0x82d000b4) */
	movi.hi.z r12, 0x82d0
	movi.lo	r12, 0x00b4
	movi		r13, 0
	movi		r8, 0x01a8
	dma_wr.imm r8, r12, mode=1, len=4, flags=0x00
	nop
	nop
	/* done2 marker written LAST */
	movi.hi.z r12, 0x2222
	movi.lo	r12, 0x3333
	st.w	r12, [0x01ac]
	nop
	nop

spin:
	/* heartbeat so the host can see the core still executes */
	ld.w	r12, [0x0150]
	addi	r12, r12, 1
	st.w	r12, [0x0150]
	jmp	spin
	.nop	2
