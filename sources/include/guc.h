#pragma once

#include <virtual.h>

typedef enum {
	OD_GUC_FORWARD,
	OD_GUC_REPLY,
	OD_GUC_ATTACH,
	OD_GUC_INVALID,
} od_guc_action_t;

int od_guc_set(od_client_t *client, const od_query_ctx_t *ctx,
	       od_virtual_portal_t *portal, od_guc_action_t *action);
int od_guc_show(od_client_t *client, const char *name,
		od_virtual_portal_t *portal, bool *handled);
