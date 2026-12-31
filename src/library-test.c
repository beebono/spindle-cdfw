// SPDX-License-Identifier: GPL-2.0-or-later
/* On the computer: what the library makes of a folder. The folder is made and
 * the answers checked by tools/library-test.sh. */
#include <stdio.h>
#include <string.h>

#include "library.h"

static const char *tail(const char *p, const char *root)
{
	return *p ? p + strlen(root) + 1 : "-";
}

int main(int argc, char **argv)
{
	const char *roots[] = { argc > 1 ? argv[1] : "." };
	struct library l;

	library_scan(&l, roots, 1);
	if (argc > 2)
		library_albums(&l, roots, 1);
	for (int i = 0; i < l.n; i++) {
		static const char *const takes[] = { "", " *GAME", " *JUKE", " *BOTH" };

		printf("%s%s\n", l.game[i].name, takes[l.game[i].swaps]);
		for (int d = 0; d < l.game[i].discs; d++) {
			const struct disc *x = &l.game[i].disc[d];

			printf("  %d %s [%s] %s %s\n", x->number, tail(x->path, roots[0]), x->title,
			       tail(x->cover, roots[0]), tail(x->label, roots[0]));
		}
	}
	if (library_stamp(roots, 1) != l.stamp)
		return 1;
	library_free(&l);
	return 0;
}
