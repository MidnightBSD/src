/*-
 * SPDX-License-Identifier: BSD-2-Clause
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
 */

/*
 * Experimental USB4 host-router power management, adapted from FreeBSD
 * sys/dev/thunderbolt/{nhi_pci,nhi,router}.c (7eeb1077ada3).  Only newbus
 * methods access the device.  Ring 0 is polled synchronously during suspend.
 * There are no interrupts, deferred callbacks or user-supplied transactions.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/endian.h>
#include <sys/gsb_crc32.h>
#include <sys/kernel.h>
#include <sys/module.h>
#include <sys/rman.h>

#include <machine/bus.h>
#include <machine/resource.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include "nhi_reg.h"

#define NHI_DEPTH	16
#define NHI_FRAME_SIZE	256
#define NHI_RX_SYNC	(BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE)
#define NHI_TX_SYNC	(BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE)

struct nhi_dma {
	union nhi_ring_desc tx[NHI_DEPTH];
	union nhi_ring_desc rx[NHI_DEPTH];
	uint32_t request[NHI_FRAME_SIZE / 4];
	uint32_t reply[NHI_DEPTH][NHI_FRAME_SIZE / 4];
};

struct nhi_softc {
	struct resource	*bar;
	bus_dma_tag_t	tag;
	bus_dmamap_t	map;
	struct nhi_dma	*dma;
	bus_addr_t	addr;
	uint32_t	caps;
	u_int		index;
	bool		mapped;
	bool		active;
	bool		master;
};

static int nhi_stop(device_t);

static int
nhi_probe(device_t dev)
{

	if (resource_disabled("tb", 0) ||
	    pci_get_class(dev) != PCIC_SERIALBUS ||
	    pci_get_subclass(dev) != PCIS_SERIALBUS_USB ||
	    pci_get_progif(dev) != PCIP_SERIALBUS_USB_USB4)
		return (ENXIO);
	device_set_desc(dev, "USB4 NHI (experimental power management)");
	return (BUS_PROBE_DEFAULT);
}

static void
nhi_map(void *arg, bus_dma_segment_t *segs, int nseg, int error)
{
	struct nhi_softc *sc = arg;

	if (error == 0 && nseg == 1) {
		sc->addr = segs[0].ds_addr;
		sc->mapped = true;
	}
}

static int
nhi_detach(device_t dev)
{
	struct nhi_softc *sc = device_get_softc(dev);

	/* Keep memory pinned if a controller failed to stop. */
	if (sc->active && nhi_stop(dev) != 0)
		return (EBUSY);
	if (sc->mapped)
		bus_dmamap_unload(sc->tag, sc->map);
	if (sc->dma != NULL)
		bus_dmamem_free(sc->tag, sc->dma, sc->map);
	if (sc->tag != NULL)
		bus_dma_tag_destroy(sc->tag);
	bus_release_resource(dev, SYS_RES_MEMORY, PCIR_BAR(0), sc->bar);
	return (0);
}

static int
nhi_attach(device_t dev)
{
	struct nhi_softc *sc = device_get_softc(dev);
	u_int major, paths;
	int error, rid;

	rid = PCIR_BAR(0);
	sc->bar = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid, RF_ACTIVE);
	if (sc->bar == NULL)
		return (ENXIO);
	error = ENXIO;
	if (rman_get_size(sc->bar) < ROUTER_HRR + sizeof(uint32_t))
		goto fail;
	sc->caps = bus_read_4(sc->bar, NHI_HOST_CAPS);
	major = NHI_HOST_CAPS_VER_MAJOR(sc->caps);
	paths = NHI_HOST_CAPS_PATHS(sc->caps);
	/* USB4 1.0 reports zero in both version fields. */
	if ((major != 0 && major != 2) || NHI_HOST_CAPS_VER_MINOR(sc->caps) ||
	    paths == 0 || paths > 21)
		goto fail;

	error = bus_dma_tag_create(bus_get_dma_tag(dev), 64, 0,
	    BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL, NULL, sizeof(*sc->dma),
	    1, sizeof(*sc->dma), 0, NULL, NULL, &sc->tag);
	if (error != 0)
		goto fail;
	error = bus_dmamem_alloc(sc->tag, (void **)&sc->dma,
	    BUS_DMA_COHERENT | BUS_DMA_NOWAIT, &sc->map);
	if (error != 0)
		goto fail;
	error = bus_dmamap_load(sc->tag, sc->map, sc->dma, sizeof(*sc->dma),
	    nhi_map, sc, BUS_DMA_NOWAIT);
	if (error == 0 && !sc->mapped)
		error = EIO;
	if (error == 0)
		return (0);
