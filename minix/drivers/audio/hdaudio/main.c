/*
 * The HD Audio driver process: the NetBSD drivers hdaudio (the
 * controller), hdafg (the audio function groups of the codecs) and the
 * NetBSD audio layer, on the NetBSD kernel programming interface
 * (nbkpi.h). The device files are those of audio(4), with the major
 * number NBAUDIO_MAJOR.
 */
#include <nbkpi.h>
#include <dev/pci/pcivar.h>

/* The configuration of the process, as ioconf.c in the NetBSD kernel. */
extern struct cfattach hdaudio_pci_ca, hdafg_ca, audio_ca;
extern const struct cdevsw audio_cdevsw;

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
attach_all(void *arg)
{
	u16_t vid, did;
	int devind, r, n = 0;

	(void)arg;
	pci_init();
	for (r = pci_first_dev(&devind, &vid, &did); r != 0;
	    r = pci_next_dev(&devind, &vid, &did)) {
		pci_reserve(devind);
		if (nbkpi_pci_attach(devind) != NULL)
			n++;
	}
	return n;
}

static int
hdaudio_init(int type, sef_init_info_t *info)
{
	(void)type; (void)info;
	return nbkpi_run(attach_all, NULL) > 0 ? OK : ENXIO;
}

static int
detach_all(void *arg)
{
	(void)arg;
	return config_detach_children(device_lookup(&pci_cd, 0), DETACH_QUIET);
}

static void
hdaudio_signal(int signo)
{
	if (signo != SIGTERM)
		return;
	(void)nbkpi_run(detach_all, NULL);
	exit(0);
}

int
main(void)
{
	sef_setcb_init_fresh(hdaudio_init);
	sef_setcb_signal_handler(hdaudio_signal);
	sef_startup();

	nbkpi_task(&audio_cdevsw);
}
