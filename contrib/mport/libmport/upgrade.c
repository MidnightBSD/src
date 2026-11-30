/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2021, 2022 Lucas Holt
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include "mport.h"
#include "mport_private.h"

#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <stddef.h>
#include <err.h>

#if defined(__MidnightBSD__)
#include <ohash.h>
#endif

/* Splint does not model ohash callbacks, asprintf, or mport's vector ownership well here. */
/*@-boolint -boundsread -boundswrite -compdef -fcnuse -likelyboundsread@*/
/*@-mustfreeonly -nullpass -nullret -nullstate -paramuse -predboolint -retvalint@*/
/*@-temptrans -unrecog -usedef -varuse@*/

#if defined(__MidnightBSD__) && __MidnightBSD_version >= 402000
static /*@null@*/ void *ecalloc(size_t, size_t, void *);
static void efree(void *, void *);
#else
static /*@null@*/ void *ecalloc(size_t, void *);
static void efree(void *, size_t, void *);
#endif

static /*@null@*/ void *
#if defined(__MidnightBSD__) && __MidnightBSD_version >= 402000
ecalloc(size_t nmemb, size_t size, void *data)
#else
ecalloc(size_t s1, void *data)
#endif
{
	void *p;

#if defined(__MidnightBSD__) && __MidnightBSD_version >= 402000
	if (!(p = calloc(nmemb, size)))
		err(1, "calloc");
#else
	if (!(p = malloc(s1)))
		err(1, "malloc");
	memset(p, 0, s1);
#endif
	return p;
}

static void
#if defined(__MidnightBSD__) && __MidnightBSD_version >= 402000
efree(void *p, void *data)
#else
efree(void *p, size_t s1, void *data)
#endif
{
	free(p);
}

/*
 * Whether an installed package is registered for a release older than the
 * target.  A copy with no recorded release predates release tracking and is
 * not treated as stale.
 */
bool
mport_pkgmeta_is_stale_release(mportInstance *mport, const mportPackageMeta *pack)
{
	char *target;
	bool stale;

	if (pack == NULL || pack->os_release == NULL || pack->os_release[0] == '\0')
		return false;

	if ((target = mport_get_osrelease(mport)) == NULL)
		return false;

	stale = mport_version_cmp(pack->os_release, target) < 0;
	free(target);

	return stale;
}

