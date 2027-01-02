/*-
 * Copyright (c) 2018 Stormshield.
 * Copyright (c) 2018 Semihalf.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT,
 * INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
 * STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN
 * ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include <sys/cdefs.h>
#include <sys/random.h>

#include "tpm20.h"

#define TPM_HARVEST_SIZE     16
#define	TPM2_RC_SUCCESS		0x0000
#define	TPM2_RC_INITIALIZE	0x0100
#define	TPM2_RC_TESTING		0x090a
#define	TPM2_RC_RETRY		0x0922
#define	TPM2_RESUME_ATTEMPTS	3
/*
 * Perform a harvest every 10 seconds.
 * Since discrete TPMs are painfully slow
 * we don't want to execute this too often
 * as the chip is likely to be used by others too.
 */
#define TPM_HARVEST_INTERVAL 10

MALLOC_DECLARE(M_TPM20);
MALLOC_DEFINE(M_TPM20, "tpm_buffer", "buffer for tpm 2.0 driver");

static void tpm20_discard_buffer(void *arg, int pending);
#ifdef TPM_HARVEST
static void tpm20_harvest(void *arg, int unused);
#endif
struct tpm20_power_result {
	bool		rc_valid;
	uint32_t	rc;
};
static int  tpm20_power_command(struct tpm_sc *sc, uint8_t *buffer,
    bool startup, bool suspend, struct tpm20_power_result *result);

static d_open_t		tpm20_open;
static d_close_t	tpm20_close;
static d_read_t		tpm20_read;
static d_write_t	tpm20_write;
static d_ioctl_t	tpm20_ioctl;

static struct cdevsw tpm20_cdevsw = {
	.d_version = D_VERSION,
	.d_open = tpm20_open,
	.d_close = tpm20_close,
	.d_read = tpm20_read,
	.d_write = tpm20_write,
	.d_ioctl = tpm20_ioctl,
	.d_name = "tpm20",
};

int
tpm20_read(struct cdev *dev, struct uio *uio, int flags)
{
	struct tpm_sc *sc;
	size_t bytes_to_transfer;
	int result = 0;

	sc = (struct tpm_sc *)dev->si_drv1;

	sx_xlock(&sc->dev_lock);
	if (sc->dying || sc->suspended) {
		int error = sc->dying ? ENXIO :
		    sc->resume_failed ? EIO : EBUSY;
		sx_xunlock(&sc->dev_lock);
		return (error);
	}
	if (sc->owner_tid != uio->uio_td->td_tid) {
		sx_xunlock(&sc->dev_lock);
		return (EPERM);
	}

	bytes_to_transfer = MIN(sc->pending_data_length, uio->uio_resid);
	if (bytes_to_transfer > 0) {
		taskqueue_cancel_timeout(sc->workqueue,
		    &sc->discard_buffer_task, NULL);
		sc->discard_deadline = 0;
		result = uiomove((caddr_t) sc->buf, bytes_to_transfer, uio);
		memset(sc->buf, 0, TPM_BUFSIZE);
		sc->pending_data_length = 0;
		cv_signal(&sc->buf_cv);
	} else {
		result = ETIMEDOUT;
	}

	sx_xunlock(&sc->dev_lock);

	return (result);
}

