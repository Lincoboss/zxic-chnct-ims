#ifndef WEBPATCH_H
#define WEBPATCH_H

/* Recover the vendor page left underneath older zxct-ims deployments. */
int webpatch_remove_legacy(void);

/* Bind-mount IMS controls over supported vendor assets for this run. */
int webpatch_apply(unsigned short port, const char *source);
int webpatch_restore(void);

#endif
