#pragma once
#include "src/system/core/json.h"
#include "abs_profiles.h"
#include "src/system/net/http.h"

// One verified /api/me response per browse job. Start zeroed and free after use.
typedef struct { char *body; json_doc_t doc; } abs_progress_page_t;
bool audiobookshelf_episode_progress(const abs_auth_snapshot_t *auth, http_op_t *op, char *owner, abs_progress_page_t *page);
void audiobookshelf_progress_free(abs_progress_page_t *page);
