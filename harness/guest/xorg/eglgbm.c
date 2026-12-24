/*
 * eglgbm: OpenGL ES 2 through EGL on GBM, on the DRM device, without X.
 * It opens /dev/dri/card0, makes a GBM device and an EGL display on it,
 * makes a context without a surface, clears a renderbuffer to a color and
 * reads the color back.
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <fcntl.h>
#include <gbm.h>
#include <stdio.h>
#include <unistd.h>

int
main(void)
{
	static const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2,
	    EGL_NONE };
	struct gbm_device *gbm;
	EGLDisplay dpy;
	EGLContext ctx;
	EGLint major, minor;
	GLuint fb, rb;
	unsigned char px[4];
	int fd;

	alarm(30);
	if ((fd = open("/dev/dri/card0", O_RDWR)) < 0) {
		perror("FAIL: open /dev/dri/card0");
		return 1;
	}
	if ((gbm = gbm_create_device(fd)) == NULL) {
		printf("FAIL: gbm_create_device\n");
		return 1;
	}
	printf("GBM backend: %s\n", gbm_device_get_backend_name(gbm));
	dpy = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, NULL);
	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor)) {
		printf("FAIL: eglInitialize: 0x%x\n", eglGetError());
		return 1;
	}
	printf("EGL vendor string: %s\nEGL version: %d.%d\n",
	    eglQueryString(dpy, EGL_VENDOR), major, minor);
	eglBindAPI(EGL_OPENGL_ES_API);
	ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctx_attr);
	if (ctx == EGL_NO_CONTEXT ||
	    !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		printf("FAIL: surfaceless context: 0x%x\n", eglGetError());
		return 1;
	}
	printf("GL renderer: %s\n", glGetString(GL_RENDERER));
	glGenFramebuffers(1, &fb);
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA4, 16, 16);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
	    GL_RENDERBUFFER, rb);
	glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	printf("pixel: %02x%02x%02x\n", px[0], px[1], px[2]);
	if (px[0] != 0 || px[1] != 0xff || px[2] != 0) {
		printf("FAIL: the pixel is not green\n");
		return 1;
	}
	printf("eglgbm: all checks pass\n");
	return 0;
}