int
tpm20_write(struct cdev *dev, struct uio *uio, int flags)
{
	struct tpm_sc *sc;
	size_t byte_count;
	int result = 0;

	sc = (struct tpm_sc *)dev->si_drv1;

	byte_count = uio->uio_resid;
	if (byte_count < TPM_HEADER_SIZE) {
		device_printf(sc->dev,
		    "Requested transfer is too small\n");
		return (EINVAL);
	}

	if (byte_count > TPM_BUFSIZE) {
		device_printf(sc->dev,
		    "Requested transfer is too large\n");
		return (E2BIG);
	}

	sx_xlock(&sc->dev_lock);

	while (sc->pending_data_length != 0 &&
	    !sc->dying && !sc->suspended)
		cv_wait(&sc->buf_cv, &sc->dev_lock);
	if (sc->dying || sc->suspended) {
		int error = sc->dying ? ENXIO :
		    sc->resume_failed ? EIO : EBUSY;
		sx_xunlock(&sc->dev_lock);
		return (error);
	}

	result = uiomove(sc->buf, byte_count, uio);
	if (result != 0) {
		sx_xunlock(&sc->dev_lock);
		return (result);
	}

	result = sc->transmit(sc, byte_count);

	if (result == 0) {
		sc->discard_deadline = sbinuptime() +
		    (sbintime_t)TPM_READ_TIMEOUT * SBT_1US;
		taskqueue_enqueue_timeout_sbt(sc->workqueue,
		    &sc->discard_buffer_task, sc->discard_deadline, 0,
		    C_ABSOLUTE);
		sc->owner_tid = uio->uio_td->td_tid;
	}

	sx_xunlock(&sc->dev_lock);
	return (result);
}

static void
tpm20_discard_buffer(void *arg, int pending __unused)
{
	struct tpm_sc *sc;

	sc = arg;
	sx_xlock(&sc->dev_lock);
	/*
	 * A task queued for an older response may run after a new response
	 * has armed its own timeout.
	 */
	if (sc->dying || sc->suspended ||
	    sc->pending_data_length == 0) {
		sx_xunlock(&sc->dev_lock);
		return;
	}
	if (sbinuptime() < sc->discard_deadline) {
		taskqueue_enqueue_timeout_sbt(sc->workqueue,
		    &sc->discard_buffer_task, sc->discard_deadline, 0,
		    C_ABSOLUTE);
		sx_xunlock(&sc->dev_lock);
		return;
	}

	memset(sc->buf, 0, TPM_BUFSIZE);
	sc->pending_data_length = 0;
	sc->discard_deadline = 0;

	cv_signal(&sc->buf_cv);
	sx_xunlock(&sc->dev_lock);

	device_printf(sc->dev,
	    "User failed to read buffer in time\n");
}

int
tpm20_open(struct cdev *dev, int flag, int mode, struct thread *td)
{
	struct tpm_sc *sc;
	int error;

	sc = dev->si_drv1;
	sx_xlock(&sc->dev_lock);
	error = sc->dying ? ENXIO : sc->resume_failed ? EIO :
	    sc->suspended ? EBUSY : 0;
	sx_xunlock(&sc->dev_lock);
	return (error);
}

int
tpm20_close(struct cdev *dev, int flag, int mode, struct thread *td)
{

	return (0);
}

int
tpm20_ioctl(struct cdev *dev, u_long cmd, caddr_t data,
    int flags, struct thread *td)
{

	return (ENOTTY);
}

int
tpm20_init(struct tpm_sc *sc)
{
	struct make_dev_args args;
	int result;

	sc->buf = malloc(TPM_BUFSIZE, M_TPM20, M_WAITOK);
	sx_init(&sc->dev_lock, "TPM driver lock");
	cv_init(&sc->buf_cv, "TPM buffer cv");
	sc->pending_data_length = 0;
	sc->dying = false;
	sc->suspended = false;
	sc->resume_failed = false;

	/*
	 * Use a private sleepable queue so discard and detach cannot
	 * deadlock a shared taskqueue.
	 */
	sc->workqueue = taskqueue_create("tpm20", M_WAITOK,
	    taskqueue_thread_enqueue, &sc->workqueue);
	result = taskqueue_start_threads(&sc->workqueue, 1, PI_DISK,
	    "tpm20 %s", device_get_nameunit(sc->dev));
	if (result != 0) {
		taskqueue_free(sc->workqueue);
		sc->workqueue = NULL;
		cv_destroy(&sc->buf_cv);
		sx_destroy(&sc->dev_lock);
		free(sc->buf, M_TPM20);
		sc->buf = NULL;
		return (result);
	}
	TIMEOUT_TASK_INIT(sc->workqueue, &sc->discard_buffer_task, 0,
	    tpm20_discard_buffer, sc);
#ifdef TPM_HARVEST
	TIMEOUT_TASK_INIT(sc->workqueue, &sc->harvest_task, 0,
	    tpm20_harvest, sc);
#endif

	make_dev_args_init(&args);
	args.mda_devsw = &tpm20_cdevsw;
	args.mda_uid = UID_ROOT;
	args.mda_gid = GID_WHEEL;
	args.mda_mode = TPM_CDEV_PERM_FLAG;
	args.mda_si_drv1 = sc;
	result = make_dev_s(&args, &sc->sc_cdev, TPM_CDEV_NAME);
	if (result != 0) {
		taskqueue_free(sc->workqueue);
		sc->workqueue = NULL;
		cv_destroy(&sc->buf_cv);
		sx_destroy(&sc->dev_lock);
		free(sc->buf, M_TPM20);
		sc->buf = NULL;
		return (result);
	}

#ifdef TPM_HARVEST
	random_harvest_register_source(RANDOM_PURE_TPM);
	taskqueue_enqueue_timeout(sc->workqueue, &sc->harvest_task, 0);
#endif
	sc->common_initialized = true;

	return (result);

}

