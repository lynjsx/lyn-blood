#ifndef LYN_NAMES_H
#define LYN_NAMES_H

/* What the messages of the shared files call the things of a language: its functions, its annotations. The ones here are C's.
 * A language with other names defines them in lyn_lang.h, which is read first, and leaves this file and the others alone.
 * What stands behind a name here says which values printf puts into it: all of them have to stay, in this order. */
#include "lyn_lang.h"

/* The annotations */
#ifndef LYN_SAY_INIT
#define LYN_SAY_INIT "@Init"
#endif
#ifndef LYN_SAY_JOB
#define LYN_SAY_JOB "@Job"
#endif
#ifndef LYN_SAY_SCHEDULED
#define LYN_SAY_SCHEDULED "@Scheduled"
#endif
#ifndef LYN_SAY_SERVICE
#define LYN_SAY_SERVICE "@Service"
#endif
#ifndef LYN_SAY_SERVICE_OF /* the name of a service */
#define LYN_SAY_SERVICE_OF "@Service(\"%.60s\")"
#endif
#ifndef LYN_SAY_MIDDLEWARE_OF /* the name of a middleware */
#define LYN_SAY_MIDDLEWARE_OF "@Middleware(\"%s\")"
#endif

/* Queries (lyn_query.c) */
#ifndef LYN_SAY_RAW_QUERY
#define LYN_SAY_RAW_QUERY "db_query"
#endif
#ifndef LYN_SAY_SELECT
#define LYN_SAY_SELECT "q_select"
#endif
#ifndef LYN_SAY_WHERE /* the column */
#define LYN_SAY_WHERE "q_where(\"%.60s\")"
#endif
#ifndef LYN_SAY_WHERE_IS /* the column, the sign */
#define LYN_SAY_WHERE_IS "q_where(\"%.60s\", \"%s\")"
#endif
#ifndef LYN_SAY_NULL
#define LYN_SAY_NULL "NULL"
#endif
#ifndef LYN_SAY_WHERE_IN
#define LYN_SAY_WHERE_IN "q_where_in"
#endif
#ifndef LYN_SAY_WHERE_IN_OF /* the column */
#define LYN_SAY_WHERE_IN_OF "q_where_in(\"%.60s\")"
#endif
#ifndef LYN_SAY_WHERE_NOT_IN_OF /* the column */
#define LYN_SAY_WHERE_NOT_IN_OF "q_where_not_in(\"%.60s\")"
#endif
#ifndef LYN_SAY_OPEN
#define LYN_SAY_OPEN "q_open"
#endif
#ifndef LYN_SAY_CLOSE
#define LYN_SAY_CLOSE "q_close"
#endif
#ifndef LYN_SAY_IDS_FIRST /* how to pick the ids of a query, and to go on with them */
#define LYN_SAY_IDS_FIRST "(q_pluck(q, \"id\")), then q_where_in(q, \"id\", ids)"
#endif
#ifndef LYN_SAY_INSERT_ID
#define LYN_SAY_INSERT_ID "q_insert_id"
#endif
#ifndef LYN_SAY_LIMIT
#define LYN_SAY_LIMIT "q_limit"
#endif
#ifndef LYN_SAY_OFFSET
#define LYN_SAY_OFFSET "q_offset"
#endif
#ifndef LYN_SAY_JOIN
#define LYN_SAY_JOIN "q_join"
#endif
#ifndef LYN_SAY_GROUP_BY
#define LYN_SAY_GROUP_BY "q_group_by"
#endif
#ifndef LYN_SAY_INCREMENT
#define LYN_SAY_INCREMENT "q_increment"
#endif
#ifndef LYN_SAY_DECREMENT
#define LYN_SAY_DECREMENT "q_decrement"
#endif
#ifndef LYN_SAY_DELETE
#define LYN_SAY_DELETE "q_delete"
#endif
#ifndef LYN_SAY_UPDATE
#define LYN_SAY_UPDATE "q_update"
#endif
#ifndef LYN_SAY_UPSERT
#define LYN_SAY_UPSERT "q_upsert"
#endif
#ifndef LYN_SAY_OBJECT /* a value with names, such as the columns of a row */
#define LYN_SAY_OBJECT "an object"
#endif
#ifndef LYN_SAY_TO_JSON
#define LYN_SAY_TO_JSON "lyn_json_stringify"
#endif

/* Tables (lyn_schema.c) */
#ifndef LYN_SAY_T_STRING /* the column, a number */
#define LYN_SAY_T_STRING "t_string(\"%.60s\", %d)"
#endif
#ifndef LYN_SAY_T_TEXT
#define LYN_SAY_T_TEXT "t_text"
#endif
#ifndef LYN_SAY_T_DECIMAL /* the column, two numbers */
#define LYN_SAY_T_DECIMAL "t_decimal(\"%.60s\", %d, %d)"
#endif
#ifndef LYN_SAY_T_DEFAULT
#define LYN_SAY_T_DEFAULT "t_default"
#endif
#ifndef LYN_SAY_T_DEFAULT_NOW
#define LYN_SAY_T_DEFAULT_NOW "t_default_now"
#endif
#ifndef LYN_SAY_T_NULLABLE
#define LYN_SAY_T_NULLABLE "t_nullable"
#endif
#ifndef LYN_SAY_T_UNIQUE
#define LYN_SAY_T_UNIQUE "t_unique"
#endif
#ifndef LYN_SAY_T_JSON
#define LYN_SAY_T_JSON "t_json"
#endif
#ifndef LYN_SAY_T_FOREIGN
#define LYN_SAY_T_FOREIGN "t_foreign"
#endif
#ifndef LYN_SAY_SCHEMA_TABLE
#define LYN_SAY_SCHEMA_TABLE "schema_table"
#endif

