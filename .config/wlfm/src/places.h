#ifndef WLFM_PLACES_H
#define WLFM_PLACES_H

#include "render.h"
#include <limits.h>
#include <stdbool.h>

#define MAX_PLACES 32

typedef struct {
    char title[128];
    char path[PATH_MAX];
    VecGlyph glyph;
    bool is_trash;
    bool is_user_bookmark;
} PlaceItem;

typedef struct {
    PlaceItem items[MAX_PLACES];
    int count;
} PlaceList;

void places_load(PlaceList *pl);
bool places_add_bookmark(PlaceList *pl, const char *dir_path);
bool places_remove_bookmark(PlaceList *pl, int idx);

#endif
