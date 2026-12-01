/* SPDX-License-Identifier: BSD-2-Clause */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "mport.h"
#include "mport_private.h"

/* Bound both time and memory when diffing configuration files. */
#define MERGE_LINES 2048

struct line {
	/*@observer@*/ const char *bytes;
	size_t length;
};

struct edit {
	size_t start, end;
	size_t first, last;
};

struct diff {
	struct line *lines;
	struct edit *edits;
	size_t count;
};

static size_t
split_lines(const char *bytes, size_t length, struct line *lines)
{
	size_t count = 0;

	while (length != 0 && count < MERGE_LINES) {
		const char *end = memchr(bytes, '\n', length);
		size_t n = end == NULL ? length : (size_t)(end - bytes) + 1;

		lines[count++] = (struct line) { bytes, n };
		bytes += n;
		length -= n;
	}
	return length == 0 ? count : MERGE_LINES + 1;
}

static bool
line_equal(const struct line *a, const struct line *b)
{
	return a->length == b->length && memcmp(a->bytes, b->bytes, a->length) == 0;
}

/* Compute a longest common subsequence and coalesce each run of edits. */
static int
diff_lines(const struct line *base, size_t n, struct diff *diff, size_t m)
{
	size_t stride = m + 1;
	uint16_t *lcs = calloc((n + 1) * stride, sizeof(*lcs));
	size_t i = 0, j = 0;

	if (lcs == NULL)
		return -1;
	for (size_t a = n; a-- > 0;) {
		for (size_t b = m; b-- > 0;) {
			uint16_t down = lcs[(a + 1) * stride + b];
			uint16_t right = lcs[a * stride + b + 1];
			lcs[a * stride + b] = line_equal(&base[a], &diff->lines[b]) ?
			    1 + lcs[(a + 1) * stride + b + 1] :
			    MAX(down, right);
		}
	}

	while (i < n || j < m) {
		if (i < n && j < m && line_equal(&base[i], &diff->lines[j])) {
			i++;
			j++;
			continue;
		}
		struct edit *edit = &diff->edits[diff->count++];
		edit->start = i;
		edit->first = j;
		do {
			if (j == m ||
			    (i < n && lcs[(i + 1) * stride + j] >= lcs[i * stride + j + 1]))
				i++;
			else
				j++;
		} while (
		    (i < n || j < m) && !(i < n && j < m && line_equal(&base[i], &diff->lines[j])));
		edit->end = i;
		edit->last = j;
	}
	free(lcs);
	return 0;
}

static bool
same_edit(
    const struct diff *left, const struct edit *a, const struct diff *right, const struct edit *b)
{
	if (a->start != b->start || a->end != b->end || a->last - a->first != b->last - b->first)
		return false;
	for (size_t i = 0; i < a->last - a->first; i++) {
		if (!line_equal(&left->lines[a->first + i], &right->lines[b->first + i]))
			return false;
	}
	return true;
}

static void
append_lines(char *out, size_t *length, const struct line *lines, size_t start, size_t end)
{
	for (size_t i = start; i < end; i++) {
		memcpy(out + *length, lines[i].bytes, lines[i].length);
		*length += lines[i].length;
	}
}

/* Return 0 for a clean merge, 1 for a conflict or unsupported text, -1 on error. */
int
mport_config_merge(/*@notnull@*/ const char *old, size_t oldlen,
    /*@notnull@*/ const char *local, size_t locallen, /*@notnull@*/ const char *new, size_t newlen,
    /*@out@*/ /*@null@*/ char **output, /*@out@*/ size_t *length)
{
	struct line *base = NULL;
	struct diff left = { 0 }, right = { 0 };
	char *merged = NULL;
	size_t n, l, r, i = 0, j = 0, pos = 0;
	int result = -1;

	*output = NULL;
	*length = 0;
	if (memchr(old, '\0', oldlen) || memchr(local, '\0', locallen) || memchr(new, '\0', newlen))
		return 1;

	base = calloc(MERGE_LINES, sizeof(*base));
	left.lines = calloc(MERGE_LINES, sizeof(*left.lines));
	right.lines = calloc(MERGE_LINES, sizeof(*right.lines));
	left.edits = calloc(MERGE_LINES + 1, sizeof(*left.edits));
	right.edits = calloc(MERGE_LINES + 1, sizeof(*right.edits));
	merged = malloc(oldlen + locallen + newlen + 1);
	if (base == NULL || left.lines == NULL || right.lines == NULL || left.edits == NULL ||
	    right.edits == NULL || merged == NULL)
		goto done;
	n = split_lines(old, oldlen, base);
	l = split_lines(local, locallen, left.lines);
	r = split_lines(new, newlen, right.lines);
	if (n > MERGE_LINES || l > MERGE_LINES || r > MERGE_LINES) {
		result = 1;
		goto done;
	}
	if (diff_lines(base, n, &left, l) != 0 || diff_lines(base, n, &right, r) != 0)
		goto done;

	while (i < left.count || j < right.count) {
		const struct edit *a = i < left.count ? &left.edits[i] : NULL;
		const struct edit *b = j < right.count ? &right.edits[j] : NULL;
		const struct edit *edit;
		const struct diff *diff;

		if (a != NULL && (b == NULL || (a->start < b->start && a->end <= b->start))) {
			edit = a;
			diff = &left;
			i++;
		} else if (b != NULL &&
		    (a == NULL || (b->start < a->start && b->end <= a->start))) {
			edit = b;
			diff = &right;
			j++;
		} else if (a != NULL && b != NULL && same_edit(&left, a, &right, b)) {
			edit = a;
			diff = &left;
			i++;
			j++;
		} else {
			result = 1;
			goto done;
		}
		append_lines(merged, length, base, pos, edit->start);
		append_lines(merged, length, diff->lines, edit->first, edit->last);
		pos = edit->end;
	}
	append_lines(merged, length, base, pos, n);
	*output = merged;
	merged = NULL;
	result = 0;

done:
	free(base);
	free(left.lines);
	free(right.lines);
	free(left.edits);
	free(right.edits);
	free(merged);
	return result;
}
