/*
 * The attachment of the audio devices to the hardware drivers
 * (audio_attach_mi), and the functions of the audio layer that the
 * hardware drivers call.
 */
#include <nbkpi.h>
#include <dev/audio/audio_if.h>

struct audio_softc {
	device_t		sc_dev;
	const struct audio_hw_if *sc_hw_if;
	void			*sc_hw_hdl;
};

static int
audio_match(device_t parent, cfdata_t cf, void *aux)
{
	struct audio_attach_args *sa = aux;

	(void)parent; (void)cf;
	return sa->type == AUDIODEV_TYPE_AUDIO;
}

static void
audio_attach(device_t parent, device_t self, void *aux)
{
	struct audio_softc *sc = device_private(self);
	struct audio_attach_args *sa = aux;
	int props = 0;

	(void)parent;
	sc->sc_dev = self;
	sc->sc_hw_if = sa->hwif;
	sc->sc_hw_hdl = sa->hdl;
	if (sc->sc_hw_if->get_props != NULL)
		props = sc->sc_hw_if->get_props(sc->sc_hw_hdl);
	aprint_normal(":%s%s%s%s\n",
	    (props & AUDIO_PROP_PLAYBACK) ? " playback" : "",
	    (props & AUDIO_PROP_CAPTURE) ? " capture" : "",
	    (props & AUDIO_PROP_FULLDUPLEX) ? ", full duplex" : "",
	    (props & AUDIO_PROP_INDEPENDENT) ? ", independent" : "");
}

CFATTACH_DECL_NEW(audio, sizeof(struct audio_softc), audio_match,
    audio_attach, NULL, NULL);

int
audioprint(void *aux, const char *pnp)
{
	(void)aux;
	if (pnp != NULL)
		aprint_normal("audio at %s", pnp);
	return UNCONF;
}

device_t
audio_attach_mi(const struct audio_hw_if *ahwp, void *hdlp, device_t dev)
{
	struct audio_attach_args arg;

	arg.type = AUDIODEV_TYPE_AUDIO;
	arg.hwif = ahwp;
	arg.hdl = hdlp;
	return config_found(dev, &arg, audioprint,
	    CFARGS(.iattr = "audiobus"));
}

/* Give the format number afp->index of the valid formats. */
int
audio_query_format(const struct audio_format *format, int nformats,
    audio_format_query_t *afp)
{
	int i, idx = 0;

	for (i = 0; i < nformats; i++) {
		if (!AUFMT_IS_VALID(&format[i]))
			continue;
		if (afp->index == idx) {
			afp->fmt = format[i];
			return 0;
		}
		idx++;
	}
	return EINVAL;
}
