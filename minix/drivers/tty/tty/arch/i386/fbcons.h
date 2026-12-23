#ifndef _FBCONS_H
#define _FBCONS_H

int fbcons_init(const struct kinfo_fb *info, unsigned *cols, unsigned *lines);
void fbcons_stop(void);
int fbcons_update(const volatile u16_t *cells, int cursor);
void fbcons_invalidate(void);
void fbcons_loadfont(const u8_t *font);

#endif /* _FBCONS_H */