void
tpm20_detach_begin(struct tpm_sc *sc)
{

	bus_topo_lock();
	sc->detaching = true;
	bus_topo_unlock();
}

void
tpm20_release(struct tpm_sc *sc)
{

	if (!sc->common_initialized)
		return;

	/*
	 * Wake blocked writers and the harvest task before destroy_dev waits
	 * for active device operations.  Do not hold dev_lock while draining.
	 */
	sx_xlock(&sc->dev_lock);
	sc->dying = true;
	cv_broadcast(&sc->buf_cv);
	sx_xunlock(&sc->dev_lock);

	if (sc->sc_cdev != NULL) {
		destroy_dev(sc->sc_cdev);
		sc->sc_cdev = NULL;
	}
	taskqueue_cancel_timeout(sc->workqueue, &sc->discard_buffer_task,
	    NULL);
	taskqueue_drain_timeout(sc->workqueue, &sc->discard_buffer_task);
#ifdef TPM_HARVEST
	taskqueue_cancel_timeout(sc->workqueue, &sc->harvest_task, NULL);
	taskqueue_drain_timeout(sc->workqueue, &sc->harvest_task);
	random_harvest_deregister_source(RANDOM_PURE_TPM);
#endif
	taskqueue_free(sc->workqueue);
	sc->workqueue = NULL;
	free(sc->buf, M_TPM20);
	sc->buf = NULL;
	cv_destroy(&sc->buf_cv);
	sx_destroy(&sc->dev_lock);
	sc->common_initialized = false;
}

/*
 * Keep a pending user response intact while issuing the internal TPM command.
 * Both transmit implementations use sc->buf and pending_data_length.
 */
static int
tpm20_power_command(struct tpm_sc *sc, uint8_t *buffer, bool startup,
    bool suspend, struct tpm20_power_result *result)
{
	uint8_t *saved_buf;
	size_t saved_length;
	uint32_t response;
	int error;

	sx_assert(&sc->dev_lock, SA_XLOCKED);
	result->rc_valid = false;
	result->rc = 0;
	saved_buf = sc->buf;
	saved_length = sc->pending_data_length;
	sc->buf = buffer;
	sc->pending_data_length = 0;

	/* TPM_ST_NO_SESSIONS, 12-byte command, command code, state type. */
	memset(buffer, 0, TPM_BUFSIZE);
	buffer[0] = 0x80;
	buffer[1] = 0x01;
	buffer[5] = 12;
	buffer[8] = 0x01;
	buffer[9] = startup ? 0x44 : 0x45;
	buffer[11] = (startup || suspend) ? 1 : 0;
	error = sc->transmit(sc, 12);
	if (error == 0) {
		if (sc->pending_data_length != TPM_HEADER_SIZE ||
		    be16dec(buffer) != 0x8001 ||
		    be32dec(buffer + 2) != TPM_HEADER_SIZE) {
			error = EPROTO;
		} else {
			response = be32dec(buffer + 6);
			result->rc_valid = true;
			result->rc = response;
			/* Startup may report TPM_RC_INITIALIZE (already started). */
			if (response != TPM2_RC_SUCCESS &&
			    !(startup && response == TPM2_RC_INITIALIZE))
				error = EIO;
		}
	}
	sc->buf = saved_buf;
	sc->pending_data_length = saved_length;
	return (error);
}