MPORT_PUBLIC_API int
mport_upgrade(mportInstance *mport)
{
	mportPackageMeta **packs, **packs_orig = NULL;
	mportPackageMeta **kept;
	mportPackageMeta **sorted_packs = NULL;
	int package_count = 0;
	int skipped_system = 0;
	int total = 0;
	int updated = 0;
	int resultCode = MPORT_OK;
#if defined(__MidnightBSD__)
	struct ohash_info info = { 0, NULL, ecalloc, efree, NULL };
	struct ohash h;
#endif
	unsigned int slot;
	char *key = NULL;
	char *msg;
	char *replace_msg;
	char *default_target;
	mportIndexEntry **ieUpdateMe;
	mportIndexMovedEntry **movedEntries;
	mportPackageMeta *pack;
	int match;
	int i;

	if (mport == NULL) {
		RETURN_ERROR(MPORT_ERR_FATAL, "mport not initialized\n");
	}

	if (mport_pkgmeta_list(mport, &packs_orig) != MPORT_OK) {
		RETURN_ERROR(MPORT_ERR_FATAL, "Couldn't load package list\n");
	}

	if (packs_orig == NULL) {
		SET_ERROR(MPORT_ERR_FATAL, "No packages installed");
		mport_call_msg_cb(mport, "No packages installed\n");
		return (MPORT_ERR_FATAL);
	}

	/*
	 * upgrade handles application packages only.  System packages make up
	 * the OS and are updated by their own command, so drop them from the
	 * list here; nothing below (moved/expired handling, either pass) ever
	 * sees them.
	 */
	packs = packs_orig;
	kept = packs_orig;
	while (*packs != NULL) {
		if ((*packs)->type == MPORT_TYPE_SYSTEM) {
			mport_pkgmeta_free(*packs);
			skipped_system++;
		} else {
			*kept++ = *packs;
			package_count++;
		}
		packs++;
	}
	*kept = NULL;

	if (skipped_system > 0)
		mport_call_msg_cb(mport,
		    "Skipping %d system package%s; upgrade only handles applications\n",
		    skipped_system, skipped_system == 1 ? "" : "s");

	if (package_count == 0) {
		mport_pkgmeta_vec_free(packs_orig);
		mport_call_msg_cb(mport, "Packages updated: %d\nTotal: %d\n", updated, total);
		return (MPORT_OK);
	}

#if defined(__MidnightBSD__)
	ohash_init(&h, 6, &info);
#endif

	// check for moved/expired packages first
	packs = packs_orig;
	while (*packs != NULL) {
		movedEntries = NULL;

#if defined(__MidnightBSD__)
		slot = ohash_qlookup(&h, (*packs)->name);
		key = ohash_find(&h, slot);
		if (key != NULL) {
			packs++;
			continue;
		}
#endif

		if (mport_moved_lookup(mport, (*packs)->origin, &movedEntries) != MPORT_OK ||
		    movedEntries == NULL || *movedEntries == NULL) {
			mport_index_moved_entry_free_vec(movedEntries);
			packs++;
			continue;
		}

		if ((*movedEntries)->date[0] != '\0') {
			if (asprintf(&msg,
				"Package %s is deprecated with expiration date %s. Do you want to remove it?",
				(*packs)->name, (*movedEntries)->date) == -1)
				msg = NULL;
			if (msg != NULL &&
			    (mport->confirm_cb)(msg, "Delete", "Don't delete", 1) == MPORT_OK) {
				(*packs)->action = MPORT_ACTION_DELETE;
				mport_delete_primative(mport, (*packs), 1);
#if defined(__MidnightBSD__)
				ohash_insert(&h, slot, (*packs)->name);
#endif
			}
			free(msg);
			msg = NULL;

			mport_index_moved_entry_free_vec(movedEntries);
			packs++;
			continue;
		}

		if ((*movedEntries)->moved_to_pkgname != NULL &&
		    (*movedEntries)->moved_to_pkgname[0] != '\0') {
			mport_call_msg_cb(mport, "Package %s has moved to %s. Migrating %s\n",
			    (*packs)->name, (*movedEntries)->moved_to_pkgname,
			    (*movedEntries)->moved_to_pkgname);
			(*packs)->action = MPORT_ACTION_UPGRADE;
			mport_delete_primative(mport, (*packs), 1);
			// TODO: how to mark this action as an update?
			mport_install_single(mport, (*movedEntries)->moved_to_pkgname, NULL, NULL,
			    (*packs)->automatic);
#if defined(__MidnightBSD__)
			ohash_insert(&h, slot, (*packs)->name);
			slot = ohash_qlookup(&h, (*movedEntries)->moved_to_pkgname);
			ohash_insert(&h, slot, (*movedEntries)->moved_to_pkgname);
#endif
		}
		mport_index_moved_entry_free_vec(movedEntries);
		packs++;
	}

	sorted_packs = mport_pkgmeta_sort_dependencies(mport, packs_orig, package_count, true);
	if (sorted_packs == NULL) {
		resultCode = MPORT_ERR_FATAL;
		goto cleanup;
	}

	/*
	 * Pass 1: packages still registered for an older release, lowest-level
	 * dependencies first.  Their libraries may carry different symbols or
	 * shared library versions than the rest of the system expects, so they
	 * are brought to the current release before any ordinary upgrade runs
	 * against them.  Anything updated here is skipped by pass 2.
	 */
	for (i = 0; i < package_count; i++) {
		pack = sorted_packs[i];
		if (!mport_pkgmeta_is_stale_release(mport, pack))
			continue;
#if defined(__MidnightBSD__)
		slot = ohash_qlookup(&h, pack->name);
		key = ohash_find(&h, slot);
		if (key != NULL)
			continue;
#endif
		match = mport_index_check(mport, pack);
		if (match == 2)
			continue; /* renamed or default-version change: pass 2 asks */
		if (match != 1) {
			mport_call_msg_cb(mport,
			    "No update is available for %s, which was built for MidnightBSD %s\n",
			    pack->name, pack->os_release);
			continue;
		}

		mport_call_msg_cb(mport, "Updating %s (built for MidnightBSD %s)\n", pack->name,
		    pack->os_release);
		pack->action = MPORT_ACTION_UPGRADE;
		if (mport_update(mport, pack->name) != MPORT_OK) {
			mport_call_msg_cb(mport, "Error updating %s\n", pack->name);
		} else {
			updated++;
#if defined(__MidnightBSD__)
			ohash_insert(&h, slot, pack->name);
#endif
		}
	}

	// pass 2: update packages that haven't moved already, lowest-level dependencies first
	for (i = 0; i < package_count; i++) {
		pack = sorted_packs[i];
#if defined(__MidnightBSD__)
		slot = ohash_qlookup(&h, pack->name);
		key = ohash_find(&h, slot);
		if (key == NULL) {
#endif
			match = mport_index_check(mport, pack);
			if (match == 1) {
				mport_call_msg_cb(mport, "Updating %s\n", pack->name);
				pack->action = MPORT_ACTION_UPGRADE;
				if (mport_update(mport, pack->name) != MPORT_OK) {
					mport_call_msg_cb(mport, "Error updating %s\n", pack->name);
				} else {
					updated++;
#if defined(__MidnightBSD__)
					ohash_insert(&h, slot, pack->name);
#endif
				}
			} else if (match == 2) {
				default_target = NULL;
				if (mport_index_resolve_default_pkgname(
					mport, pack->name, &default_target) != MPORT_OK) {
					resultCode = mport_err_code();
					goto cleanup;
				}
				if (default_target != NULL) {
					free(default_target);
					default_target = NULL;
					if (mport_update(mport, pack->name) != MPORT_OK) {
						mport_call_msg_cb(
						    mport, "Error updating %s\n", pack->name);
					} else {
						updated++;
#if defined(__MidnightBSD__)
						ohash_insert(&h, slot, pack->name);
#endif
					}
					total++;
					continue;
				}

				ieUpdateMe = NULL;
				if (mport_index_lookup_pkgname(mport, pack->origin, &ieUpdateMe) !=
				    MPORT_OK) {
					SET_ERRORX(MPORT_ERR_WARN,
					    "Error Looking up package origin %s", pack->origin);
					resultCode = MPORT_OK;
					goto cleanup;
				}

				if (ieUpdateMe == NULL || *ieUpdateMe == NULL) {
					mport_index_entry_free_vec(ieUpdateMe);
					ieUpdateMe = NULL;
					continue;
				}

				replace_msg = NULL;
				(void)asprintf(&replace_msg,
				    "The package you have installed %s appears to have been replaced by %s. Do you want to update?",
				    pack->name, (*ieUpdateMe)->pkgname);
				if (replace_msg != NULL &&
				    (mport->confirm_cb)(replace_msg, "Update", "Don't Update", 0) !=
					MPORT_OK) {
					pack->action = MPORT_ACTION_UPGRADE;
					mport_delete_primative(mport, pack, 1);
					// TODO: how to mark this action as an update?
					mport_install_single(mport, (*ieUpdateMe)->pkgname, NULL,
					    NULL, pack->automatic);
#if defined(__MidnightBSD__)
					ohash_insert(&h, slot, (*ieUpdateMe)->pkgname);
#endif
					updated++;
				}
				free(replace_msg);
				replace_msg = NULL;
				mport_index_entry_free_vec(ieUpdateMe);
				ieUpdateMe = NULL;
			}
#if defined(__MidnightBSD__)
		}
#endif
		total++;
	}
cleanup:
	free(sorted_packs);
	mport_pkgmeta_vec_free(packs_orig);
	packs_orig = NULL;
	packs = NULL;
#if defined(__MidnightBSD__)
	ohash_delete(&h);
#endif

	if (resultCode == MPORT_OK)
		mport_call_msg_cb(mport, "Packages updated: %d\nTotal: %d\n", updated, total);
	return (resultCode);
}

