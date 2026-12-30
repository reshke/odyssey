/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <odyssey.h>
#include <string.h>

#include <kiwi/kiwi.h>

#include <guc.h>
#include <client.h>
#include <global.h>
#include <instance.h>
#include <rules.h>
#include <dns.h>
#include <address.h>
#include <od_memory.h>
#include <frontend.h>
#include <util.h>
#include <option.h>
#include <query.h>
#include <tsa.h>

static int od_guc_set_appname(od_client_t *client, const od_query_ctx_t *ctx,
			      od_virtual_portal_t *portal,
			      od_guc_action_t *action)
{
	if (!client->rule->application_name_add_host) {
		return OK_RESPONSE;
	}

	int rc;
	char original_appname[64];
	size_t len = od_min(strlen(ctx->s2), sizeof(original_appname));
	snprintf(original_appname, sizeof(original_appname), "%s", ctx->s2);

	char peer_name[KIWI_MAX_VAR_SIZE];
	rc = od_getpeername(client->io.io, peer_name, sizeof(peer_name), 1, 0);
	if (rc != 0) {
		od_gerror(client, client->server,
			  "can't get peer name, errno = %d (%s)",
			  mm_errno_get(), strerror(mm_errno_get()));
		goto error;
	}

	if (client->server == NULL) {
		/* we will write to server - need to attach if not yet */
		*action = OD_GUC_ATTACH;
		return OK_RESPONSE;
	}

	char suffix[KIWI_MAX_VAR_SIZE];
	od_snprintf(suffix, sizeof(suffix), " - %s", peer_name);

	char appname[64];
	int appname_len = od_concat_prefer_right(appname, sizeof(appname),
						 original_appname, len, suffix,
						 strlen(suffix));

	od_snprintf(portal->query_storage, sizeof(portal->query_storage),
		    "set application_name to \'%.*s\';", appname_len, appname);
	od_virtual_portal_query_iov_add(portal, portal->query_storage,
					strlen(portal->query_storage) + 1);
	*action = OD_GUC_REPLY;
	return OK_RESPONSE;

error:
	/* can't handle, let pg do plain version of the query */
	return OK_RESPONSE;
}

static int od_guc_set_tsa(od_client_t *client, const od_query_ctx_t *ctx,
			  od_virtual_portal_t *portal, od_guc_action_t *action)
{
	const char *option_value;
	size_t option_value_len;
	od_server_t *server;
	od_instance_t *instance = client->global->instance;

	server = client->server;

	option_value = ctx->s2;
	option_value_len = strlen(option_value);

	/* for now, very straightforward logic, as there is only one supported param */
	if (option_value_len == strlen("read-only") &&
	    strncasecmp(option_value, "read-only", option_value_len) == 0) {
		kiwi_vars_set(&client->vars,
			      KIWI_VAR_ODYSSEY_TARGET_SESSION_ATTRS,
			      "read-only", strlen("read-only"));
	} else if (option_value_len == strlen("read-write") &&
		   strncasecmp(option_value, "read-write", option_value_len) ==
			   0) {
		kiwi_vars_set(&client->vars,
			      KIWI_VAR_ODYSSEY_TARGET_SESSION_ATTRS,
			      "read-write", strlen("read-write"));
	} else if (option_value_len == strlen("any") &&
		   strncasecmp(option_value, "any", option_value_len) == 0) {
		kiwi_vars_set(&client->vars,
			      KIWI_VAR_ODYSSEY_TARGET_SESSION_ATTRS, "any",
			      strlen("any"));
	} else if (option_value_len == strlen("prefer-standby") &&
		   strncasecmp(option_value, "prefer-standby",
			       option_value_len) == 0) {
		kiwi_vars_set(&client->vars,
			      KIWI_VAR_ODYSSEY_TARGET_SESSION_ATTRS,
			      "prefer-standby", strlen("prefer-standby"));
	} else {
		od_debug(&instance->logger, client, server,
			 "unsupported tsa hint %.*s", (int)option_value_len,
			 option_value);

		*action = OD_GUC_INVALID;
		return OK_RESPONSE;
	}

	od_debug(&instance->logger, client, server, "parsed tsa hint %.*s",
		 (int)option_value_len, option_value);

	if (od_virtual_portal_set_notice(portal) != 0) {
		return NOT_OK_RESPONSE;
	}
	if (od_virtual_portal_set_complete(portal, "SET") != 0) {
		return NOT_OK_RESPONSE;
	}
	*action = OD_GUC_REPLY;
	return OK_RESPONSE;
}

