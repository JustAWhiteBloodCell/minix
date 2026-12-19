/*
 * The interface of libdrmkpi for the main program of a DRM driver process.
 */
#ifndef _DRMKPI_H_
#define _DRMKPI_H_

/*
 * Prepare the shim for the DRM devices: the minors of the DRM devices and
 * the ABI of the DRM ioctls. Call it before fbsdkpi_init(). Gives 0 or an
 * error number.
 */
int	drm_minix_init(void);

#endif /* !_DRMKPI_H_ */
