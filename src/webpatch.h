#ifndef WEBPATCH_H
#define WEBPATCH_H

/* Bind-mount IMS controls over supported vendor assets for this run. */
int webpatch_apply(unsigned short port, const char *source);
int webpatch_restore(void);

#endif