/* Models (lyn_model.c) */
#ifndef LYN_SAY_ONLY_TRASHED
#define LYN_SAY_ONLY_TRASHED "model_only_trashed"
#endif
#ifndef LYN_SAY_SOFT_DELETES
#define LYN_SAY_SOFT_DELETES ".soft_deletes"
#endif
#ifndef LYN_SAY_MODEL_QUERY
#define LYN_SAY_MODEL_QUERY "model_query"
#endif
#ifndef LYN_SAY_MODEL_GET
#define LYN_SAY_MODEL_GET "model_get"
#endif
#ifndef LYN_SAY_MODEL_FIRST
#define LYN_SAY_MODEL_FIRST "model_first"
#endif
#ifndef LYN_SAY_MANY_TO_MANY /* the kind of a relation with a table between the two */
#define LYN_SAY_MANY_TO_MANY "MANY_TO_MANY"
#endif
#ifndef LYN_SAY_RELATION_NEEDS
#define LYN_SAY_RELATION_NEEDS ".model and .key, and MANY_TO_MANY .through and .other too"
#endif

/* Requests to others, mail, live values, the queue */
#ifndef LYN_SAY_USER_PASSWORD
#define LYN_SAY_USER_PASSWORD ".user and .password"
#endif
#ifndef LYN_SAY_MOST
#define LYN_SAY_MOST ".most"
#endif
#ifndef LYN_SAY_HTTP_FAKE
#define LYN_SAY_HTTP_FAKE "http_fake"
#endif
#ifndef LYN_SAY_MAIL_FILE /* what is wrong with a file of a mail that has no bytes */
#define LYN_SAY_MAIL_FILE "a file of the mail wasn't made with mail_file"
#endif
#ifndef LYN_SAY_MAIL_TO
#define LYN_SAY_MAIL_TO ".to"
#endif
#ifndef LYN_SAY_LIVE_EMIT
#define LYN_SAY_LIVE_EMIT "live_emit"
#endif
#ifndef LYN_SAY_BACKOFF /* the text */
#define LYN_SAY_BACKOFF ".backoff = \"%.60s\""
#endif
#ifndef LYN_SAY_SERVICE_CALL
#define LYN_SAY_SERVICE_CALL "service_call"
#endif

/* What an app sets up at its start */
#ifndef LYN_SAY_MW_WHERE /* where a middleware can be given */
#define LYN_SAY_MW_WHERE "call it in " LYN_SAY_INIT " or in app/boot" LYN_SRC_EXT
#endif
#ifndef LYN_SAY_MW_NAME /* what to do when a middleware of this name isn't there; %s: the name */
#define LYN_SAY_MW_NAME "Give it one in " LYN_SAY_INIT ": " LYN_MW_DEFINE
#endif
#ifndef LYN_SAY_APP_USE
#define LYN_SAY_APP_USE "app_use"
#endif
#ifndef LYN_SAY_APP_USE_PATH
#define LYN_SAY_APP_USE_PATH "app_use_path"
#endif
#ifndef LYN_SAY_APP_MIDDLEWARE
#define LYN_SAY_APP_MIDDLEWARE "app_middleware"
#endif
#ifndef LYN_SAY_ADMIN_REGISTER /* its id */
#define LYN_SAY_ADMIN_REGISTER "admin_register(\"%s\")"
#endif
#ifndef LYN_SAY_ADMIN_FIELDS
#define LYN_SAY_ADMIN_FIELDS ".fields"
#endif
#ifndef LYN_SAY_CONTEXT /* what components share in the browser */
#define LYN_SAY_CONTEXT "the context"
#endif
#ifndef LYN_SAY_Z_INDEX /* the name of the layer */
#define LYN_SAY_Z_INDEX "z_index(\"%.40s\")"
#endif
#ifndef LYN_MW_DEFINE /* how a middleware gets a name; %s: the name */
#define LYN_MW_DEFINE "app_middleware(\"%s\", your_function)"
#endif
#ifndef LYN_MW_NEXT /* and how it goes on */
#define LYN_MW_NEXT "lyn_next"
#endif
#ifndef LYN_SAY_OAUTH_ID
#define LYN_SAY_OAUTH_ID ".id"
#endif
#ifndef LYN_SAY_OAUTH_DONE
#define LYN_SAY_OAUTH_DONE ".done"
#endif
#ifndef LYN_SAY_OAUTH_ISSUER
#define LYN_SAY_OAUTH_ISSUER ".issuer"
#endif
#ifndef LYN_SAY_OAUTH_AFTER
#define LYN_SAY_OAUTH_AFTER ".after"
#endif
#ifndef LYN_SAY_VERIFY_TOKEN
#define LYN_SAY_VERIFY_TOKEN "auth_verify_token"
#endif
#ifndef LYN_SAY_REVOKE_TOKEN
#define LYN_SAY_REVOKE_TOKEN "auth_revoke_token"
#endif
#ifndef LYN_SAY_USE_TOKENS
#define LYN_SAY_USE_TOKENS "auth_use_tokens"
#endif

/* Tests (lyn_test.c, lyn_browser.c); LYN_PAGE_CALL ... stand in lyn_browser.c */
#ifndef LYN_SAY_TEST /* a call of a test, without its values */
#define LYN_SAY_TEST(name) "test_" name
#endif
#ifndef LYN_SAY_TEST_CASE
#define LYN_SAY_TEST_CASE "TEST(\"...\")"
#endif
#ifndef LYN_SAY_WINDOW
#define LYN_SAY_WINDOW "page_window"
#endif

#endif
