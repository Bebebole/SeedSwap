// SPDX-License-Identifier: GPL-2.0-only
// A name and an icon for a game going on HOME from a .nup (which has neither): typed in, picked from the SD card,
// or downloaded. The name comes from switchbrew's title lists (Switch 2: "Switch 2: Title list/Games", Switch 1:
// "Title list/Games"), as the page's wiki text; the icon from Nintendo's US store: ec.nintendo.com/apps/<title
// ID>/US leads to the game's store page, whose own product entry names its square image; Nintendo's image service
// gives it as a 384 x 384 JPEG, the size a Switch 2 HOME icon is.
//
// Nintendo: only that store page (its redirects included) and that one image are ever asked for. Every other
// Nintendo address is refused before any connection (titleinfo_host_policy, checked by plat_https_get on every
// request and redirect). The allowed ones are looked up with a public DNS server, not the console's (90DNS blocks
// them); everything else uses the console's DNS. Every request looks like a desktop browser's.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "platform.h"

#define TITLEINFO_ICON_SIZE 384          // the HOME icon's size, and the size the store's image service gives
#define TITLEINFO_ICON_DIR_NAME "icons"   // under SS_ROOT: images the icon picker lists

// The game's name in a switchbrew title list's wiki text (rows "| <title ID> || <name> || ..."), with wiki
// markup, HTML entities and the trademark signs taken out. False when the list has no row for it.
bool titleinfo_parse_switchbrew(const char *wikitext, uint64_t id, char *out, size_t outn);
// The URL of a store page's own product image (its square one, on assets.nintendo.com), asking Nintendo's image
// service for a 384 x 384 JPEG. False when there is none.
bool titleinfo_parse_store_icon(const char *html, char *out, size_t outn);
// The store page's own publisher (its schema.org product's publisher), "" when there is none.
bool titleinfo_parse_store_publisher(const char *html, char *out, size_t outn);

// What plat_https_get may do with a host and path: TITLEINFO_HOST_OTHER (not Nintendo: the console's DNS),
// TITLEINFO_HOST_STORE (the store page or its image: a public DNS server), TITLEINFO_HOST_REFUSED (any other Nintendo
// address: never contacted).
enum { TITLEINFO_HOST_REFUSED = -1, TITLEINFO_HOST_OTHER = 0, TITLEINFO_HOST_STORE = 1 };
int titleinfo_host_policy(const char *host, const char *path);
// The request headers of every download: a desktop browser's (no Accept-Encoding: the answers come uncompressed).
#define TITLEINFO_USER_AGENT \
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
#define TITLEINFO_ACCEPT "text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,*/*;q=0.8"
#define TITLEINFO_ACCEPT_LANGUAGE "en-US,en;q=0.9"
// Any JPEG or PNG made into a HOME icon: cropped to a square, scaled to 384 x 384 with Lanczos-3, a baseline JPEG.
// *jpeg is malloc'd.
bool titleinfo_icon_from_image(const uint8_t *data, size_t n, uint8_t **jpeg, size_t *jn);

// Downloads (plat_https_get). err says why when they return false. progress (optional) gets the bytes read and
// the total when known.
bool titleinfo_fetch_name(uint64_t id, char *out, size_t outn, HttpsProgressFn progress, void *user, char *err,
                          size_t errn);
// publisher (optional): the store page's publisher, "" when it has none.
bool titleinfo_fetch_icon(uint64_t id, uint8_t **jpeg, size_t *jn, char *publisher, size_t publisher_n,
                          HttpsProgressFn progress, void *user, char *err, size_t errn);