fail:
	nhi_detach(dev);
	return (error);
}

static int
nhi_reset(struct nhi_softc *sc)
{
	struct resource *bar = sc->bar;
	u_int i;

	if (bus_read_4(bar, NHI_HOST_CAPS) != sc->caps)
		return (ENXIO);
	/* RX registers are inaccessible while a v2 reset is pending. */
	if (NHI_HOST_CAPS_VER_MAJOR(sc->caps) == 2 &&
	    bus_read_4(bar, ROUTER_HRR) != 0)
		return (EBUSY);
	/* Never reset a controller in use by another connection manager. */
	for (i = 0; i < NHI_HOST_CAPS_PATHS(sc->caps); i++) {
		if ((bus_read_4(bar, NHI_TX_RING_TABLE_BASE0 + i * 32) &
		    TX_TABLE_VALID) != 0 ||
		    (bus_read_4(bar, NHI_RX_RING_TABLE_BASE0 + i * 32) &
		    RX_TABLE_VALID) != 0)
			return (EBUSY);
	}
	if (NHI_HOST_CAPS_VER_MAJOR(sc->caps) == 0) {
		bus_write_4(bar, ROUTER_HIR, 1);
		DELAY(10000);
		return (0);
	}

	/* HCM guide v2, 3.5. Leave TX idle for 1 ms before reset. */
	DELAY(1000);
	bus_write_4(bar, ROUTER_HRR, 1);
	for (i = 0; i < 10; i++) {
		pause_sbt("nhireset", 50 * SBT_1MS, 0, 0);
		if (bus_read_4(bar, ROUTER_HRR) == 0)
			return (0);
	}
	return (ETIMEDOUT);
}

static void
nhi_start(struct nhi_softc *sc)
{
	struct resource *bar = sc->bar;
	struct nhi_dma *d = sc->dma;
	bus_addr_t addr;
	u_int i;

	sc->active = true;
	sc->index = 0;
	bzero(d, sizeof(*d));
	addr = sc->addr + offsetof(struct nhi_dma, reply);
	for (i = 0; i < NHI_DEPTH; i++, addr += NHI_FRAME_SIZE) {
		d->rx[i].rx.addr_lo = htole32(addr);
		d->rx[i].rx.addr_hi = htole32(addr >> 32);
		d->rx[i].rx.flags = RX_BUFFER_DESC_RS;
	}
	bus_dmamap_sync(sc->tag, sc->map, NHI_TX_SYNC);
	bus_write_4(bar, NHI_IMR0, 0);
	bus_write_4(bar, NHI_IMR1, 0);
	addr = sc->addr + offsetof(struct nhi_dma, tx);
	bus_write_4(bar, NHI_TX_RING_ADDR_LO, addr);
	bus_write_4(bar, NHI_TX_RING_ADDR_HI, addr >> 32);
	bus_write_4(bar, NHI_TX_RING_SIZE, NHI_DEPTH);
	bus_write_4(bar, NHI_TX_RING_TABLE_TIMESTAMP, 0);
	addr = sc->addr + offsetof(struct nhi_dma, rx);
	bus_write_4(bar, NHI_RX_RING_ADDR_LO, addr);
	bus_write_4(bar, NHI_RX_RING_ADDR_HI, addr >> 32);
	bus_write_4(bar, NHI_RX_RING_SIZE,
	    (NHI_FRAME_SIZE << RX_RING_BUF_SIZE_SHIFT) | NHI_DEPTH);
	bus_write_4(bar, NHI_RX_RING_TABLE_BASE1, UINT32_MAX);
	bus_write_4(bar, NHI_TX_RING_TABLE_BASE0,
	    TX_TABLE_RAW | TX_TABLE_VALID);
	bus_write_4(bar, NHI_RX_RING_TABLE_BASE0,
	    RX_TABLE_RAW | RX_TABLE_VALID);
	bus_write_4(bar, NHI_RX_RING_PICI, NHI_DEPTH - 1);
}

