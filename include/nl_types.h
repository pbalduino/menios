#ifndef MENIOS_NL_TYPES_H
#define MENIOS_NL_TYPES_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct __menios_catalog *nl_catd;
typedef int nl_item;
#define NL_CAT_LOCALE 1
#define NL_SETD 1
nl_catd catopen(const char *name, int flags);
char *catgets(nl_catd catalog, int set, int id, const char *fallback);
int catclose(nl_catd catalog);
#ifdef __cplusplus
}
#endif
#endif