static int
tpm20_quiesce(device_t dev, bool suspend)
{
	struct tpm_sc *sc;
	struct tpm20_power_result result;
	uint8_t *buffer;
	sbintime_t now;
	int error;

	/* Transmit and allocation may sleep while a detach is requested. */
	bus_topo_lock();
	sc = device_get_softc(dev);
	if (sc == NULL || !device_is_attached(dev) || sc->detaching ||
	    !sc->common_initialized) {
		bus_topo_unlock();
		return (ENXIO);
	}
	device_busy(dev);
	bus_topo_unlock();
	buffer = malloc(TPM_BUFSIZE, M_TPM20, M_WAITOK);
	sx_xlock(&sc->dev_lock);
	if (sc->dying)
		error = ENXIO;
	else if (sc->suspended)
		error = 0;
	else {
		error = tpm20_power_command(sc, buffer, false, suspend, &result);
		if (error == 0) {
			sc->suspended = true;
			if (sc->pending_data_length != 0) {
				now = sbinuptime();
				sc->suspend_discard_remaining =
				    sc->discard_deadline > now ?
				    sc->discard_deadline - now : 0;
				taskqueue_cancel_timeout(sc->workqueue,
				    &sc->discard_buffer_task, NULL);
			}
#ifdef TPM_HARVEST
			taskqueue_cancel_timeout(sc->workqueue,
			    &sc->harvest_task, NULL);
#endif
			cv_broadcast(&sc->buf_cv);
		}
	}
	sx_xunlock(&sc->dev_lock);
	free(buffer, M_TPM20);
	bus_topo_lock();
	device_unbusy(dev);
	bus_topo_unlock();
	return (error);
}

int
tpm20_suspend(device_t dev)
{

	return (tpm20_quiesce(dev, true));
}

int
tpm20_shutdown(device_t dev)
{

	return (tpm20_quiesce(dev, false));
}

int
tpm20_resume(device_t dev)
{
	struct tpm_sc *sc;
	struct tpm20_power_result result;
	uint8_t *buffer;
	int attempts, error;

	/* Transmit and allocation may sleep while a detach is requested. */
	bus_topo_lock();
	sc = device_get_softc(dev);
	if (sc == NULL || !device_is_attached(dev) || sc->detaching ||
	    !sc->common_initialized) {
		bus_topo_unlock();
		return (ENXIO);
	}
	device_busy(dev);
	bus_topo_unlock();
	buffer = malloc(TPM_BUFSIZE, M_TPM20, M_WAITOK);
	sx_xlock(&sc->dev_lock);
	if (sc->dying)
		error = ENXIO;
	else if (!sc->suspended)
		error = 0;
	else {
		/*
		 * The bus resume wrapper ignores a driver error.  Retry a
		 * bounded number of times, and expose permanent failure to
		 * clients rather than leaving them with a misleading EBUSY.
		 */
		for (attempts = 1; ; attempts++) {
			error = tpm20_power_command(sc, buffer, true, true,
			    &result);
			if (error == 0 || !result.rc_valid ||
			    (result.rc != TPM2_RC_RETRY &&
			    result.rc != TPM2_RC_TESTING) ||
			    attempts == TPM2_RESUME_ATTEMPTS)
				break;
			pause("tpmresume", MAX(hz / 10, 1));
		}
		if (error == 0) {
			sc->resume_failed = false;
			sc->suspended = false;
			if (sc->pending_data_length != 0) {
				sc->discard_deadline = sbinuptime() +
				    MAX(sc->suspend_discard_remaining, 1);
				taskqueue_enqueue_timeout_sbt(sc->workqueue,
				    &sc->discard_buffer_task,
				    sc->discard_deadline, 0, C_ABSOLUTE);
			}
#ifdef TPM_HARVEST
			taskqueue_enqueue_timeout(sc->workqueue,
			    &sc->harvest_task, hz * TPM_HARVEST_INTERVAL);
#endif
			cv_broadcast(&sc->buf_cv);
		} else {
			sc->resume_failed = true;
			if (result.rc_valid)
				device_printf(dev,
				    "TPM2 Startup returned 0x%x after %d "
				    "attempt(s); device unavailable\n",
				    result.rc, attempts);
			else
				device_printf(dev,
				    "TPM2 Startup failed after %d attempt(s): "
				    "%d; device unavailable\n",
				    attempts, error);
			cv_broadcast(&sc->buf_cv);
		}
	}
	sx_xunlock(&sc->dev_lock);
	free(buffer, M_TPM20);
	bus_topo_lock();
	device_unbusy(dev);
	bus_topo_unlock();
	return (error);
}

