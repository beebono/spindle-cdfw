/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef TAG_H
#define TAG_H
#include <stddef.h>
#include <stdint.h>

/* What an ID3v2 tag says, of what is of use here. */
struct tag {
	int disc, track;	/* or 0 */
	long size;		/* the tag's: the music starts there */
	long picture, picture_size;	/* where the front's is in the file, or 0 */
	int stuffed;		/* there are zeros in it to be taken out */
};
int is_song(const char *name);			/* by its ending: .mp3 or .wav */
void tag_read(const char *path, struct tag *t);
uint8_t *tag_picture(const char *path, size_t *size);	/* to be freed; or NULL */
#endif
