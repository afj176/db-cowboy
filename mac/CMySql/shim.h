#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <mysql.h>

static inline int cowboy_mysql_initialize(void) {
    return mysql_library_init(0, NULL, NULL);
}

static inline int cowboy_mysql_configure(MYSQL *db, bool tls, bool retrieve_key, const char *ca) {
    unsigned int connect_timeout = 8, io_timeout = 10, protocol = MYSQL_PROTOCOL_TCP, local_infile = 0;
    unsigned int tls_mode = tls ? SSL_MODE_VERIFY_IDENTITY : SSL_MODE_DISABLED;
    return mysql_options(db, MYSQL_OPT_CONNECT_TIMEOUT, &connect_timeout)
        || mysql_options(db, MYSQL_OPT_READ_TIMEOUT, &io_timeout)
        || mysql_options(db, MYSQL_OPT_WRITE_TIMEOUT, &io_timeout)
        || mysql_options(db, MYSQL_OPT_PROTOCOL, &protocol)
        || mysql_options(db, MYSQL_OPT_LOCAL_INFILE, &local_infile)
        || mysql_options(db, MYSQL_OPT_SSL_MODE, &tls_mode)
        || mysql_options(db, MYSQL_OPT_GET_SERVER_PUBLIC_KEY, &retrieve_key)
        || mysql_options(db, MYSQL_SET_CHARSET_NAME, "utf8mb4")
        || (tls && mysql_options(db, MYSQL_OPT_SSL_CA, ca));
}

static inline bool cowboy_mysql_binary(const MYSQL_FIELD *field) {
    if (field->charsetnr != 63) return false;
    switch (field->type) {
        case MYSQL_TYPE_BIT:
        case MYSQL_TYPE_BLOB:
        case MYSQL_TYPE_TINY_BLOB:
        case MYSQL_TYPE_MEDIUM_BLOB:
        case MYSQL_TYPE_LONG_BLOB:
        case MYSQL_TYPE_STRING:
        case MYSQL_TYPE_VAR_STRING:
        case MYSQL_TYPE_VARCHAR:
        case MYSQL_TYPE_GEOMETRY:
            return true;
        default:
            return false;
    }
}

/// The client flag that makes UPDATE report the rows it matched, not only the rows whose values changed.
static inline unsigned long cowboy_mysql_found_rows(void) {
    return CLIENT_FOUND_ROWS;
}

/// Runs one prepared statement whose parameters are strings, or SQL NULL where a value is NULL, and reports the rows it
/// affected. Returns 0, or the error number with the server's message copied into `message`.
static inline unsigned int cowboy_mysql_execute(MYSQL *db, const char *sql, unsigned long length, unsigned int count,
                                                const char *const *values, const unsigned long *lengths,
                                                unsigned long long *affected, char *message, size_t capacity) {
    unsigned int code = 0;
    MYSQL_BIND *binds = NULL;
    unsigned long *sizes = NULL;
    MYSQL_STMT *statement = mysql_stmt_init(db);
    if (!statement) {
        snprintf(message, capacity, "%s", mysql_error(db));
        return mysql_errno(db) ? mysql_errno(db) : 2008;
    }
    if (count) {
        binds = calloc(count, sizeof(MYSQL_BIND));
        sizes = calloc(count, sizeof(unsigned long));
        if (!binds || !sizes) {
            snprintf(message, capacity, "Out of memory.");
            code = 2008;
            goto done;
        }
    }
    if (mysql_stmt_prepare(statement, sql, length)) goto failed;
    if (mysql_stmt_param_count(statement) != count) {
        snprintf(message, capacity, "The statement expected %lu values.", (unsigned long)mysql_stmt_param_count(statement));
        code = 2031;
        goto done;
    }
    for (unsigned int i = 0; i < count; i++) {
        if (values[i]) {
            sizes[i] = lengths[i];
            binds[i].buffer_type = MYSQL_TYPE_STRING;
            binds[i].buffer = (void *)values[i];
            binds[i].buffer_length = lengths[i];
            binds[i].length = &sizes[i];
        } else {
            binds[i].buffer_type = MYSQL_TYPE_NULL;
        }
    }
    if (count && mysql_stmt_bind_param(statement, binds)) goto failed;
    if (mysql_stmt_execute(statement)) goto failed;
    *affected = mysql_stmt_affected_rows(statement);
    goto done;
failed:
    code = mysql_stmt_errno(statement);
    if (!code) code = 2000;
    snprintf(message, capacity, "%s", mysql_stmt_error(statement));
done:
    free(binds);
    free(sizes);
    mysql_stmt_close(statement);
    return code;
}
