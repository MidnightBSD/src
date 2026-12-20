/*-
 * SPDX-License-Identifier: BSD-2-Clause-FreeBSD
 *
 * Copyright (c) 2022 Scott Long
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * USB4 ring 0 and router registers from FreeBSD nhi_reg.h,
 * router_var.h and tbcfg_reg.h.
 */

#ifndef _NHI_REG_H
#define _NHI_REG_H

/* Timings */
#define NHI_SLPR_WAIT_US	50000 /* 50 ms, tSetSR */
#define NHI_SLPR_POLL_TRIES	100
#define NHI_SLPR_POLL_US	(NHI_SLPR_WAIT_US / NHI_SLPR_POLL_TRIES)

#define NHI_TX_RING_ADDR_LO		0x00000
#define NHI_TX_RING_ADDR_HI		0x00004
#define NHI_TX_RING_PICI		0x00008
#define TX_RING_PI_SHIFT		16
#define NHI_TX_RING_SIZE		0x0000c

#define NHI_RX_RING_ADDR_LO		0x08000
#define NHI_RX_RING_ADDR_HI		0x08004
#define NHI_RX_RING_PICI		0x08008
#define RX_RING_PI_SHIFT		16
#define NHI_RX_RING_SIZE		0x0800c
#define RX_RING_BUF_SIZE_SHIFT		16

#define NHI_TX_RING_TABLE_BASE0		0x19800
#define TX_TABLE_RAW			(1 << 30) /* Raw (1)/frame(0) mode */
#define TX_TABLE_VALID			(1U << 31) /* Table entry is valid */
#define NHI_TX_RING_TABLE_TIMESTAMP	0x19804

#define NHI_RX_RING_TABLE_BASE0		0x29800
#define RX_TABLE_RAW			(1 << 30) /* Raw (1)/frame(0) mode */
#define RX_TABLE_VALID			(1U << 31) /* Table entry is valid */
#define NHI_RX_RING_TABLE_BASE1		0x29804

#define NHI_IMR0			0x38200
#define NHI_IMR1			0x38204

/* Native Host Interface Control registers */
#define NHI_HOST_CAPS			0x39640

/* Host Interface Capabilities, 12.6.3.1.1 */
#define NHI_HOST_CAPS_PATHS(x)		((x) & 0x7ff)
#define NHI_HOST_CAPS_VER_MAJOR(x)	(((x) >> 16) & 0x7)
#define NHI_HOST_CAPS_VER_MINOR(x)	(((x) >> 19) & 0x1f)

/* Router reset registers */
#define ROUTER_HRR	0x39898
#define ROUTER_HIR	0x39858

/* Router config space registers */
#define ROUTER_CS_5	5
#define ROUTER_SLP	(1 << 0)	/* Enter sleep (CS5). */
#define ROUTER_WOP	(1 << 1)	/* Wake on PCIe (CS5). */
#define ROUTER_WOU	(1 << 2)	/* Wake on USB3 (CS5). */
#define ROUTER_WOD	(1 << 3)	/* Wake on DP (CS5). */
#define ROUTER_CS_6	6
#define ROUTER_SLPR	(1 << 0)	/* Sleep ready (CS6). */

#define TB_CFG_SIZE_SHIFT		13
#define TB_CFG_CS_ROUTER		(0x02 << 25)
#define TB_CFG_SEQ_SHIFT		27

/*
 * Transmit buffer descriptor, 12.3.1.  Must be aligned on a 4byte boundary.
 */
struct nhi_tx_buffer_desc {
	uint32_t			addr_lo;
	uint32_t			addr_hi;
	uint16_t			eof_len;
#define TX_BUFFER_DESC_LEN_MASK		0xfff
#define TX_BUFFER_DESC_EOF_SHIFT	12
	uint8_t				flags_sof;
#define TX_BUFFER_DESC_SOF_MASK		0xf
#define TX_BUFFER_DESC_IDE		(1 << 4) /* Isoch DMA enable */
#define TX_BUFFER_DESC_DONE		(1 << 5) /* Descriptor Done */
#define TX_BUFFER_DESC_RS		(1 << 6) /* Request Status/Done */
#define TX_BUFFER_DESC_IE		(1 << 7) /* Interrupt Enable */
	uint8_t				offset;
	uint32_t			payload_time;
} __packed;

/*
 * Receive buffer descriptor, 12.4.1.  4 byte aligned.  This goes into
 * the descriptor ring, but changes into the _post form when the
 * controller uses it.
 */
struct nhi_rx_buffer_desc {
	uint32_t			addr_lo;
	uint32_t			addr_hi;
	uint16_t			reserved0;
	uint8_t				flags;
#define RX_BUFFER_DESC_RS		(1 << 6) /* Request Status/Done */
#define RX_BUFFER_DESC_IE		(1 << 7) /* Interrupt Enable */
	uint8_t				offset;
	uint32_t			reserved1;
} __packed;

/*
 * Receive buffer descriptor, after the controller fills it in
 */
struct nhi_rx_post_desc {
	uint32_t			addr_lo;
	uint32_t			addr_hi;
	uint16_t			eof_len;
#define RX_BUFFER_DESC_LEN_MASK		0xfff
#define RX_BUFFER_DESC_EOF_SHIFT	12
	uint8_t				flags_sof;
#define RX_BUFFER_DESC_SOF_MASK		0xf
#define RX_BUFFER_DESC_CRC_ERROR	(1 << 4) /* CRC error (frame mode) */
#define RX_BUFFER_DESC_DONE		(1 << 5) /* Descriptor Done */
#define RX_BUFFER_DESC_OVERRUN		(1 << 6) /* Buffer overrun */
#define RX_BUFFER_DESC_IE		(1 << 7) /* Interrupt Enable */
	uint8_t				offset;
	uint32_t			payload_time;
} __packed;

union nhi_ring_desc {
	struct nhi_tx_buffer_desc	tx;
	struct nhi_rx_buffer_desc	rx;
	struct nhi_rx_post_desc		rxpost;
	uint32_t			dword[4];
};

/* Protocol Defined Field (PDF) */
#define PDF_READ		0x01
#define PDF_WRITE		0x02

#endif /* _NHI_REG_H */
