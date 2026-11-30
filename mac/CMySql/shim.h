#include <stdbool.h>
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