/*
 * SET odyssey.execute_on_host TO 'host[:port]' - attach only to this storage
 * host, bypassing balancing; empty value (or DEFAULT) resets the hint
 */
static int od_guc_set_execute_on_host(od_client_t *client,
				      const od_query_ctx_t *ctx,
				      od_virtual_portal_t *portal,
				      od_guc_action_t *action)
{
	od_instance_t *instance = client->global->instance;
	const char *value = ctx->s2;
	size_t value_len = strlen(value);

	if (value_len == 0) {
		od_address_destroy(&client->execute_on_host);
		od_address_init(&client->execute_on_host);

		od_debug(&instance->logger, client, client->server,
			 "execute_on_host hint is reset");

		if (od_virtual_portal_set_notice(portal) != 0) {
			return NOT_OK_RESPONSE;
		}
		if (od_virtual_portal_set_complete(portal, "SET") != 0) {
			return NOT_OK_RESPONSE;
		}
		*action = OD_GUC_REPLY;
		return OK_RESPONSE;
	}

	od_address_t *addrs = NULL;
	size_t count = 0;
	if (od_parse_addresses(value, &addrs, &count) != OK_RESPONSE) {
		*action = OD_GUC_INVALID;
		return OK_RESPONSE;
	}

	if (count != 1 || !od_frontend_host_is_known(client, &addrs[0])) {
		for (size_t i = 0; i < count; ++i) {
			od_address_destroy(&addrs[i]);
		}
		od_free(addrs);

		od_debug(&instance->logger, client, client->server,
			 "unknown execute_on_host %.*s", (int)value_len, value);

		*action = OD_GUC_INVALID;
		return OK_RESPONSE;
	}

	/* od_address_move destroys the previous value */
	od_address_move(&client->execute_on_host, &addrs[0]);
	od_free(addrs);

	od_debug(&instance->logger, client, client->server,
		 "parsed execute_on_host hint %.*s", (int)value_len, value);

	if (od_virtual_portal_set_notice(portal) != 0) {
		return NOT_OK_RESPONSE;
	}
	if (od_virtual_portal_set_complete(portal, "SET") != 0) {
		return NOT_OK_RESPONSE;
	}
	*action = OD_GUC_REPLY;
	return OK_RESPONSE;
}

static int od_guc_set_parser_mode(od_client_t *client,
				  const od_query_ctx_t *ctx,
				  od_virtual_portal_t *portal,
				  od_guc_action_t *action)
{
	int mode;
	if (strcmp(ctx->s2, "full") == 0) {
		mode = OD_CONFIG_QUERY_PARSING_MODE_FULL;
	} else if (strcmp(ctx->s2, "mini") == 0) {
		mode = OD_CONFIG_QUERY_PARSING_MODE_MINIMAL;
	} else if (strcmp(ctx->s2, "disabled") == 0) {
		int rc = od_virtual_portal_set_errorf(
			portal, KIWI_FEATURE_NOT_SUPPORTED,
			"Use query_parsing_mode disabled in the Odyssey configuration.",
			"disabling the SQL parser for a session is not supported");
		*action = OD_GUC_REPLY;
		return rc == 0 ? OK_RESPONSE : NOT_OK_RESPONSE;
	} else if (ctx->s2[0] == '\0') {
		mode = -1;
	} else {
		*action = OD_GUC_INVALID;
		return OK_RESPONSE;
	}
	if (od_virtual_portal_set_notice(portal) != 0 ||
	    od_virtual_portal_set_complete(portal, "SET") != 0) {
		return NOT_OK_RESPONSE;
	}
	client->parser_mode = mode;
	*action = OD_GUC_REPLY;
	return OK_RESPONSE;
}

static int od_guc_set_pooling_mode(od_client_t *client,
				   const od_query_ctx_t *ctx,
				   od_virtual_portal_t *portal,
				   od_guc_action_t *action)
{
	(void)client;
	if (od_virtual_portal_set_errorf(
		    portal, KIWI_CANT_CHANGE_RUNTIME_PARAM, NULL,
		    "parameter \"%s\" cannot be changed now", ctx->s1) != 0) {
		return NOT_OK_RESPONSE;
	}
	*action = OD_GUC_REPLY;
	return OK_RESPONSE;
}