int
mport_update_down(
    mportInstance *mport, mportPackageMeta *pack, struct ohash_info *info, struct ohash *h)
{
	mportPackageMeta **depends, **depends_orig;
	int ret = 0;
	unsigned int slot;
	char *key = NULL;

	if (mport_pkgmeta_get_downdepends(mport, pack, &depends_orig) == MPORT_OK) {
		if (depends_orig == NULL) {

#if defined(__MidnightBSD__)
			slot = ohash_qlookup(h, pack->name);
			key = ohash_find(h, slot);
#endif
			if (key == NULL) {
				if (mport_index_check(mport, pack)) {
					mport_call_msg_cb(mport, "Updating %s\n", pack->name);
					pack->action = MPORT_ACTION_UPGRADE;
					if (mport_update(mport, pack->name) != 0) {
						mport_call_msg_cb(
						    mport, "Error updating %s\n", pack->name);
						ret = 0;
					} else {
						ret = 1;
#if defined(__MidnightBSD__)
						ohash_insert(h, slot, pack->name);
#endif
					}
				} else
					ret = 0;
			} else {
				ret = 0;
			}
		} else {
			depends = depends_orig;
			while (*depends != NULL) {
#if defined(__MidnightBSD__)
				slot = ohash_qlookup(h, (*depends)->name);
				key = ohash_find(h, slot);
#endif
				if (key == NULL) {
					ret += mport_update_down(mport, (*depends), info, h);
					if (mport_index_check(mport, *depends)) {
						mport_call_msg_cb(mport, "Updating depends %s\n",
						    (*depends)->name);
						(*depends)->action = MPORT_ACTION_UPGRADE;
						if (mport_update(mport, (*depends)->name) != 0) {
							mport_call_msg_cb(mport,
							    "Error updating %s\n",
							    (*depends)->name);
						} else {
							ret++;
#if defined(__MidnightBSD__)
							ohash_insert(h, slot, (*depends)->name);
#endif
						}
					}
				}
				depends++;
			}
			if (mport_index_check(mport, pack)) {
				if (mport_update(mport, pack->name) != 0) {
					mport_call_msg_cb(mport, "Error updating %s\n", pack->name);
				} else {
					ret++;

#if defined(__MidnightBSD__)
					slot = ohash_qlookup(h, pack->name);
					key = ohash_find(h, slot);
					if (key == NULL)
						ohash_insert(h, slot, pack->name);
#endif
				}
			}
		}
		mport_pkgmeta_vec_free(depends_orig);
		depends_orig = NULL;
		depends = NULL;
	}

	return (ret);
}
/*@=boolint =boundsread =boundswrite =compdef =fcnuse =likelyboundsread@*/
/*@=mustfreeonly =nullpass =nullret =nullstate =paramuse =predboolint =retvalint@*/
/*@=temptrans =unrecog =usedef =varuse@*/
