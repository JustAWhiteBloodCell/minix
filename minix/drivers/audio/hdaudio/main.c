/*
 * The HD Audio driver process: the NetBSD drivers hdaudio (the
 * controller), hdafg (the audio function groups of the codecs) and the
 * audio layer, on the NetBSD kernel programming interface (nbkpi.h).
 */
#include <nbkpi.h>
#include <dev/pci/pcivar.h>

#include <minix/syslib.h>

/* The configuration of the process, as ioconf.c in the NetBSD kernel. */
extern struct cfattach hdaudio_pci_ca, hdafg_ca, audio_ca;

struct cfdriver hdaudio_cd = { .cd_name = "hdaudio" };
struct cfdriver hdafg_cd = { .cd_name = "hdafg" };
struct cfdriver audio_cd = { .cd_name = "audio" };

struct cfdata nbkpi_cfdata[] = {
	{ "hdaudio", "hdaudio_pci", "pci", &hdaudio_cd, &hdaudio_pci_ca, { -1 } },
	{ "hdafg", "hdafg", "hdaudio", &hdafg_cd, &hdafg_ca, { -1 } },
	{ "audio", "audio", "hdafg", &audio_cd, &audio_ca, { -1 } },
	{ NULL, NULL, NULL, NULL, NULL, { 0 } }
};

/* Attach each HD Audio controller that the PCI server gives to us. */
static int
hdaudio_init(int type, sef_init_info_t *info)
{
	u16_t vid, did;
	int devind, r, n = 0;

	(void)type; (void)info;
	pci_init();
	for (r = pci_first_dev(&devind, &vid, &did); r != 0;
	    r = pci_next_dev(&devind, &vid, &did)) {
		pci_reserve(devind);
		if (nbkpi_pci_attach(devind) != NULL)
			n++;
	}
	return n > 0 ? OK : ENXIO;
}

static void
hdaudio_signal(int signo)
{
	if (signo != SIGTERM)
		return;
	(void)config_detach_children(device_lookup(&pci_cd, 0), DETACH_QUIET);
	exit(0);
}

int
main(void)
{
	message m;
	int r, ipc_status;

	sef_setcb_init_fresh(hdaudio_init);
	sef_setcb_signal_handler(hdaudio_signal);
	sef_startup();

	for (;;) {
		if ((r = sef_receive_status(ANY, &m, &ipc_status)) != OK)
			panic("sef_receive_status failed: %d", r);
		if (is_ipc_notify(ipc_status) &&
		    _ENDPOINT_P(m.m_source) == HARDWARE)
			nbkpi_pci_intr();
	}
}
