#ifndef WLLINK_FILES_H
#define WLLINK_FILES_H

#include "proto.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct FileMgr FileMgr;

typedef bool (*FileSendPktCb)(void *ud, const uint8_t *payload, size_t len);

FileMgr *files_create(FileSendPktCb send_cb, void *ud);
void files_destroy(FileMgr *fm);

/* Queue a local file to send to the connected phone */
bool files_queue_send(FileMgr *fm, const char *local_path);

/* Drive outgoing file chunks (call from main loop while files_has_pending_tx()) */
bool files_has_pending_tx(const FileMgr *fm);
void files_pump_tx(FileMgr *fm);

/* Handle incoming CH_FILE packet from phone */
void files_on_packet(FileMgr *fm, const uint8_t *pkt, size_t len);

/* Cancel all active transfers on disconnect */
void files_reset(FileMgr *fm);

#endif