static int
nhi_stop(device_t dev)
{
	struct nhi_softc *sc = device_get_softc(dev);
	struct resource *bar = sc->bar;
	int error;

	bus_write_4(bar, NHI_TX_RING_TABLE_BASE0, 0);
	bus_write_4(bar, NHI_RX_RING_TABLE_BASE0, 0);
	/* Flush posted writes and wait for outstanding DMA before reuse. */
	(void)bus_read_4(bar, NHI_RX_RING_TABLE_BASE0);
	error = pci_disable_busmaster(dev);
	if (error != 0)
		return (error);
	DELAY(1000);
	if ((bus_read_4(bar, NHI_TX_RING_TABLE_BASE0) & TX_TABLE_VALID) ||
	    (bus_read_4(bar, NHI_RX_RING_TABLE_BASE0) & RX_TABLE_VALID) ||
	    !pcie_wait_for_pending_transactions(dev, 0))
		return (EBUSY);
	bus_write_4(bar, NHI_TX_RING_SIZE, 0);
	bus_write_4(bar, NHI_RX_RING_SIZE, 0);
	bus_write_4(bar, NHI_TX_RING_ADDR_LO, 0);
	bus_write_4(bar, NHI_TX_RING_ADDR_HI, 0);
	bus_write_4(bar, NHI_RX_RING_ADDR_LO, 0);
	bus_write_4(bar, NHI_RX_RING_ADDR_HI, 0);
	(void)bus_read_4(bar, NHI_RX_RING_SIZE);
	bus_dmamap_sync(sc->tag, sc->map, NHI_RX_SYNC);
	sc->active = false;
	if (sc->master)
		return (pci_enable_busmaster(dev));
	return (0);
}

static uint32_t
nhi_crc(const uint32_t *data, u_int words)
{

	return (htobe32(~calculate_crc32c(UINT32_MAX,
	    (const unsigned char *)data, words * sizeof(*data))));
}

/*
 * One dword, router configuration space, route and adapter zero.
 * Only one command is in flight.  Any unexpected packet aborts the
 * transaction, so TX and RX advance together, including at wraparound.
 */
