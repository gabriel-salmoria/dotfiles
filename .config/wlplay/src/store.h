#ifndef WLPLAY_STORE_H
#define WLPLAY_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    STORE_TAB_DISCOVER = 0,
    STORE_TAB_SPECIALS,
    STORE_TAB_TOP_SELLERS,
    STORE_TAB_NEW,
    STORE_TAB_UPCOMING,
    STORE_TAB_FREE,
    STORE_TAB_BROWSE,
    STORE_TAB_SEARCH,
} StoreTab;

typedef enum {
    STORE_SORT_TOP_SELLERS = 0,
    STORE_SORT_POPULAR,
    STORE_SORT_TOP_RATED,
    STORE_SORT_TRENDING,
    STORE_SORT_NEWEST,
} StoreSort;

typedef enum {
    STORE_PRICE_ANY = 0,
    STORE_PRICE_ON_SALE,
    STORE_PRICE_50_OFF,
    STORE_PRICE_UNDER_50,
    STORE_PRICE_FREE,
} StorePriceFilter;

typedef enum {
    WL_SORT_ON_SALE = 0,
    WL_SORT_DISCOUNT,
    WL_SORT_PRICE,
    WL_SORT_ADDED,
    WL_SORT_NAME,
} WishlistSort;

typedef struct {
    const char *name;
    uint32_t tagid;
} StoreCategory;

typedef struct {
    StoreTab tab;
    uint32_t tagid;
    StoreSort sort;
    StorePriceFilter price;
} StoreQuery;

typedef struct {
    uint32_t appid;
    char name[192];
    char developer[128];
    char publisher[128];
    char cover_url[320];
    char main_url[320];
    char header_url[320];
    char tag_summary[80];
    uint32_t tagids[4];
    int tag_count;

    int discount_pct;
    int final_cents;
    int orig_cents;
    char price_str[32];
    char orig_price_str[32];

    char review_label[64];
    int review_pct;
    int review_count;

    bool win_ok;
    bool lin_ok;
    bool is_free;

    int64_t date_added;
    char release_str[48];
} StoreItem;

typedef struct {
    StoreItem base;
    char short_desc[1024];
    char genres[192];
    char genre_names[6][40];
    uint32_t genre_tagids[6];
    int genre_count;
    char screenshots[6][320];
    char screenshots_thumb[6][320];
    int shot_count;
    char protondb_tier[24];
    int protondb_total;
    StoreItem similar[12];
    int similar_count;
    bool loaded;
} StoreDetail;

typedef enum {
    DISCOVER_FEATURED = 0,
    DISCOVER_SPECIALS,
    DISCOVER_TOP_SELLERS,
    DISCOVER_UNDER_50,
    DISCOVER_NEW,
} DiscoverShelf;

typedef struct StoreClient StoreClient;

/* Category & tag helpers */
size_t store_category_count(void);
const StoreCategory *store_category_get(size_t idx);
const char *store_category_name(uint32_t tagid);
uint32_t store_tagid_for_genre_name(const char *genre_name);

StoreClient *store_create(const char *config_dir, const char *steamid64);
void store_destroy(StoreClient *sc);

int store_get_fd(const StoreClient *sc);
bool store_pump(StoreClient *sc, char *toast_out, size_t toast_cap);

/* Async triggers (ZERO network traffic until explicitly called!) */
void store_req_discover(StoreClient *sc, bool force);
void store_req_browse(StoreClient *sc, StoreQuery q, bool force);
void store_req_browse_more(StoreClient *sc);
void store_req_search(StoreClient *sc, const char *query);
void store_req_wishlist(StoreClient *sc, bool force);
void store_req_detail(StoreClient *sc, uint32_t appid);
void store_req_wishlist_toggle(StoreClient *sc, uint32_t appid, bool add);

/* Steam Guard QR Auth */
void store_qr_begin(StoreClient *sc);
void store_qr_poll(StoreClient *sc);
void store_qr_cancel(StoreClient *sc);
void store_sign_out(StoreClient *sc);

/* Read-only UI accessors (safe on main thread after store_pump) */
const StoreItem *store_get_discover_shelf(const StoreClient *sc, DiscoverShelf shelf, size_t *out_count);
bool store_is_discover_loaded(const StoreClient *sc);
bool store_is_discover_loading(const StoreClient *sc);

const StoreItem *store_get_browse_items(const StoreClient *sc, size_t *out_count);
uint32_t store_get_browse_total(const StoreClient *sc);
bool store_is_browse_loading(const StoreClient *sc);
bool store_is_browse_loading_more(const StoreClient *sc);
bool store_browse_has_more(const StoreClient *sc);

const StoreItem *store_get_search_items(const StoreClient *sc, size_t *out_count);
bool store_is_search_loading(const StoreClient *sc);
const char *store_get_search_query(const StoreClient *sc);

const StoreItem *store_get_wishlist(const StoreClient *sc, size_t *out_count);
bool store_is_wishlist_loaded(const StoreClient *sc);
bool store_is_wishlist_loading(const StoreClient *sc);
int store_wishlist_sale_count(const StoreClient *sc);
bool store_is_wishlisted(const StoreClient *sc, uint32_t appid);

const StoreDetail *store_get_detail(const StoreClient *sc);
bool store_is_detail_loading(const StoreClient *sc);

bool store_is_signed_in(const StoreClient *sc);
bool store_qr_is_active(const StoreClient *sc);
const char *store_qr_url(const StoreClient *sc);
const char *store_qr_status(const StoreClient *sc);
bool store_qr_just_succeeded(StoreClient *sc);
uint32_t store_pending_wishlist_appid(const StoreClient *sc);
void store_set_pending_wishlist_appid(StoreClient *sc, uint32_t appid);

/* Sync fetches for --render-shot visual auditing */
void store_fetch_discover_sync(StoreClient *sc);
void store_fetch_browse_sync(StoreClient *sc, StoreQuery q);
void store_fetch_wishlist_sync(StoreClient *sc);
void store_fetch_detail_sync(StoreClient *sc, uint32_t appid);
void store_qr_begin_sync(StoreClient *sc);

#endif