#ifdef TPM_HARVEST
/*
 * Get TPM_HARVEST_SIZE random bytes and add them
 * into system entropy pool.
 */
static void
tpm20_harvest(void *arg, int unused)
{
	struct tpm_sc *sc;
	unsigned char entropy[TPM_HARVEST_SIZE];
	uint16_t entropy_size;
	int result;
	uint8_t cmd[] = {
		0x80, 0x01,		/* TPM_ST_NO_SESSIONS tag*/
		0x00, 0x00, 0x00, 0x0c,	/* cmd length */
		0x00, 0x00, 0x01, 0x7b,	/* cmd TPM_CC_GetRandom */
		0x00, TPM_HARVEST_SIZE 	/* number of bytes requested */
	};

	sc = arg;
	sx_xlock(&sc->dev_lock);
	if (sc->dying || sc->suspended) {
		sx_xunlock(&sc->dev_lock);
		return;
	}
	/*
	 * The discard task uses this same queue, so it must not wait here
	 * for a response that only the discard task can clear.
	 */
	if (sc->pending_data_length != 0) {
		taskqueue_enqueue_timeout(sc->workqueue, &sc->harvest_task,
		    hz * TPM_HARVEST_INTERVAL);
		sx_xunlock(&sc->dev_lock);
		return;
	}

	memcpy(sc->buf, cmd, sizeof(cmd));
	result = sc->transmit(sc, sizeof(cmd));
	if (result != 0) {
		sx_xunlock(&sc->dev_lock);
		return;
	}

	/* Ignore response size */
	sc->pending_data_length = 0;

	/* The number of random bytes we got is placed right after the header */
	entropy_size = (uint16_t) sc->buf[TPM_HEADER_SIZE + 1];
	if (entropy_size > 0) {
		entropy_size = MIN(entropy_size, TPM_HARVEST_SIZE);
		memcpy(entropy,
			sc->buf + TPM_HEADER_SIZE + sizeof(uint16_t),
			entropy_size);
	}

	if (!sc->dying)
		taskqueue_enqueue_timeout(sc->workqueue, &sc->harvest_task,
		    hz * TPM_HARVEST_INTERVAL);
	sx_xunlock(&sc->dev_lock);
	if (entropy_size > 0)
		random_harvest_queue(entropy, entropy_size, RANDOM_PURE_TPM);
}
#endif	/* TPM_HARVEST */


int32_t
tpm20_get_timeout(uint32_t command)
{
	int32_t timeout;

	switch (command) {
		case TPM_CC_CreatePrimary:
		case TPM_CC_Create:
		case TPM_CC_CreateLoaded:
			timeout = TPM_TIMEOUT_LONG;
			break;
		case TPM_CC_SequenceComplete:
		case TPM_CC_Startup:
		case TPM_CC_SequenceUpdate:
		case TPM_CC_GetCapability:
		case TPM_CC_PCR_Extend:
		case TPM_CC_EventSequenceComplete:
		case TPM_CC_HashSequenceStart:
			timeout = TPM_TIMEOUT_C;
			break;
		default:
			timeout = TPM_TIMEOUT_B;
			break;
	}
	return timeout;
}
