#ifndef WEBPATCH_H
#define WEBPATCH_H

/* Overlays the vendor SMS page script with an IMS-aware copy using a bind
 * mount. The original file is untouched and a reboot removes the overlay.
 * enabled == 0 unmounts a previous overlay. */
int webpatch_apply(const char *token, unsigned short port, int enabled,
                   const char *source);
int webpatch_restore(void);

#endif