static int od_guc_show_parser_mode(od_client_t *client, const char *name,
				   od_virtual_portal_t *portal)
{
	static const char *names[] = { "disabled", "mini", "full" };
	return od_virtual_portal_show_str(portal, name,
					  names[od_query_parser_mode(client)]);
}

static int od_guc_show_tsa(od_client_t *client, const char *name,
			   od_virtual_portal_t *portal)
{
	od_target_session_attrs_t tsa = od_tsa_get_effective(client);
	const char *val = od_target_session_attrs_to_str(tsa);

	return od_virtual_portal_show_str(portal, name, val);
}

static int od_guc_show_execute_on_host(od_client_t *client, const char *name,
				       od_virtual_portal_t *portal)
{
	char addr[256] = "";

	if (client->execute_on_host.host != NULL) {
		od_address_to_str(&client->execute_on_host, addr,
				  sizeof(addr) - 1);
	}

	return od_virtual_portal_show_str(portal, name, addr);
}

static int od_guc_show_pooling_mode(od_client_t *client, const char *name,
				    od_virtual_portal_t *portal)
{
	const char *mode;

	switch (client->rule->pool->pool_type) {
	case OD_RULE_POOL_SESSION:
		mode = "session";
		break;
	case OD_RULE_POOL_TRANSACTION:
		mode = "transaction";
		break;
	case OD_RULE_POOL_STATEMENT:
		mode = "statement";
		break;
	default:
		mode = "unknown";
		break;
	}

	return od_virtual_portal_show_str(portal, name, mode);
}

static int od_guc_show_version(od_client_t *client, const char *name,
			       od_virtual_portal_t *portal)
{
	(void)client;
	char data[128];
	od_format_version_string(data, sizeof(data));
	return od_virtual_portal_show_str(portal, name, data);
}

typedef int (*od_guc_set_hook_t)(od_client_t *, const od_query_ctx_t *,
				 od_virtual_portal_t *, od_guc_action_t *);
typedef int (*od_guc_show_hook_t)(od_client_t *, const char *,
				  od_virtual_portal_t *);

typedef struct {
	const char *name;
	od_guc_set_hook_t set_hook;
	od_guc_show_hook_t show_hook;
	bool process_always;
} od_string_guc_t;

static const od_string_guc_t string_gucs[] = {
	{ "application_name", od_guc_set_appname, NULL, true },
	{ "odyssey.parser_mode", od_guc_set_parser_mode,
	  od_guc_show_parser_mode, false },
	{ "odyssey.target_session_attrs", od_guc_set_tsa, od_guc_show_tsa,
	  false },
	{ "odyssey.execute_on_host", od_guc_set_execute_on_host,
	  od_guc_show_execute_on_host, false },
	{ "odyssey.pooling_mode", od_guc_set_pooling_mode,
	  od_guc_show_pooling_mode, false },
	{ "odyssey.version", NULL, od_guc_show_version, false },
};

static const od_string_guc_t *od_guc_find(const char *name)
{
	for (size_t i = 0; i < lengthof(string_gucs); ++i) {
		if (strcmp(name, string_gucs[i].name) == 0) {
			return &string_gucs[i];
		}
	}
	return NULL;
}

int od_guc_set(od_client_t *client, const od_query_ctx_t *ctx,
	       od_virtual_portal_t *portal, od_guc_action_t *action)
{
	*action = OD_GUC_FORWARD;
	const od_string_guc_t *guc = od_guc_find(ctx->s1);
	if (guc == NULL || guc->set_hook == NULL) {
		return OK_RESPONSE;
	}
	if (!client->global->instance->config.virtual_processing &&
	    !guc->process_always) {
		return OK_RESPONSE;
	}
	return guc->set_hook(client, ctx, portal, action);
}

int od_guc_show(od_client_t *client, const char *name,
		od_virtual_portal_t *portal, bool *handled)
{
	*handled = false;
	if (!client->global->instance->config.virtual_processing) {
		return OK_RESPONSE;
	}
	const od_string_guc_t *guc = od_guc_find(name);
	if (guc == NULL || guc->show_hook == NULL) {
		return OK_RESPONSE;
	}
	if (guc->show_hook(client, name, portal) != OK_RESPONSE) {
		return NOT_OK_RESPONSE;
	}
	*handled = true;
	return OK_RESPONSE;
}
