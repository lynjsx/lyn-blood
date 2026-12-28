#ifndef LYN_LANG_H
#define LYN_LANG_H

/* What differs between the languages that share this core: the two ends of their file names (both mean the same; new files
 * get the first unless lyn.json says "extension"), the command. */
#define LYN_EXT_NAME       "lynb"            /* as "extension" in lyn.json has them: without the dot */
#define LYN_EXT_SHORT_NAME "lblood"
#define LYN_EXT            "." LYN_EXT_NAME
#define LYN_EXT_SHORT      "." LYN_EXT_SHORT_NAME
#define LYN_SRC_EXT    ".blood"
#define LYN_TOOL       "lynb"
#define LYN_BUILT      ".lyn-build/app.json" /* what `build` makes of the source: such a folder runs without it */
/* What the compiler writes in the cache folder (lyn_clear.c says how to read it). A new name there belongs in this list:
 * `clear` deletes nothing else in a folder that the app shares with others. */
#define LYN_CACHE_NAMES "app-#.*", "new-#-%.*", "blood/app/"
#define LYN_BLOOD_VERSION "0.0.25" /* the only one: Blood changes every day, and the next one may not build this */
#define LYN_FILES_UPPER true               /* do the files of pages begin with a capital? */

/* What the shared core says in C elsewhere (lyn_names.h says what each is) */
#define LYN_MW_DEFINE "lyn.middleware(\"%s\", your_function)"
#define LYN_MW_NEXT "lyn.next"
#define LYN_MIGRATION_LACKS(back) ((back) ? "way back: a function with @migration(\"back\")" : "function with @migration")
#define LYN_TEST_EXAMPLE "    test \"the start page\" {\n        assert true\n    }\n"
#define LYN_SAY_INIT "@boot"
#define LYN_SAY_JOB "@job"
#define LYN_SAY_SCHEDULED "@schedule"
#define LYN_SAY_SERVICE "@service"
#define LYN_SAY_SERVICE_OF "@service(\"%.60s\")"
#define LYN_SAY_MIDDLEWARE_OF "@middleware(\"%s\")"
#define LYN_SAY_RAW_QUERY "db.query"
#define LYN_SAY_SELECT "db.select"
#define LYN_SAY_WHERE "db.where_is(q, \"%.60s\")"
#define LYN_SAY_WHERE_IS "db.where_is(q, \"%.60s\", \"%s\")"
#define LYN_SAY_NULL ".None"
#define LYN_SAY_WHERE_IN "db.where_in"
#define LYN_SAY_WHERE_IN_OF "db.where_in(q, \"%.60s\")"
#define LYN_SAY_WHERE_NOT_IN_OF "db.where_not_in(q, \"%.60s\")"
#define LYN_SAY_OPEN "db.open"
#define LYN_SAY_CLOSE "db.close"
#define LYN_SAY_IDS_FIRST "(db.pluck(int, q, \"id\")), then db.where_in(q, \"id\", ids)"
#define LYN_SAY_INSERT_ID "db.insert_id"
#define LYN_SAY_LIMIT "db.limit"
#define LYN_SAY_OFFSET "db.offset"
#define LYN_SAY_JOIN "db.join"
#define LYN_SAY_GROUP_BY "db.group_by"
#define LYN_SAY_INCREMENT "db.increment"
#define LYN_SAY_DECREMENT "db.decrement"
#define LYN_SAY_DELETE "db.remove"
#define LYN_SAY_UPDATE "db.update"
#define LYN_SAY_UPSERT "db.upsert"
#define LYN_SAY_OBJECT "a struct or a map"
#define LYN_SAY_TO_JSON "lyn.to_json"
#define LYN_SAY_T_STRING "schema.text(t, \"%.60s\", most = %d)"
#define LYN_SAY_T_TEXT "schema.text without a number"
#define LYN_SAY_T_DECIMAL "schema.decimal(t, \"%.60s\", %d, %d)"
#define LYN_SAY_T_DEFAULT "first ="
#define LYN_SAY_T_DEFAULT_NOW "now = true"
#define LYN_SAY_T_NULLABLE "nullable = true"
#define LYN_SAY_T_UNIQUE "unique = true"
#define LYN_SAY_T_JSON "schema.json"
#define LYN_SAY_T_FOREIGN "schema.foreign"
#define LYN_SAY_SCHEMA_TABLE "schema.table"
#define LYN_SAY_ONLY_TRASHED "model.only_trashed"
#define LYN_SAY_SOFT_DELETES "soft_deletes"
#define LYN_SAY_MODEL_QUERY "model.query"
#define LYN_SAY_MODEL_GET "db.with"
#define LYN_SAY_MODEL_FIRST "model.first"
#define LYN_SAY_MANY_TO_MANY "many_to_many"
#define LYN_SAY_RELATION_NEEDS "a key, and many_to_many a table and its two keys"
#define LYN_SAY_USER_PASSWORD "user and password"
#define LYN_SAY_MOST "most"
#define LYN_SAY_HTTP_FAKE "http.fake"
#define LYN_SAY_MAIL_FILE "a file of the mail has no bytes: {name, type, data}"
#define LYN_SAY_MAIL_TO "to"
#define LYN_SAY_LIVE_EMIT "live.send"
#define LYN_SAY_BACKOFF "backoff = \"%.60s\""
#define LYN_SAY_SERVICE_CALL "lyn.service"
#define LYN_SAY_MW_NAME "Give it one in a function with @boot: " LYN_MW_DEFINE
#define LYN_SAY_MW_WHERE "call it in a function with @boot"
#define LYN_SAY_APP_USE "lyn.use"
#define LYN_SAY_APP_USE_PATH "lyn.use"
#define LYN_SAY_APP_MIDDLEWARE "lyn.middleware"
#define LYN_SAY_ADMIN_REGISTER "@admin(\"%s\")"
#define LYN_SAY_ADMIN_FIELDS "fields"
#define LYN_SAY_CONTEXT "the shared state"
#define LYN_SAY_Z_INDEX "lyn.z_index(\"%.40s\")"
#define LYN_SAY_OAUTH_ID "id"
#define LYN_SAY_OAUTH_DONE "done"
#define LYN_SAY_OAUTH_ISSUER "issuer"
#define LYN_SAY_OAUTH_AFTER "after"
#define LYN_SAY_VERIFY_TOKEN "auth.verify_token"
#define LYN_SAY_REVOKE_TOKEN "auth.revoke_token"
#define LYN_SAY_USE_TOKENS "auth.use_tokens"
#define LYN_SAY_TEST(name) "test." name
#define LYN_SAY_TEST_CASE "test \"...\""
#define LYN_SAY_WINDOW "test.open"
#define LYN_PAGE_CALL "test.%s"
#define LYN_MAKE_TEST ""
#define LYN_MAKE_MODEL_HEADER NULL
#define LYN_MAKE_MODEL_HEADER_EXT ""
#define LYN_MAKE_MODEL_EXT ""
#define LYN_MAKE_MODEL ""
#define LYN_MAKE_JOB ""
#define LYN_MAKE_MIGRATION ""
#define LYN_MAKE_MIGRATION_EMPTY ""

#endif