static int
nhi_config(struct nhi_softc *sc, u_int reg, uint32_t *value, bool write)
{
	struct nhi_dma *d = sc->dma;
	u_int i = sc->index, next = (i + 1) % NHI_DEPTH;
	struct nhi_tx_buffer_desc *tx = &d->tx[i].tx;
	struct nhi_rx_post_desc *rx = &d->rx[i].rxpost;
	uint32_t *req = d->request, *rsp = d->reply[i];
	bus_addr_t addr = sc->addr + offsetof(struct nhi_dma, request);
	u_int pdf = write ? PDF_WRITE : PDF_READ;
	u_int out = write ? 5 : 4, in = write ? 4 : 5;
	u_int tries;

	bus_dmamap_sync(sc->tag, sc->map, NHI_RX_SYNC);
	req[0] = req[1] = 0;
	req[2] = htobe32(((i & 3) << TB_CFG_SEQ_SHIFT) | TB_CFG_CS_ROUTER |
	    (1 << TB_CFG_SIZE_SHIFT) | reg);
	if (write)
		req[3] = htobe32(*value);
	req[out - 1] = nhi_crc(req, out - 1);
	tx->addr_lo = htole32(addr);
	tx->addr_hi = htole32(addr >> 32);
	tx->eof_len = htole16((pdf << TX_BUFFER_DESC_EOF_SHIFT) | (out * 4));
	tx->flags_sof = pdf | TX_BUFFER_DESC_RS;
	bus_dmamap_sync(sc->tag, sc->map, NHI_TX_SYNC);
	bus_write_4(sc->bar, NHI_TX_RING_PICI, (next << TX_RING_PI_SHIFT) | i);

	for (tries = 0; tries < 1000; tries++) {
		DELAY(10);
		bus_dmamap_sync(sc->tag, sc->map, NHI_RX_SYNC);
		if ((tx->flags_sof & TX_BUFFER_DESC_DONE) &&
		    (rx->flags_sof & RX_BUFFER_DESC_DONE))
			break;
		bus_dmamap_sync(sc->tag, sc->map, NHI_TX_SYNC);
	}
	if (tries == 1000)
		return (ETIMEDOUT);

	/* Never use a device-supplied length as an array index. */
	if ((rx->flags_sof & (RX_BUFFER_DESC_CRC_ERROR |
	    RX_BUFFER_DESC_OVERRUN)) != 0 ||
	    le16toh(rx->eof_len) != ((pdf << RX_BUFFER_DESC_EOF_SHIFT) |
	    (in * 4)) || be32toh(rsp[0]) != 0x80000000 || rsp[1] != 0 ||
	    rsp[2] != req[2] || rsp[in - 1] != nhi_crc(rsp, in - 1)) {
		bus_dmamap_sync(sc->tag, sc->map, NHI_TX_SYNC);
		return (EIO);
	}
	if (!write)
		*value = be32toh(rsp[3]);
	rx->eof_len = 0;
	d->rx[i].rx.flags = RX_BUFFER_DESC_RS;
	sc->index = next;
	bus_dmamap_sync(sc->tag, sc->map, NHI_TX_SYNC);
	bus_write_4(sc->bar, NHI_RX_RING_PICI, (next << RX_RING_PI_SHIFT) | i);
	return (0);
}

static int
nhi_sleep(struct nhi_softc *sc)
{
	uint32_t reg;
	int error;
	u_int i;

	error = nhi_config(sc, ROUTER_CS_5, &reg, false);
	if (error != 0)
		return (error);
	reg |= ROUTER_SLP;
	reg &= ~(ROUTER_WOP | ROUTER_WOU | ROUTER_WOD);
	error = nhi_config(sc, ROUTER_CS_5, &reg, true);
	if (error != 0)
		return (error);
	for (i = 0; i < NHI_SLPR_POLL_TRIES; i++) {
		DELAY(NHI_SLPR_POLL_US);
		error = nhi_config(sc, ROUTER_CS_6, &reg, false);
		if (error != 0)
			return (error);
		if (reg & ROUTER_SLPR)
			return (0);
	}
	return (ETIMEDOUT);
}

static int
nhi_suspend(device_t dev)
{
	struct nhi_softc *sc = device_get_softc(dev);
	int error, stop;

	if (sc->active)
		return (EBUSY);
	error = nhi_reset(sc);
	if (error != 0)
		return (error);
	sc->master = (pci_read_config(dev, PCIR_COMMAND, 2) &
	    PCIM_CMD_BUSMASTEREN) != 0;
	if (!sc->master && (error = pci_enable_busmaster(dev)) != 0)
		return (error);
	nhi_start(sc);
	error = nhi_sleep(sc);
	stop = nhi_stop(dev);
	if (stop != 0)
		device_printf(dev, "failed to stop ring 0: %d\n", stop);
	return (stop != 0 ? stop : error);
}

static device_method_t nhi_methods[] = {
	DEVMETHOD(device_probe,		nhi_probe),
	DEVMETHOD(device_attach,	nhi_attach),
	DEVMETHOD(device_detach,	nhi_detach),
	DEVMETHOD(device_suspend,	nhi_suspend),
	DEVMETHOD_END
};

static driver_t nhi_driver = {
	"nhi",
	nhi_methods,
	sizeof(struct nhi_softc)
};

/* Intentionally omit PNP metadata.  Only bind after an explicit kldload. */
DRIVER_MODULE(nhi, pci, nhi_driver, NULL, NULL);
MODULE_DEPEND(nhi, pci, 1, 1, 1);
MODULE_VERSION(nhi, 1);
